#pragma once

#include "web/http_server.h"

#include <cstdint>
#include <string>

namespace zsmart::web {

/**
 * 配置 REST API：
 *   GET  /api/config        读取生效配置（runtime_overrides.json 存在时优先，
 *                           否则返回启动时的合并生效配置）
 *   POST /api/config        校验 + 原子写入 runtime_overrides.json（结构性配置需重启生效）
 *   GET  /api/capabilities  设备能力位（驱动前端 cap 门控）
 *   GET  /api/status        运行状态（uptime 等）
 *
 * 写回只改 runtime_overrides.json（加载优先级最高），不会改写
 * config.json / profiles/ / advanced.json 模板及其注释。
 * user/pass 非空时要求 HTTP Basic 鉴权。
 */
class ConfigApi {
public:
    ConfigApi(std::string overrides_path, std::string base_config_json,
              std::string user = std::string(),
              std::string pass = std::string());

    bool handle(const HttpRequest& req, HttpResponse& resp);

private:
    bool auth_ok(const HttpRequest& req) const;
    std::string read_config() const;
    bool write_config(const std::string& json, std::string& err) const;
    std::string capabilities_json() const;
    std::string status_json() const;

    std::string config_path_;       /* runtime_overrides.json 写回路径 */
    std::string base_config_json_;  /* 启动时合并归一化后的生效配置 */
    std::string user_;
    std::string pass_;
    int64_t start_ms_{0};
};

} // namespace zsmart::web
