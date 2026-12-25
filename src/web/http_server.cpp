#include "web/http_server.h"

#include <zn/util/log.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

namespace zsmart::web {
namespace {

constexpr size_t kMaxHeader = 16 * 1024;
constexpr size_t kMaxBody = 256 * 1024;
constexpr size_t kMaxStaticFile = 8 * 1024 * 1024;
/* 并发处理连接的工作线程数（ONVIF 平台会连续发多条 SOAP 请求，单线程会被慢连接卡死）。 */
constexpr size_t kWorkerThreads = 4;
/* 待处理连接队列上限；超出直接关闭新连接。 */
constexpr size_t kMaxPendingConns = 32;

std::string lower(std::string s)
{
    for (auto& c : s) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return s;
}

std::string trim(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) --b;
    return s.substr(a, b - a);
}

const char* content_type_for(const std::string& path)
{
    auto ends = [&](const char* ext) {
        const size_t n = std::strlen(ext);
        return path.size() >= n &&
               path.compare(path.size() - n, n, ext) == 0;
    };
    if (ends(".html")) return "text/html; charset=utf-8";
    if (ends(".js")) return "application/javascript; charset=utf-8";
    if (ends(".css")) return "text/css; charset=utf-8";
    if (ends(".json")) return "application/json; charset=utf-8";
    if (ends(".svg")) return "image/svg+xml";
    if (ends(".png")) return "image/png";
    if (ends(".ico")) return "image/x-icon";
    if (ends(".woff2")) return "font/woff2";
    return "application/octet-stream";
}

const char* reason_phrase(int status)
{
    switch (status) {
    case 200: return "OK";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 302: return "Found";
    case 401: return "Unauthorized";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 502: return "Bad Gateway";
    case 500: return "Internal Server Error";
    default:  return "OK";
    }
}

bool send_all(int fd, const char* data, size_t len)
{
    size_t off = 0;
    while (off < len) {
        const ssize_t n = ::send(fd, data + off, len - off, 0);
        if (n <= 0) {
            return false;
        }
        off += static_cast<size_t>(n);
    }
    return true;
}

/* 解析请求头块（不含 body）。 */
bool parse_request(const std::string& head, HttpRequest& req)
{
    std::istringstream ss(head);
    std::string line;
    if (!std::getline(ss, line)) {
        return false;
    }
    if (!line.empty() && line.back() == '\r') {
        line.pop_back();
    }
    /* METHOD SP TARGET SP VERSION */
    const size_t sp1 = line.find(' ');
    const size_t sp2 = line.rfind(' ');
    if (sp1 == std::string::npos || sp2 == std::string::npos || sp2 <= sp1) {
        return false;
    }
    req.method = line.substr(0, sp1);
    std::string target = line.substr(sp1 + 1, sp2 - sp1 - 1);
    const size_t q = target.find('?');
    if (q != std::string::npos) {
        req.path = target.substr(0, q);
        req.query = target.substr(q + 1);
    } else {
        req.path = target;
    }
    while (std::getline(ss, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) {
            break;
        }
        const size_t colon = line.find(':');
        if (colon == std::string::npos) {
            continue;
        }
        req.headers[lower(trim(line.substr(0, colon)))] = trim(line.substr(colon + 1));
    }
    return true;
}

/* 解析上游响应头里的 Content-Length / Transfer-Encoding（大小写不敏感）。 */
void parse_upstream_headers(const std::string& head, bool& has_len, size_t& content_len,
                            bool& chunked)
{
    has_len = false;
    content_len = 0;
    chunked = false;
    std::istringstream ss(head);
    std::string line;
    std::getline(ss, line); /* 状态行 */
    while (std::getline(ss, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const size_t colon = line.find(':');
        if (colon == std::string::npos) {
            continue;
        }
        const std::string key = lower(trim(line.substr(0, colon)));
        const std::string val = lower(trim(line.substr(colon + 1)));
        if (key == "content-length") {
            content_len = static_cast<size_t>(std::strtoul(val.c_str(), nullptr, 10));
            has_len = true;
        } else if (key == "transfer-encoding" && val.find("chunked") != std::string::npos) {
            chunked = true;
        }
    }
}

/* chunked 响应体是否已完整（含结尾 0 块与可选 trailer）。 */
bool chunked_complete(const std::string& body)
{
    size_t off = 0;
    for (;;) {
        const size_t eol = body.find("\r\n", off);
        if (eol == std::string::npos) {
            return false;
        }
        const std::string size_line = body.substr(off, eol - off);
        char* endp = nullptr;
        const unsigned long sz = std::strtoul(size_line.c_str(), &endp, 16);
        if (endp == size_line.c_str()) {
            return false;
        }
        off = eol + 2;
        if (sz == 0) {
            /* 0 块后是可选 trailer，以空行结束 */
            return body.find("\r\n\r\n", eol) != std::string::npos ||
                   (off + 2 <= body.size() && body.compare(off, 2, "\r\n") == 0);
        }
        if (body.size() < off + sz + 2) {
            return false;
        }
        off += sz + 2;
    }
}

} // namespace

HttpServer::HttpServer(Options opts, ApiHandler api)
    : opts_(std::move(opts)), api_(std::move(api))
{
}

HttpServer::~HttpServer()
{
    stop();
}

bool HttpServer::start()
{
    if (running_.load()) {
        return true;
    }
    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) {
        zn_error("[web] socket() failed");
        return false;
    }
    int one = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(opts_.port));
    if (opts_.host.empty() || opts_.host == "0.0.0.0") {
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    } else if (::inet_pton(AF_INET, opts_.host.c_str(), &addr.sin_addr) != 1) {
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    }
    if (::bind(listen_fd_, reinterpret_cast<struct sockaddr*>(&addr),
               sizeof(addr)) < 0) {
        zn_error("[web] bind port %d failed", opts_.port);
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }
    if (::listen(listen_fd_, 16) < 0) {
        zn_error("[web] listen failed");
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }
    running_.store(true);
    stopping_ = false;
    for (size_t i = 0; i < kWorkerThreads; ++i) {
        workers_.emplace_back([this] { worker_loop(); });
    }
    thread_ = std::thread([this] { run(); });
    zn_info("[web] listening on %s:%d www=%s", opts_.host.c_str(), opts_.port,
            opts_.www_root.c_str());
    return true;
}

