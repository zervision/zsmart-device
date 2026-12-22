#include "web/config_api.h"
#include "web/config_secrets.h"
#include "config/runtime_config.h"

#include <json/json.h>
#include <zn/util/log.h>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace zsmart::web {
namespace {

int64_t now_ms()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch())
        .count();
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

std::string json_str(const char* s)
{
    return std::string(s ? s : "");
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

bool ConfigApi::auth_ok(const HttpRequest& req) const
{
    if (user_.empty()) {
        return true; /* 未配置账号：开放（仅建议内网） */
    }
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
    char buf[128];
    std::snprintf(buf, sizeof(buf),
                  "{\"code\":0,\"uptime_s\":%lld,\"now_ms\":%lld}\n",
                  (long long)(up_ms / 1000), (long long)now_ms());
    return std::string(buf);
}

bool ConfigApi::handle(const HttpRequest& req, HttpResponse& resp)
{
    resp.content_type = "application/json; charset=utf-8";

    const std::string& p = req.path;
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
