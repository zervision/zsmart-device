#include "web/config_api.h"
#include "web/config_secrets.h"
#include "config/runtime_config.h"

#include <json/json.h>
#include <zn/util/log.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <sstream>
#include <vector>

namespace zsmart::web {
namespace {

int64_t now_ms()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch())
        .count();
}

/** 墙钟时间（Unix 纪元毫秒），与 now_ms 的单调时钟不同。 */
int64_t wall_ms()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch())
        .count();
}

/** 取 query 里的单个参数值（仅需 main/sub 这类短值，不做 URL 解码）。 */
std::string query_value(const std::string& query, const std::string& key)
{
    size_t pos = 0;
    while (pos < query.size()) {
        size_t end = query.find('&', pos);
        if (end == std::string::npos) {
            end = query.size();
        }
        const size_t eq = query.find('=', pos);
        if (eq != std::string::npos && eq < end &&
            query.compare(pos, eq - pos, key) == 0) {
            return query.substr(eq + 1, end - eq - 1);
        }
        pos = end + 1;
    }
    return std::string();
}

std::string b64decode(const std::string& in)
{
    static const std::string tbl =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    int val = 0, bits = -8;
    for (char c : in) {
        if (c == '\r' || c == '\n' || c == '=') {
            continue;
        }
        const size_t p = tbl.find(c);
        if (p == std::string::npos) {
            return std::string();
        }
        val = (val << 6) + static_cast<int>(p);
        bits += 6;
        if (bits >= 0) {
            out.push_back(static_cast<char>((val >> bits) & 0xFF));
            bits -= 8;
        }
    }
    return out;
}

constexpr int64_t kSessionTtlMs = 12LL * 3600 * 1000;
constexpr size_t kMaxSessions = 64;

int64_t steady_ms()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch())
        .count();
}

bool eq_ci_prefix(const std::string& s, const std::string& prefix)
{
    if (s.size() < prefix.size()) {
        return false;
    }
    for (size_t i = 0; i < prefix.size(); ++i) {
        char a = s[i], b = prefix[i];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

} // namespace

ConfigApi::ConfigApi(std::string overrides_path, std::string config_dir,
                     std::string base_config_json,
                     std::string user, std::string pass,
                     ApplyHandler apply_handler)
    : config_path_(std::move(overrides_path)),
      config_dir_(std::move(config_dir)),
      base_config_json_(std::move(base_config_json)),
      user_(std::move(user)), pass_(std::move(pass)),
      apply_handler_(std::move(apply_handler)), start_ms_(now_ms())
{
}

std::string ConfigApi::read_config() const
{
    /* 返回分层合并后的生效配置（advanced → profile → config → overrides）。
     * runtime_overrides.json 只是相对基线的最小 diff，直接返回会让管理页
     * 缺键（sensor 空、实时预览未启用等）。 */
    if (!config_dir_.empty()) {
        std::string effective;
        std::string error;
        if (ipc_mini::config::load_effective_json(config_dir_, effective, error) &&
            !effective.empty()) {
            return effective;
        }
        if (!error.empty()) {
            zn_warn("[web] effective config load failed: %s", error.c_str());
        }
    }
    if (!base_config_json_.empty()) {
        return base_config_json_;
    }
    std::ifstream in(config_path_, std::ios::binary);
    if (in) {
        std::ostringstream ss;
        ss << in.rdbuf();
        if (!ss.str().empty()) {
            return ss.str();
        }
    }
    return "{}";
}

bool ConfigApi::write_config(const std::string& json, std::string& err) const
{
    Json::Value root;
    Json::Reader reader;
    if (!reader.parse(json, root, false) || !root.isObject()) {
        err = "invalid JSON";
        return false;
    }
    const std::string tmp = config_path_ + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            err = "cannot open temp file";
            return false;
        }
        Json::StyledWriter writer;
        out << writer.write(root);
        out.flush();
    }
    if (std::rename(tmp.c_str(), config_path_.c_str()) != 0) {
        /* POSIX rename 原子替换；Windows 不支持覆盖，回退为先删再改。 */
        std::remove(config_path_.c_str());
        if (std::rename(tmp.c_str(), config_path_.c_str()) != 0) {
            err = "rename failed";
            std::remove(tmp.c_str());
            return false;
        }
    }
    return true;
}

