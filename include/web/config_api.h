#pragma once

#include "web/http_server.h"

#include <cstdint>
#include <string>

namespace zsmart::web {

/**
 * 配置 REST API：
 *   GET  /api/config        读取 ipc_mini.json（原样返回）
 *   POST /api/config        校验 + 原子写回（结构性配置需重启生效）
 *   GET  /api/capabilities  设备能力位（驱动前端 cap 门控）
 *   GET  /api/status        运行状态（uptime 等）
 *
 * user/pass 非空时要求 HTTP Basic 鉴权。
 */
class ConfigApi {
public:
    ConfigApi(std::string config_path, std::string user = std::string(),
              std::string pass = std::string());

    bool handle(const HttpRequest& req, HttpResponse& resp);

private:
    bool auth_ok(const HttpRequest& req) const;
    std::string read_config() const;
    bool write_config(const std::string& json, std::string& err) const;
    std::string capabilities_json() const;
    std::string status_json() const;

    std::string config_path_;
    std::string user_;
    std::string pass_;
    int64_t start_ms_{0};
};

} // namespace zsmart::web