void HttpServer::stop()
{
    if (!running_.exchange(false)) {
        return;
    }
    if (listen_fd_ >= 0) {
        ::shutdown(listen_fd_, SHUT_RDWR);
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
    if (thread_.joinable()) {
        thread_.join();
    }
    {
        std::lock_guard<std::mutex> lk(queue_mu_);
        stopping_ = true;
    }
    queue_cv_.notify_all();
    for (auto& w : workers_) {
        if (w.joinable()) {
            w.join();
        }
    }
    workers_.clear();
    {
        std::lock_guard<std::mutex> lk(queue_mu_);
        for (int fd : conn_queue_) {
            ::close(fd);
        }
        conn_queue_.clear();
    }
    zn_info("[web] stopped");
}

void HttpServer::run()
{
    while (running_.load()) {
        struct sockaddr_in peer {};
        socklen_t plen = sizeof(peer);
        const int fd = ::accept(listen_fd_,
                                reinterpret_cast<struct sockaddr*>(&peer), &plen);
        if (fd < 0) {
            if (!running_.load()) {
                break;
            }
            continue;
        }
        {
            std::lock_guard<std::mutex> lk(queue_mu_);
            if (conn_queue_.size() >= kMaxPendingConns) {
                ::close(fd);
                continue;
            }
            conn_queue_.push_back(fd);
        }
        queue_cv_.notify_one();
    }
}

void HttpServer::worker_loop()
{
    for (;;) {
        int fd = -1;
        {
            std::unique_lock<std::mutex> lk(queue_mu_);
            queue_cv_.wait(lk, [this] { return stopping_ || !conn_queue_.empty(); });
            if (conn_queue_.empty()) {
                if (stopping_) {
                    return;
                }
                continue;
            }
            fd = conn_queue_.front();
            conn_queue_.pop_front();
        }
        struct timeval tv {};
        tv.tv_sec = 5;
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        handle_connection(fd);
        ::close(fd);
    }
}

bool HttpServer::handle_connection(int fd)
{
    std::string buf;
    buf.reserve(kMaxHeader);
    char tmp[4096];
    size_t head_end = std::string::npos;
    while (head_end == std::string::npos) {
        const ssize_t n = ::recv(fd, tmp, sizeof(tmp), 0);
        if (n <= 0) {
            return false;
        }
        buf.append(tmp, static_cast<size_t>(n));
        head_end = buf.find("\r\n\r\n");
        if (head_end == std::string::npos && buf.size() > kMaxHeader) {
            return false;
        }
    }

    HttpRequest req;
    if (!parse_request(buf.substr(0, head_end), req)) {
        return false;
    }

    /* 读取 body（按 Content-Length） */
    size_t content_len = 0;
    {
        const std::string cl = req.header("content-length");
        if (!cl.empty()) {
            content_len = static_cast<size_t>(std::strtoul(cl.c_str(), nullptr, 10));
            if (content_len > kMaxBody) {
                content_len = kMaxBody;
            }
        }
    }
    std::string body = buf.substr(head_end + 4);
    while (body.size() < content_len) {
        const ssize_t n = ::recv(fd, tmp, sizeof(tmp), 0);
        if (n <= 0) {
            break;
        }
        body.append(tmp, static_cast<size_t>(n));
    }
    if (body.size() > content_len) {
        body.resize(content_len);
    }
    req.body = std::move(body);

    /* 前缀反代（如 /onvif/* → 引擎 HTTP 8080）：原样透传，不走 API/静态逻辑。 */
    if (!opts_.proxy.prefix.empty() &&
        req.path.rfind(opts_.proxy.prefix, 0) == 0) {
        return proxy_request(fd, req);
    }

    HttpResponse resp;
    const bool is_api = req.path.rfind("/api/", 0) == 0 || req.path == "/api";
    bool handled = api_ ? api_(req, resp) : false;
    if (!handled) {
        if (is_api) {
            resp.status = 404;
            resp.body = "{\"code\":-1,\"msg\":\"unknown api\"}";
        } else {
            handled = serve_static(req, resp);
            if (!handled) {
                resp.status = 404;
                resp.content_type = "text/plain; charset=utf-8";
                resp.body = "not found";
            }
        }
    }

    std::string out;
    out.reserve(128 + resp.body.size());
    char head[256];
    std::snprintf(head, sizeof(head),
                  "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                  "Connection: close\r\nCache-Control: no-cache\r\n",
                  resp.status, reason_phrase(resp.status),
                  resp.content_type.c_str(), resp.body.size());
    out += head;
    for (const auto& h : resp.extra_headers) {
        out += h;
        out += "\r\n";
    }
    out += "\r\n";
    out += resp.body;
    return send_all(fd, out.data(), out.size());
}

bool HttpServer::proxy_request(int fd, const HttpRequest& req)
{
    const int up = ::socket(AF_INET, SOCK_STREAM, 0);
    if (up < 0) {
        return false;
    }
    struct timeval tv {};
    tv.tv_sec = 5;
    ::setsockopt(up, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(up, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    struct sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(opts_.proxy.port));
    if (::inet_pton(AF_INET, opts_.proxy.host.c_str(), &addr.sin_addr) != 1) {
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    }
    if (::connect(up, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(up);
        const std::string body = "onvif upstream unavailable";
        const std::string head =
            "HTTP/1.1 502 Bad Gateway\r\nContent-Type: text/plain; charset=utf-8\r\n"
            "Content-Length: " + std::to_string(body.size()) +
            "\r\nConnection: close\r\n\r\n";
        send_all(fd, head.data(), head.size());
        send_all(fd, body.data(), body.size());
        return true;
    }

    std::string out = req.method + " " + req.path;
    if (!req.query.empty()) {
        out += "?" + req.query;
    }
    out += " HTTP/1.1\r\n";
    for (const auto& kv : req.headers) {
        if (kv.first == "connection" || kv.first == "content-length") {
            continue;
        }
        out += kv.first + ": " + kv.second + "\r\n";
    }
    out += "Content-Length: " + std::to_string(req.body.size()) + "\r\n";
    out += "Connection: close\r\n\r\n";
    out += req.body;

    if (::send(up, out.data(), out.size(), 0) != static_cast<ssize_t>(out.size())) {
        ::close(up);
        return false;
    }
    /* 按上游响应头判断响应结束（Content-Length / chunked），不能等上游关连接：
     * 引擎 HTTP 响应带 Connection: close 但连接由客户端关闭，等关闭会白等 5s 超时。 */
    char buf[4096];
    std::string resp;
    resp.reserve(4096);
    size_t head_end = std::string::npos;
    bool has_len = false;
    size_t content_len = 0;
    bool chunked = false;
    bool done = false;
    const bool head_only = (req.method == "HEAD");
    for (;;) {
        const ssize_t n = ::recv(up, buf, sizeof(buf), 0);
        if (n <= 0) {
            break;
        }
        resp.append(buf, static_cast<size_t>(n));
        if (!send_all(fd, buf, static_cast<size_t>(n))) {
            break;
        }
        if (head_end == std::string::npos) {
            head_end = resp.find("\r\n\r\n");
            if (head_end == std::string::npos) {
                continue;
            }
            parse_upstream_headers(resp.substr(0, head_end), has_len, content_len, chunked);
            if (head_only) {
                done = true;
            }
        }
        if (done) {
            break;
        }
        if (chunked) {
            if (chunked_complete(resp.substr(head_end + 4))) {
                done = true;
            }
        } else if (has_len) {
            if (resp.size() - (head_end + 4) >= content_len) {
                done = true;
            }
        }
    }
    ::close(up);
    return true;
}

bool HttpServer::serve_static(const HttpRequest& req, HttpResponse& resp)
{
    std::string path = req.path;
    if (path.empty() || path == "/") {
        path = "/index.html";
    }
    if (path.find("..") != std::string::npos) {
        return false;
    }
    const std::string full = opts_.www_root + path;
    struct stat st {};
    if (::stat(full.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        return false;
    }
    if (static_cast<size_t>(st.st_size) > kMaxStaticFile) {
        resp.status = 500;
        resp.body = "{}";
        return true;
    }
    std::ifstream in(full, std::ios::binary);
    if (!in) {
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    resp.status = 200;
    resp.content_type = content_type_for(full);
    resp.body = ss.str();
    return true;
}

} // namespace zsmart::web
