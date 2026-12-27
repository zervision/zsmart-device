#pragma once

#include "web/http_server.h"

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace zsmart::web {

/**
 * 配置 REST API：
 *   GET  /api/config/secret?path=...  取单个敏感字段明文（管理页“眼睛”）
 *   GET  /api/config        读取生效配置（runtime_overrides.json 存在时优先，
 *                           否则返回启动时的合并生效配置）
 *   POST /api/config        校验 + 原子写入 runtime_overrides.json，随后调用
 *                           ApplyHandler 热应用配置；响应 apply 字段给出
 *                           applied / restarted / need_restart 分类结果
 *   GET  /api/capabilities  设备能力位（驱动前端 cap 门控）
 *   GET  /api/status        运行状态（uptime 等）
 *   GET  /api/telemetry     运行期遥测（曝光/QP/实测帧率，只读）
 *   GET  /api/snapshot      抓拍一帧 JPEG（?stream=main|sub）
 *   GET  /api/time          当前系统时间；POST 手动校时（{"epoch_ms":..}）
 *   POST /api/reboot        重启设备（返回响应后执行）
 *   GET  /api/session       当前登录态（免鉴权）
 *   POST /api/login         校验 web.user/web.password，签发会话 Cookie
 *   POST /api/logout        注销会话
 *
 * 登录态：内存会话 + Cookie（zsmart_sid，HttpOnly）。未登录访问
 * / 或 /index.html 重定向到 /login.html；已登录访问 /login.html 重定向 /。
 * 账号密码只在配置文件里维护，管理页不可修改（GET 返回掩码，POST 强制恢复旧值）。
 *
 * 写回只改 runtime_overrides.json（加载优先级最高），不会改写
 * config.json / profiles/ / advanced.json 模板及其注释。
 * user/pass 非空时要求 Cookie 会话或 HTTP Basic 鉴权。
 */
class ConfigApi {
public:
    /** 保存后热应用回调：返回 JSON 对象字符串（如 {"ok":true,"applied":[...]}），空串表示不支持热应用。 */
    using ApplyHandler = std::function<std::string()>;

    ConfigApi(std::string overrides_path, std::string config_dir,
              std::string base_config_json,
              std::string user = std::string(),
              std::string pass = std::string(),
              ApplyHandler apply_handler = ApplyHandler());

    /** 按需注入的设备能力钩子（main 里接真实管线；空 = 该能力不可用）。 */
    /** 抓拍 JPEG：stream_id 0=main 1=sub；成功返回 true 并填充 out。 */
    using SnapshotHandler = std::function<bool(int stream_id, std::vector<uint8_t>& out)>;
    void set_snapshot_handler(SnapshotHandler handler) { snapshot_handler_ = std::move(handler); }
    /** 遥测 JSON 字符串（与 /api/status 同风格，直接作为响应体）。 */
    using TelemetryHandler = std::function<std::string()>;
    void set_telemetry_handler(TelemetryHandler handler) { telemetry_handler_ = std::move(handler); }
    /** 手动校时：成功返回 true。 */
    using TimeSetHandler = std::function<bool(int64_t epoch_ms, std::string* error)>;
    void set_time_set_handler(TimeSetHandler handler) { time_set_handler_ = std::move(handler); }
    /** 重启设备：负责在响应发出后异步执行。 */
    using RebootHandler = std::function<void()>;
    void set_reboot_handler(RebootHandler handler) { reboot_handler_ = std::move(handler); }

    bool handle(const HttpRequest& req, HttpResponse& resp);

private:
    struct Session {
        std::string user;
        int64_t expire_ms{0};
    };

    bool auth_ok(const HttpRequest& req) const;
    bool basic_ok(const HttpRequest& req) const;
    std::string cookie_sid(const HttpRequest& req) const;
    bool session_valid(const std::string& sid) const;
    std::string create_session();
    void end_session(const std::string& sid);
    bool handle_login(const HttpRequest& req, HttpResponse& resp);
    bool handle_logout(const HttpRequest& req, HttpResponse& resp);
    std::string read_config() const;
    bool write_config(const std::string& json, std::string& err) const;
    std::string capabilities_json() const;
    std::string status_json() const;
    bool handle_snapshot(const HttpRequest& req, HttpResponse& resp);
    bool handle_telemetry(const HttpRequest& req, HttpResponse& resp);
    bool handle_time(const HttpRequest& req, HttpResponse& resp);
    bool handle_reboot(const HttpRequest& req, HttpResponse& resp);

    std::string config_path_;       /* runtime_overrides.json 写回路径 */
    std::string config_dir_;        /* 配置目录：保存时计算最小 diff 用 */
    std::string base_config_json_;  /* 启动时合并归一化后的生效配置 */
    std::string user_;
    std::string pass_;
    ApplyHandler apply_handler_;
    SnapshotHandler snapshot_handler_;
    TelemetryHandler telemetry_handler_;
    TimeSetHandler time_set_handler_;
    RebootHandler reboot_handler_;
    int64_t start_ms_{0};
    mutable std::mutex sessions_mu_;
    mutable std::unordered_map<std::string, Session> sessions_;
};

} // namespace zsmart::web
