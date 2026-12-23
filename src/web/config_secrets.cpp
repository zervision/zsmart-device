#include "web/config_secrets.h"

#include <json/json.h>

namespace zsmart::web {

const char* const kSecretMask = "********";

namespace {

bool is_mask(const Json::Value& v)
{
    return v.isString() && v.asString() == kSecretMask;
}

void mask_string(Json::Value& obj, const char* key)
{
    /* 旧版 jsoncpp 的非 const operator[] 会凭空建成员，先判存在。 */
    if (!obj.isObject() || !obj.isMember(key)) {
        return;
    }
    Json::Value& v = obj[key];
    if (v.isString() && !v.asString().empty()) {
        v = kSecretMask;
    }
}

void mask_ice_servers(Json::Value& webrtc)
{
    if (!webrtc.isObject() || !webrtc.isMember("ice_servers")) {
        return;
    }
    Json::Value& servers = webrtc["ice_servers"];
    if (!servers.isArray()) {
        return;
    }
    for (Json::Value& s : servers) {
        mask_string(s, "username");
        mask_string(s, "credential");
    }
}

void mask_all(Json::Value& root)
{
    mask_string(root, "upload_token");
    if (root.isMember("record")) {
        mask_string(root["record"], "upload_token");
    }
    if (root.isMember("signaling")) {
        mask_string(root["signaling"], "token");
    }
    if (root.isMember("web")) {
        /* 登录账号/密码在页面不可修改：GET 只看到掩码。 */
        mask_string(root["web"], "user");
        mask_string(root["web"], "password");
    }
    if (root.isMember("onvif")) {
        mask_string(root["onvif"], "password");
    }
    if (root.isMember("gb28181")) {
        mask_string(root["gb28181"], "password");
    }
    if (root.isMember("webrtc")) {
        /* webrtc.signaling_token 是板端预览页要用的观看 token（viewer 身份，
         * 页面同源读取），掩掉页面就无法连信令；只掩真正的设备身份与静态
         * TURN 账号。 */
        mask_ice_servers(root["webrtc"]);
    }
}

/* posted 中为掩码的字段恢复为 previous 的原值；previous 没有则删掉该键，
 * 避免把掩码字符串本身写进配置。 */
void restore_string(Json::Value& posted, const Json::Value& previous, const char* key)
{
    if (!posted.isObject() || !posted.isMember(key)) {
        return;
    }
    Json::Value& v = posted[key];
    if (!is_mask(v)) {
        return;
    }
    if (previous.isObject() && !previous[key].isNull()) {
        v = previous[key];
    } else {
        posted.removeMember(key);
    }
}

void restore_ice_servers(Json::Value& posted_webrtc, const Json::Value& previous_webrtc)
{
    if (!posted_webrtc.isObject()) {
        return;
    }
    Json::Value& servers = posted_webrtc["ice_servers"];
    if (!servers.isArray()) {
        return;
    }
    const Json::Value& prev_servers =
        previous_webrtc.isObject() ? previous_webrtc["ice_servers"] : Json::Value();
    for (Json::Value::UInt i = 0; i < servers.size(); ++i) {
        Json::Value& s = servers[i];
        if (!s.isObject()) {
            continue;
        }
        const Json::Value& prev =
            (prev_servers.isArray() && i < prev_servers.size()) ? prev_servers[i]
                                                                : Json::Value();
        for (const char* key : {"username", "credential"}) {
            /* 先判 isMember：非 const operator[] 会凭空建 null 成员，写回配置后
             * 解析端报 "username must be a string" 导致设备起不来。 */
            if (!s.isMember(key) || !is_mask(s[key])) {
                continue;
            }
            if (prev.isObject() && !prev[key].isNull()) {
                s[key] = prev[key];
            } else {
                s.removeMember(key);
            }
        }
    }
}

void restore_all(Json::Value& posted, const Json::Value& previous)
{
    restore_string(posted, previous, "upload_token");
    if (posted.isMember("record")) {
        restore_string(posted["record"], previous["record"], "upload_token");
    }
    if (posted.isMember("signaling")) {
        restore_string(posted["signaling"], previous["signaling"], "token");
    }
    if (posted.isMember("webrtc")) {
        restore_ice_servers(posted["webrtc"], previous["webrtc"]);
    }
    if (posted.isMember("onvif")) {
        restore_string(posted["onvif"], previous["onvif"], "password");
    }
    if (posted.isMember("gb28181")) {
        restore_string(posted["gb28181"], previous["gb28181"], "password");
    }
    /* web.user / web.password 不可经管理页修改：无论页面提交什么，
     * 一律恢复为上一版真值（上一版缺失则删键，回落到配置模板默认值）。 */
    if (posted.isMember("web") && posted["web"].isObject()) {
        for (const char* key : {"user", "password"}) {
            if (previous.isObject() && previous.isMember("web") &&
                previous["web"].isObject() && previous["web"].isMember(key)) {
                posted["web"][key] = previous["web"][key];
            } else if (posted["web"].isMember(key)) {
                posted["web"].removeMember(key);
            }
        }
    }
}

} // namespace

std::string mask_config_secrets(const std::string& json)
{
    Json::Value root;
    Json::Reader reader;
    if (!reader.parse(json, root, false) || !root.isObject()) {
        return json;
    }
    mask_all(root);
    Json::StyledWriter writer;
    return writer.write(root);
}

bool restore_config_secrets(const std::string& posted, const std::string& previous,
                            std::string& out, std::string& err)
{
    Json::Value root;
    Json::Reader reader;
    if (!reader.parse(posted, root, false) || !root.isObject()) {
        err = "invalid JSON";
        return false;
    }
    Json::Value prev;
    if (!previous.empty()) {
        Json::Reader prev_reader;
        /* 上一版解析失败按空处理：掩码字段直接删除，不写入掩码字符串。 */
        (void)prev_reader.parse(previous, prev, false);
    }
    restore_all(root, prev);
    Json::StyledWriter writer;
    out = writer.write(root);
    return true;
}

} // namespace zsmart::web
