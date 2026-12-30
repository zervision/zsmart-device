#include "transport/local_engine_push.h"

#include <zn/util/log.h>

#include <json/json.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET zsock_t;
#define ZSOCK_INVALID INVALID_SOCKET
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
typedef int zsock_t;
#define ZSOCK_INVALID (-1)
#endif

namespace zsmart::transport {
namespace {

constexpr int kHttpTimeoutMs = 3000;

#ifdef _WIN32
void ensure_winsock()
{
    static bool inited = false;
    if (!inited) {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
        inited = true;
    }
}
void close_sock(zsock_t fd)
{
    if (fd != ZSOCK_INVALID) {
        closesocket(fd);
    }
}
void set_nonblocking(zsock_t fd, bool on)
{
    u_long v = on ? 1 : 0;
    ioctlsocket(fd, FIONBIO, &v);
}
#else
void ensure_winsock() {}
void close_sock(zsock_t fd)
{
    if (fd != ZSOCK_INVALID) {
        close(fd);
    }
}
void set_nonblocking(zsock_t fd, bool on)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(fd, F_SETFL, on ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK));
    }
}
#endif

struct ParsedUrl {
    std::string host;
    int port{80};
    std::string prefix; /* 无尾部 '/' */
    bool valid{false};
};

ParsedUrl parse_http_url(const std::string& url)
{
    ParsedUrl out;
    const std::string scheme = "http://";
    if (url.rfind(scheme, 0) != 0) {
        return out;
    }
    const std::string rest = url.substr(scheme.size());
    const std::size_t slash = rest.find('/');
    const std::string authority = slash == std::string::npos ? rest : rest.substr(0, slash);
    out.prefix = slash == std::string::npos ? "" : rest.substr(slash);
    while (!out.prefix.empty() && out.prefix.back() == '/') {
        out.prefix.pop_back();
    }
    if (authority.empty()) {
        return out;
    }
    const std::size_t colon = authority.rfind(':');
    if (colon != std::string::npos) {
        out.host = authority.substr(0, colon);
        out.port = std::atoi(authority.substr(colon + 1).c_str());
    } else {
        out.host = authority;
        out.port = 80;
    }
    out.valid = !out.host.empty() && out.port > 0 && out.port <= 65535;
    return out;
}

std::string url_encode(const std::string& s)
{
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 3);
    for (unsigned char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[(c >> 4) & 0xF]);
            out.push_back(hex[c & 0xF]);
        }
    }
    return out;
}

std::string trim_ascii(const std::string& s)
{
    std::size_t a = 0;
    std::size_t b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) {
        ++a;
    }
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) {
        --b;
    }
    return s.substr(a, b - a);
}

