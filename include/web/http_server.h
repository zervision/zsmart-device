#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace zsmart::web {

struct HttpRequest {
    std::string method;
    std::string path;    /* 不含 query */
    std::string query;
    std::map<std::string, std::string> headers; /* key 小写 */
    std::string body;

    std::string header(const std::string& name) const
    {
        auto it = headers.find(name);
        return it == headers.end() ? std::string() : it->second;
    }
};

struct HttpResponse {
    int status{200};
    std::string content_type{"application/json; charset=utf-8"};
    std::string body;
    std::vector<std::string> extra_headers; /* 原始头行，不含 CRLF */
};

/* 返回 true 表示已处理（用 resp）；false 则回落静态文件（/api/ 开头路径回落 404）。
 * 所有路径都会先调用 ApiHandler，便于做登录态门禁/重定向。 */
using ApiHandler = std::function<bool(const HttpRequest&, HttpResponse&)>;

/**
 * 极简内嵌 HTTP 服务器（固定小线程池并发处理，Connection: close）。
 * 面向设备本地管理台 + ONVIF 反代：并发低，但单个慢连接（如上游反代等待）
 * 不能阻塞其它请求（标准 ONVIF 平台会连续发多条 SOAP 请求）。
 */
class HttpServer {
public:
    /* 前缀反代到本机上游（设备端把 /onvif/* 合并到 80，转发到引擎内嵌 HTTP）。
     * prefix 为空 = 关闭反代。响应按原始字节透传（状态行/头/体不改写）。 */
    struct ProxyOptions {
        std::string prefix;
        std::string host{"127.0.0.1"};
        int port{8080};
    };

    struct Options {
        std::string host{"0.0.0.0"};
        int port{80};
        std::string www_root;   /* 静态根目录 */
        ProxyOptions proxy;
    };

    HttpServer(Options opts, ApiHandler api);
    ~HttpServer();

    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    bool start();
    void stop();
    bool running() const { return running_.load(); }

private:
    void run();
    void worker_loop();
    bool handle_connection(int fd);
    bool serve_static(const HttpRequest& req, HttpResponse& resp);
    bool proxy_request(int fd, const HttpRequest& req);

    Options opts_;
    ApiHandler api_;
    int listen_fd_{-1};
    std::atomic<bool> running_{false};
    std::thread thread_;

    /* 连接分发：accept 线程入队，固定数量工作线程处理，避免慢连接阻塞其它请求。 */
    std::vector<std::thread> workers_;
    std::deque<int> conn_queue_;
    std::mutex queue_mu_;
    std::condition_variable queue_cv_;
    bool stopping_{false};
};

} // namespace zsmart::web