bool ConfigApi::basic_ok(const HttpRequest& req) const
{
    const std::string auth = req.header("authorization");
    if (!eq_ci_prefix(auth, "Basic ")) {
        return false;
    }
    const std::string decoded = b64decode(auth.substr(6));
    if (decoded.empty()) {
        return false;
    }
    return decoded == (user_ + ":" + pass_);
}

std::string ConfigApi::cookie_sid(const HttpRequest& req) const
{
    const std::string cookie = req.header("cookie");
    if (cookie.empty()) {
        return std::string();
    }
    const std::string name = "zsmart_sid=";
    size_t pos = 0;
    while (pos < cookie.size()) {
        size_t end = cookie.find(';', pos);
        if (end == std::string::npos) {
            end = cookie.size();
        }
        std::string item = cookie.substr(pos, end - pos);
        size_t a = 0;
        while (a < item.size() && (item[a] == ' ' || item[a] == '\t')) ++a;
        item = item.substr(a);
        if (item.compare(0, name.size(), name) == 0) {
            std::string sid = item.substr(name.size());
            while (!sid.empty() && (sid.back() == ' ' || sid.back() == '\t')) {
                sid.pop_back();
            }
            return sid;
        }
        pos = end + 1;
    }
    return std::string();
}

bool ConfigApi::session_valid(const std::string& sid) const
{
    if (sid.empty()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(sessions_mu_);
    auto it = sessions_.find(sid);
    if (it == sessions_.end()) {
        return false;
    }
    if (it->second.expire_ms <= steady_ms()) {
        sessions_.erase(it);
        return false;
    }
    return true;
}

std::string ConfigApi::create_session()
{
    std::random_device rd;
    std::mt19937_64 gen((static_cast<uint64_t>(rd()) << 32) ^ rd() ^
                        static_cast<uint64_t>(steady_ms()));
    char buf[33];
    std::snprintf(buf, sizeof(buf), "%016llx%016llx",
                  static_cast<unsigned long long>(gen()),
                  static_cast<unsigned long long>(gen()));
    std::string sid(buf, 32);
    std::lock_guard<std::mutex> lock(sessions_mu_);
    const int64_t now = steady_ms();
    for (auto it = sessions_.begin(); it != sessions_.end();) {
        if (it->second.expire_ms <= now) {
            it = sessions_.erase(it);
        } else {
            ++it;
        }
    }
    if (sessions_.size() >= kMaxSessions) {
        /* 会话数上限：淘汰最早过期的（设备本地管理台并发极低）。 */
        auto oldest = sessions_.begin();
        for (auto it = sessions_.begin(); it != sessions_.end(); ++it) {
            if (it->second.expire_ms < oldest->second.expire_ms) {
                oldest = it;
            }
        }
        sessions_.erase(oldest);
    }
    sessions_[sid] = Session{user_, now + kSessionTtlMs};
    return sid;
}

void ConfigApi::end_session(const std::string& sid)
{
    if (sid.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(sessions_mu_);
    sessions_.erase(sid);
}

bool ConfigApi::auth_ok(const HttpRequest& req) const
{
    if (user_.empty()) {
        return true; /* 未配置账号：开放（仅建议内网） */
    }
    if (basic_ok(req)) {
        return true;
    }
    return session_valid(cookie_sid(req));
}

bool ConfigApi::handle_login(const HttpRequest& req, HttpResponse& resp)
{
    if (req.method != "POST") {
        resp.status = 405;
        resp.body = "{\"code\":-405,\"msg\":\"POST only\"}";
        return true;
    }
    Json::Value root;
    Json::Reader reader;
    if (!reader.parse(req.body, root, false) || !root.isObject()) {
        resp.status = 400;
        resp.body = "{\"code\":-400,\"msg\":\"invalid JSON\"}";
        return true;
    }
    const std::string u = root["user"].isString() ? root["user"].asString() : "";
    const std::string pw =
        root["password"].isString() ? root["password"].asString() : "";
    if (user_.empty() || u != user_ || pw != pass_) {
        zn_warn("[web] login failed for user '%s'", u.c_str());
        resp.status = 401;
        resp.body = "{\"code\":-401,\"msg\":\"invalid username or password\"}";
        return true;
    }
    const std::string sid = create_session();
    resp.status = 200;
    resp.extra_headers.push_back(
        "Set-Cookie: zsmart_sid=" + sid +
        "; HttpOnly; SameSite=Lax; Path=/; Max-Age=43200");
    resp.body = "{\"code\":0,\"msg\":\"ok\",\"user\":\"" + u + "\"}";
    zn_info("[web] login ok for user '%s'", u.c_str());
    return true;
}

bool ConfigApi::handle_logout(const HttpRequest& req, HttpResponse& resp)
{
    if (req.method != "POST") {
        resp.status = 405;
        resp.body = "{\"code\":-405,\"msg\":\"POST only\"}";
        return true;
    }
    end_session(cookie_sid(req));
    resp.status = 200;
    resp.extra_headers.push_back(
        "Set-Cookie: zsmart_sid=; HttpOnly; SameSite=Lax; Path=/; Max-Age=0");
    resp.body = "{\"code\":0,\"msg\":\"ok\"}";
    return true;
}

std::string ConfigApi::capabilities_json() const
{
    Json::Value root;
    Json::Reader reader;
    reader.parse(read_config(), root, false);

    Json::Value cap;
    const Json::Value& sensor = root["sensor"];
    cap["sensor"] = sensor.isObject() ? sensor["name"].asString() : "";
    cap["width"] = sensor.isObject() ? sensor["width"].asInt() : 0;
    cap["height"] = sensor.isObject() ? sensor["height"].asInt() : 0;
    cap["fps"] = sensor.isObject() ? sensor["fps"].asInt() : 0;

    bool h265 = false;
    const Json::Value& streams = root["streams"];
    if (streams.isObject()) {
        for (const char* k : {"main", "sub"}) {
            const Json::Value& enc = streams[k]["encoder"]["mode"];
            if (enc.isString() && enc.asString().find("265") != std::string::npos) {
                h265 = true;
            }
        }
    }
    cap["h265"] = h265;

    const Json::Value& audio = root["audio"];
    cap["audio"] = audio.isObject() && audio["enable"].asBool();
    const Json::Value& ai = root["streams"]["ai"];
    cap["ai"] = ai.isObject() && ai["enable"].asBool();
    cap["aiEngine"] = ai.isObject() ? ai["engine"].asString() : "";
    const Json::Value& rec = root["record"];
    cap["record"] = rec.isObject() && rec["enable"].asBool();
    const Json::Value& ev = root["events"];
    cap["events"] = ev.isArray() ? static_cast<int>(ev.size()) : 0;

    Json::FastWriter w;
    return w.write(cap);
}

std::string ConfigApi::status_json() const
{
    const int64_t up_ms = now_ms() - start_ms_;
    const char* tz = std::getenv("TZ");
    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "{\"code\":0,\"uptime_s\":%lld,\"now_ms\":%lld,"
                  "\"time_ms\":%lld,\"timezone\":\"%s\"}\n",
                  (long long)(up_ms / 1000), (long long)now_ms(),
                  (long long)wall_ms(), tz ? tz : "");
    return std::string(buf);
}

bool ConfigApi::handle_snapshot(const HttpRequest& req, HttpResponse& resp)
{
    if (req.method != "GET") {
        resp.status = 405;
        resp.body = "{\"code\":-405,\"msg\":\"GET only\"}";
        return true;
    }
    if (!snapshot_handler_) {
        resp.status = 503;
        resp.body = "{\"code\":-503,\"msg\":\"snapshot not available\"}";
        return true;
    }
    const std::string stream = query_value(req.query, "stream");
    const int stream_id = stream == "main" ? 0 : (stream == "sub" ? 1 : 0);
    std::vector<uint8_t> jpeg;
    if (!snapshot_handler_(stream_id, jpeg) || jpeg.empty()) {
        resp.status = 500;
        resp.body = "{\"code\":-500,\"msg\":\"snapshot failed\"}";
        return true;
    }
    resp.status = 200;
    resp.content_type = "image/jpeg";
    resp.extra_headers.push_back("Cache-Control: no-store");
    resp.body.assign(reinterpret_cast<const char*>(jpeg.data()), jpeg.size());
    return true;
}

bool ConfigApi::handle_telemetry(const HttpRequest& req, HttpResponse& resp)
{
    if (req.method != "GET") {
        resp.status = 405;
        resp.body = "{\"code\":-405,\"msg\":\"GET only\"}";
        return true;
    }
    if (!telemetry_handler_) {
        resp.status = 200;
        resp.body = "{\"code\":0,\"available\":false}\n";
        return true;
    }
    resp.status = 200;
    resp.body = telemetry_handler_();
    return true;
}

bool ConfigApi::handle_time(const HttpRequest& req, HttpResponse& resp)
{
    if (req.method == "GET") {
        char buf[160];
        const char* tz = std::getenv("TZ");
        std::snprintf(buf, sizeof(buf),
                      "{\"code\":0,\"epoch_ms\":%lld,\"timezone\":\"%s\"}\n",
                      (long long)wall_ms(), tz ? tz : "");
        resp.status = 200;
        resp.body = buf;
        return true;
    }
    if (req.method != "POST" && req.method != "PUT") {
        resp.status = 405;
        resp.body = "{\"code\":-405,\"msg\":\"GET/POST only\"}";
        return true;
    }
    if (!time_set_handler_) {
        resp.status = 503;
        resp.body = "{\"code\":-503,\"msg\":\"time setting not available\"}";
        return true;
    }
    Json::Value root;
    Json::Reader reader;
    if (!reader.parse(req.body, root, false) || !root.isObject() ||
        !root["epoch_ms"].isNumeric()) {
        resp.status = 400;
        resp.body = "{\"code\":-400,\"msg\":\"invalid JSON\"}";
        return true;
    }
    std::string err;
    const int64_t epoch_ms = static_cast<int64_t>(root["epoch_ms"].asDouble());
    if (!time_set_handler_(epoch_ms, &err)) {
        resp.status = 500;
        resp.body = "{\"code\":-500,\"msg\":\"" + err + "\"}";
        return true;
    }
    resp.status = 200;
    resp.body = "{\"code\":0,\"msg\":\"ok\",\"epoch_ms\":" +
        std::to_string(wall_ms()) + "}\n";
    return true;
}

bool ConfigApi::handle_reboot(const HttpRequest& req, HttpResponse& resp)
{
    if (req.method != "POST") {
        resp.status = 405;
        resp.body = "{\"code\":-405,\"msg\":\"POST only\"}";
        return true;
    }
    if (!reboot_handler_) {
        resp.status = 503;
        resp.body = "{\"code\":-503,\"msg\":\"reboot not available\"}";
        return true;
    }
    reboot_handler_();
    resp.status = 200;
    resp.body = "{\"code\":0,\"msg\":\"rebooting\"}\n";
    return true;
}

bool ConfigApi::handle(const HttpRequest& req, HttpResponse& resp)
{
    resp.content_type = "application/json; charset=utf-8";

    const std::string& p = req.path;

    /* ── 会话 ─────────────────────────────────────────────────────────── */
    if (p == "/api/session") {
        const bool authed = auth_ok(req);
        Json::Value body(Json::objectValue);
        body["code"] = 0;
        body["authenticated"] = authed;
        body["user"] = authed ? user_ : std::string();
        /* 登录页展示设备身份（非敏感字段）：型号 / 设备 ID / 固件版本。 */
        Json::Value cfg;
        Json::Reader reader;
        if (reader.parse(read_config(), cfg, false) && cfg.isObject()) {
            Json::Value dev(Json::objectValue);
            const Json::Value& device = cfg["device"];
            const Json::Value& onvif = cfg["onvif"];
            dev["name"] = device.isObject() ? device["name"].asString() : std::string();
            dev["model"] = onvif.isObject() ? onvif["model"].asString() : std::string();
            dev["device_id"] = cfg["device_id"].isString()
                ? cfg["device_id"].asString() : std::string();
            dev["firmware"] = onvif.isObject()
                ? onvif["firmware_version"].asString() : std::string();
            body["device"] = dev;
        }
        Json::FastWriter writer;
        resp.status = 200;
        resp.body = writer.write(body);
        return true;
    }
    if (p == "/api/login") {
        return handle_login(req, resp);
    }
    if (p == "/api/logout") {
        return handle_logout(req, resp);
    }

    /* ── 静态页面门禁 ─────────────────────────────────────────────────── */
    if (p == "/" || p == "/index.html" || p == "/login.html") {
        const bool authed = auth_ok(req);
        const bool want_login = (p == "/login.html");
        if (authed == want_login) {
            resp.status = 302;
            resp.content_type = "text/plain; charset=utf-8";
            resp.extra_headers.push_back(want_login ? "Location: /"
                                                    : "Location: /login.html");
            resp.body.clear();
            return true;
        }
        return false; /* 交给静态文件服务 */
    }

    if (p == "/api/capabilities") {
        if (!auth_ok(req)) {
            resp.status = 401;
            resp.body = "{\"code\":-401,\"msg\":\"unauthorized\"}";
            return true;
        }
        if (req.method != "GET") {
            resp.status = 405;
            resp.body = "{\"code\":-405,\"msg\":\"GET only\"}";
            return true;
        }
        resp.status = 200;
        resp.body = capabilities_json();
        return true;
    }
    if (p == "/api/status") {
        if (!auth_ok(req)) {
            resp.status = 401;
            resp.body = "{\"code\":-401,\"msg\":\"unauthorized\"}";
            return true;
        }
        resp.status = 200;
        resp.body = status_json();
        return true;
    }
    if (p == "/api/snapshot" || p == "/api/telemetry" || p == "/api/time" ||
        p == "/api/reboot") {
        if (!auth_ok(req)) {
            resp.status = 401;
            resp.body = "{\"code\":-401,\"msg\":\"unauthorized\"}";
            return true;
        }
        if (p == "/api/snapshot") {
            return handle_snapshot(req, resp);
        }
        if (p == "/api/telemetry") {
            return handle_telemetry(req, resp);
        }
        if (p == "/api/time") {
            return handle_time(req, resp);
        }
        return handle_reboot(req, resp);
    }
    if (p == "/api/config/secret") {
        if (!auth_ok(req)) {
            resp.status = 401;
            resp.body = "{\"code\":-401,\"msg\":\"unauthorized\"}";
            return true;
        }
        if (req.method != "GET") {
            resp.status = 405;
            resp.body = "{\"code\":-405,\"msg\":\"GET only\"}";
            return true;
        }
        /* 管理页点“眼睛”时按字段路径按需取明文，避免 GET /api/config
         * 一次性把全部密钥下发到页面。 */
        std::string value;
        const std::string path = query_value(req.query, "path");
        if (!reveal_config_secret(read_config(), path, value)) {
            resp.status = 404;
            resp.body = "{\"code\":-404,\"msg\":\"secret not available\"}";
            return true;
        }
        Json::Value body;
        body["code"] = 0;
        body["value"] = value;
        Json::FastWriter writer;
        resp.status = 200;
        resp.body = writer.write(body);
        return true;
    }
    if (p == "/api/config") {
        if (!auth_ok(req)) {
            resp.status = 401;
            resp.body = "{\"code\":-401,\"msg\":\"unauthorized\"}";
            return true;
        }
        if (req.method == "GET") {
            resp.status = 200;
            /* 敏感字段（device/viewer token、上传 token、TURN 账号）一律掩码：
             * 管理页无鉴权时也能读配置，但拿不到真值。 */
            resp.body = mask_config_secrets(read_config());
            return true;
        }
        if (req.method == "POST" || req.method == "PUT") {
            std::string restored;
            std::string rerr;
            if (!restore_config_secrets(req.body, read_config(), restored, rerr)) {
                resp.status = 400;
                resp.body = "{\"code\":-400,\"msg\":\"" + rerr + "\"}";
                return true;
            }
            /* 只把相对分层基线的差异落盘（最小 diff），这样页面没改的键
             * 仍跟随 advanced/profile/config 的变化，不会整份冻在 overrides 里。
             * 基线不可用（如旧版配置回退）时退回写整份生效配置。 */
            std::string to_write = restored;
            std::string diff_json, diff_err;
            if (!config_dir_.empty() &&
                ipc_mini::config::compute_overrides_diff(config_dir_, restored,
                                                         diff_json, diff_err)) {
                to_write = diff_json;
            } else if (!diff_err.empty()) {
                zn_warn("[web] overrides diff failed (%s), write full config",
                        diff_err.c_str());
            }
            std::string err;
            if (!write_config(to_write, err)) {
                resp.status = 400;
                resp.body = "{\"code\":-400,\"msg\":\"" + err + "\"}";
                return true;
            }
            zn_info("[web] config saved via API (%zu bytes)", restored.size());
            std::string apply_json;
            if (apply_handler_) {
                apply_json = apply_handler_();
            }
            if (apply_json.empty()) {
                resp.status = 200;
                resp.body =
                    "{\"code\":0,\"msg\":\"saved; restart required to apply\","
                    "\"restart\":true}";
            } else {
                resp.status = 200;
                resp.body = "{\"code\":0,\"msg\":\"saved\",\"apply\":" +
                    apply_json + "}";
            }
            return true;
        }
        resp.status = 405;
        resp.body = "{\"code\":-405,\"msg\":\"GET/POST only\"}";
        return true;
    }
    /* 未识别 API：交回服务器按 404 处理 */
    return false;
}

} // namespace zsmart::web