bool http_get_json(const std::string& base_url, const std::string& path_query,
                   Json::Value& root, int* http_status)
{
    ensure_winsock();
    if (http_status) {
        *http_status = 0;
    }
    const ParsedUrl u = parse_http_url(base_url);
    if (!u.valid) {
        zn_error("[local-engine] invalid engine url: %s", base_url.c_str());
        return false;
    }

    struct addrinfo hints {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* res = nullptr;
    char port_buf[16];
    std::snprintf(port_buf, sizeof(port_buf), "%d", u.port);
    if (getaddrinfo(u.host.c_str(), port_buf, &hints, &res) != 0 || !res) {
        zn_warn("[local-engine] resolve failed: %s", u.host.c_str());
        return false;
    }

    zsock_t fd = ZSOCK_INVALID;
    for (auto* ai = res; ai; ai = ai->ai_next) {
        zsock_t s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == ZSOCK_INVALID) {
            continue;
        }
        set_nonblocking(s, true);
        int rc = connect(s, ai->ai_addr, static_cast<int>(ai->ai_addrlen));
        bool ok = (rc == 0);
        if (!ok) {
#ifdef _WIN32
            ok = (WSAGetLastError() == WSAEWOULDBLOCK);
#else
            ok = (errno == EINPROGRESS);
#endif
        }
        if (ok) {
            fd_set wfds;
            FD_ZERO(&wfds);
            FD_SET(s, &wfds);
            struct timeval tv {};
            tv.tv_sec = kHttpTimeoutMs / 1000;
            tv.tv_usec = (kHttpTimeoutMs % 1000) * 1000;
            rc = select(static_cast<int>(s + 1), nullptr, &wfds, nullptr, &tv);
            if (rc > 0) {
                int err = 0;
                socklen_t elen = sizeof(err);
                getsockopt(s, SOL_SOCKET, SO_ERROR,
                           reinterpret_cast<char*>(&err), &elen);
                ok = (err == 0);
            } else {
                ok = false;
            }
        }
        if (ok) {
            set_nonblocking(s, false);
            fd = s;
            break;
        }
        close_sock(s);
    }
    freeaddrinfo(res);
    if (fd == ZSOCK_INVALID) {
        zn_warn("[local-engine] connect failed %s:%d", u.host.c_str(), u.port);
        return false;
    }

    const std::string target = u.prefix + path_query;
    std::string req = "GET " + target + " HTTP/1.1\r\nHost: " + u.host + ":" + port_buf +
        "\r\nAccept: application/json\r\nConnection: close\r\n\r\n";
    std::size_t sent = 0;
    while (sent < req.size()) {
        int n = static_cast<int>(send(fd, req.data() + sent,
                                      static_cast<int>(req.size() - sent), 0));
        if (n <= 0) {
            zn_warn("[local-engine] send failed: %s", target.c_str());
            close_sock(fd);
            return false;
        }
        sent += static_cast<std::size_t>(n);
    }

    /* 读取响应：优先按 Content-Length 截断，超时/关闭兜底。 */
    std::string raw;
    char buf[4096];
    std::size_t header_end = std::string::npos;
    std::size_t content_len = 0;
    for (;;) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(fd, &rfds);
        struct timeval tv {};
        tv.tv_sec = kHttpTimeoutMs / 1000;
        tv.tv_usec = (kHttpTimeoutMs % 1000) * 1000;
        int rc = select(static_cast<int>(fd + 1), &rfds, nullptr, nullptr, &tv);
        if (rc <= 0) {
            break;
        }
        int n = static_cast<int>(recv(fd, buf, sizeof(buf), 0));
        if (n <= 0) {
            break;
        }
        raw.append(buf, static_cast<std::size_t>(n));
        if (header_end == std::string::npos) {
            header_end = raw.find("\r\n\r\n");
            if (header_end != std::string::npos) {
                std::string headers = raw.substr(0, header_end);
                std::string lower = headers;
                std::transform(lower.begin(), lower.end(), lower.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                const std::size_t p = lower.find("content-length:");
                if (p != std::string::npos) {
                    content_len = static_cast<std::size_t>(
                        std::strtoul(headers.c_str() + p + 15, nullptr, 10));
                }
            }
        }
        if (header_end != std::string::npos && content_len > 0 &&
            raw.size() >= header_end + 4 + content_len) {
            break;
        }
    }
    close_sock(fd);

    const std::size_t hdr = raw.find("\r\n\r\n");
    if (hdr == std::string::npos) {
        zn_warn("[local-engine] bad http response: %s", target.c_str());
        return false;
    }
    const std::size_t sp = raw.find(' ');
    if (sp != std::string::npos && sp + 4 <= raw.size()) {
        if (http_status) {
            *http_status = std::atoi(raw.c_str() + sp + 1);
        }
    }
    std::string body = raw.substr(hdr + 4);
    if (content_len > 0 && body.size() > content_len) {
        body.resize(content_len);
    }
    Json::Reader reader;
    if (!reader.parse(body, root, false) || !root.isObject()) {
        zn_warn("[local-engine] bad json from %s: %.200s", target.c_str(), body.c_str());
        return false;
    }
    return true;
}

std::string query_append(const std::string& base, const std::string& key, const std::string& val)
{
    std::string out = base;
    out += (base.find('?') == std::string::npos) ? '?' : '&';
    out += key;
    out += '=';
    out += url_encode(val);
    return out;
}

} // namespace

LocalEnginePushBridge::LocalEnginePushBridge(
    ipc_mini::config::SignalingEngineConfig engine, LocalPushSwitch local_push)
    : engine_(std::move(engine)), local_push_(std::move(local_push))
{
    worker_ = std::thread([this] { worker_loop(); });
}

LocalEnginePushBridge::~LocalEnginePushBridge()
{
    shutdown();
}

void LocalEnginePushBridge::post(Task task)
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_.load()) {
            return;
        }
        queue_.push_back(std::move(task));
    }
    cv_.notify_all();
}

void LocalEnginePushBridge::push_start(const std::string& stream, const std::string& whip_url,
                                       const std::string& token, bool ai_detect,
                                       PushStartedCallback on_started)
{
    Task t;
    t.kind = Task::Kind::Start;
    t.stream = stream;
    t.whip_url = whip_url;
    t.token = token;
    t.ai_detect = ai_detect;
    t.on_started = std::move(on_started);
    post(std::move(t));
}

void LocalEnginePushBridge::push_stop(const std::string& stream, const std::string& reason)
{
    Task t;
    t.kind = Task::Kind::Stop;
    t.stream = stream;
    t.reason = reason;
    post(std::move(t));
}

void LocalEnginePushBridge::shutdown()
{
    if (shutdown_done_.exchange(true)) {
        return;
    }
    stopping_.store(true);
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

bool LocalEnginePushBridge::sleep_interruptible(int ms) const
{
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait_for(lock, std::chrono::milliseconds(ms),
                 [this] { return stopping_.load(); });
    return !stopping_.load();
}

void LocalEnginePushBridge::worker_loop()
{
    for (;;) {
        Task task;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this] { return stopping_.load() || !queue_.empty(); });
            if (!queue_.empty()) {
                task = std::move(queue_.front());
                queue_.pop_front();
            } else if (stopping_.load()) {
                break;
            } else {
                continue;
            }
        }
        if (task.kind == Task::Kind::Start) {
            do_start(task);
        } else {
            do_stop(task.stream);
        }
    }
    if (!active_stream_.empty()) {
        do_stop(active_stream_);
    }
}

void LocalEnginePushBridge::do_start(const Task& task)
{
    auto notify = [&task](bool ok, const char* err) {
        if (task.on_started) {
            task.on_started(task.stream, ok, err ? err : "");
        }
    };
    if (stopping_.load()) {
        return;
    }
    if (!active_stream_.empty()) {
        if (active_stream_ == task.stream && active_whip_url_ == task.whip_url) {
            zn_info("[local-engine] push already active stream=%s", task.stream.c_str());
            notify(true, "");
            return;
        }
        do_stop(active_stream_);
        if (stopping_.load()) {
            return;
        }
    }

    const std::string app = engine_.app;
    const std::string estr = engine_.stream;
    zn_info("[local-engine] push_start stream=%s -> %s/%s whip=%s ai=%d",
            task.stream.c_str(), app.c_str(), estr.c_str(), task.whip_url.c_str(),
            task.ai_detect ? 1 : 0);

    /* 1. 本地引擎开 RTP-PS 收流端口 */
    std::string rtp_open = "/index/api/rtp/open";
    rtp_open = query_append(rtp_open, "port", std::to_string(engine_.rtp_port));
    rtp_open = query_append(rtp_open, "app", app);
    rtp_open = query_append(rtp_open, "stream", estr);
    rtp_open = query_append(rtp_open, "pt", std::to_string(engine_.payload_type));
    if (!engine_.secret.empty()) {
        rtp_open = query_append(rtp_open, "secret", engine_.secret);
    }
    Json::Value jr;
    if (!http_get_json(engine_.url, rtp_open, jr, nullptr) ||
        jr.get("code", -1).asInt() != 0) {
        zn_warn("[local-engine] openRtpServer failed: %s",
                jr.isMember("msg") ? jr["msg"].asString().c_str() : "no response");
    }

    /* 2. 激活板端本地 RTP 推流 */
    if (local_push_) {
        local_push_(true);
    }
    if (!sleep_interruptible(400)) {
        notify(false, "cancelled");
        do_stop(task.stream);
        return;
    }

    /* 3. 等本地媒体源上线后启动引擎 WHIP 推流客户端 */
    bool started = false;
    for (int attempt = 1; attempt <= 8 && !stopping_.load(); ++attempt) {
        std::string req = "/index/api/webrtc/client_start";
        req = query_append(req, "kind", "whip");
        req = query_append(req, "url", task.whip_url);
        req = query_append(req, "app", app);
        req = query_append(req, "stream", estr);
        if (!task.token.empty()) {
            req = query_append(req, "token", task.token);
        }
        if (!engine_.secret.empty()) {
            req = query_append(req, "secret", engine_.secret);
        }
        Json::Value j;
        const bool launched = http_get_json(engine_.url, req, j, nullptr) &&
            j.get("code", -1).asInt() == 0;
        if (!launched) {
            zn_warn("[local-engine] client_start attempt=%d failed: %s", attempt,
                    j.isMember("msg") ? j["msg"].asString().c_str() : "no response");
            if (!sleep_interruptible(400)) {
                notify(false, "cancelled");
                do_stop(task.stream);
                return;
            }
            continue;
        }
        if (!sleep_interruptible(400)) {
            notify(false, "cancelled");
            do_stop(task.stream);
            return;
        }
        std::string list_req = "/index/api/webrtc/client_list";
        if (!engine_.secret.empty()) {
            list_req = query_append(list_req, "secret", engine_.secret);
        }
        Json::Value jl;
        if (http_get_json(engine_.url, list_req, jl, nullptr) &&
            jl["data"].isArray()) {
            for (const auto& item : jl["data"]) {
                if (!item.isObject()) {
                    continue;
                }
                if (item.get("kind", "").asString() == "whip" &&
                    item.get("app", "").asString() == app &&
                    item.get("stream", "").asString() == estr) {
                    const int state = item.get("state", -1).asInt();
                    if (state >= 0) {
                        started = true;
                        zn_info("[local-engine] WHIP client up id=%s state=%d",
                                item.get("id", "").asString().c_str(), state);
                    }
                    break;
                }
            }
        }
        if (started) {
            break;
        }
        if (!sleep_interruptible(400)) {
            notify(false, "cancelled");
            do_stop(task.stream);
            return;
        }
    }
    if (!started) {
        const bool remote_engine = engine_.url.find("127.0.0.1") == std::string::npos &&
                                   engine_.url.find("localhost") == std::string::npos;
        if (remote_engine) {
            /* 远端（云端）引擎本身就是媒体服务器：RTP-PS 已被 /index/api/rtp/open
             * 直接接收并发布，WHIP 转发这一步对「引擎=云端」是多余的；
             * 其失败不应回滚推流，否则观看页会拿不到流。 */
            zn_warn("[local-engine] WHIP relay failed (remote engine), keep pushing stream=%s",
                    task.stream.c_str());
        } else {
            zn_warn("[local-engine] WHIP client failed to start stream=%s, rolling back",
                    task.stream.c_str());
            notify(false, "whip client failed");
            do_stop(task.stream);
            return;
        }
    }
    active_stream_ = task.stream;
    active_whip_url_ = task.whip_url;
    notify(true, "");
}

void LocalEnginePushBridge::do_stop(const std::string& stream)
{
    const std::string app = engine_.app;
    const std::string estr = engine_.stream;
    zn_info("[local-engine] push_stop stream=%s (%s/%s)", stream.c_str(), app.c_str(),
            estr.c_str());

    /* 1. 停掉匹配的 WHIP 客户端 */
    std::string list_req = "/index/api/webrtc/client_list";
    if (!engine_.secret.empty()) {
        list_req = query_append(list_req, "secret", engine_.secret);
    }
    Json::Value jl;
    if (http_get_json(engine_.url, list_req, jl, nullptr) && jl["data"].isArray()) {
        for (const auto& item : jl["data"]) {
            if (!item.isObject()) {
                continue;
            }
            if (item.get("kind", "").asString() == "whip" &&
                item.get("app", "").asString() == app &&
                item.get("stream", "").asString() == estr) {
                std::string req = "/index/api/webrtc/client_stop";
                req = query_append(req, "id", item.get("id", "").asString());
                if (!engine_.secret.empty()) {
                    req = query_append(req, "secret", engine_.secret);
                }
                Json::Value js;
                http_get_json(engine_.url, req, js, nullptr);
            }
        }
    }

    /* 2. 停板端本地 RTP 推流并关 RTP 收流端口 */
    if (local_push_) {
        local_push_(false);
    }
    std::string close_req = "/index/api/rtp/close";
    close_req = query_append(close_req, "app", app);
    close_req = query_append(close_req, "stream", estr);
    if (!engine_.secret.empty()) {
        close_req = query_append(close_req, "secret", engine_.secret);
    }
    Json::Value jc;
    http_get_json(engine_.url, close_req, jc, nullptr);

    active_stream_.clear();
    active_whip_url_.clear();
}

} // namespace zsmart::transport
