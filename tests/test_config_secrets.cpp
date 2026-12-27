/*
 * 配置敏感字段掩码：GET 掩码、POST 掩码回传恢复原值。
 * 契约目标（安全文档 M1-1.2）：管理页拿不到 device token、上传 token、
 * 静态 TURN 账号的真值；保存时这些字段不被掩码覆盖。webrtc.signaling_token
 * 是板端预览页连信令要用的观看 token，故意不掩码。
 */
#include "web/config_secrets.h"

#include <json/json.h>
#include <cstdio>
#include <string>

static int g_failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,     \
                         #cond);                                             \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

static const char* kBaseConfig = R"({
    "device_id": "door-1",
    "upload_token": "up-secret",
    "signaling": { "url": "ws://host/ws", "token": "dev-token" },
    "webrtc": {
        "signaling_url": "ws://host/ws",
        "signaling_token": "viewer-token",
        "ice_servers": [
            { "urls": "stun:host:3478" },
            { "urls": "turn:host:3478", "username": "turn-user", "credential": "turn-pass" }
        ]
    },
    "record": { "upload_token": "rec-secret" }
})";

static Json::Value parse(const std::string& s)
{
    Json::Value v;
    Json::Reader r;
    if (!r.parse(s, v, false)) {
        std::fprintf(stderr, "parse failed: %s\n", s.c_str());
    }
    return v;
}

int main()
{
    /* 1) GET：所有敏感字段被掩码，非敏感字段保持不变。 */
    {
        const Json::Value m = parse(zsmart::web::mask_config_secrets(kBaseConfig));
        CHECK(m["upload_token"].asString() == zsmart::web::kSecretMask);
        CHECK(m["signaling"]["token"].asString() == zsmart::web::kSecretMask);
        /* viewer 观看 token 不掩码：板端预览页要直接用来连信令 */
        CHECK(m["webrtc"]["signaling_token"].asString() == "viewer-token");
        CHECK(m["record"]["upload_token"].asString() == zsmart::web::kSecretMask);
        CHECK(m["webrtc"]["ice_servers"][Json::Value::UInt(1)]["username"].asString() ==
              zsmart::web::kSecretMask);
        CHECK(m["webrtc"]["ice_servers"][Json::Value::UInt(1)]["credential"].asString() ==
              zsmart::web::kSecretMask);
        /* ice_servers[0] 本来就没有账号，不应凭空出现 */
        CHECK(!m["webrtc"]["ice_servers"][Json::Value::UInt(0)].isMember("username"));
        CHECK(m["device_id"].asString() == "door-1");
        CHECK(m["signaling"]["url"].asString() == "ws://host/ws");
    }

    /* 2) POST 回传掩码：恢复上一版真值，配置里的真值不被掩码覆盖。 */
    {
        const std::string masked = zsmart::web::mask_config_secrets(kBaseConfig);
        std::string out;
        std::string err;
        CHECK(zsmart::web::restore_config_secrets(masked, kBaseConfig, out, err));
        const Json::Value r = parse(out);
        CHECK(r["upload_token"].asString() == "up-secret");
        CHECK(r["signaling"]["token"].asString() == "dev-token");
        CHECK(r["webrtc"]["signaling_token"].asString() == "viewer-token");
        CHECK(r["record"]["upload_token"].asString() == "rec-secret");
        CHECK(r["webrtc"]["ice_servers"][Json::Value::UInt(1)]["username"].asString() == "turn-user");
        CHECK(r["webrtc"]["ice_servers"][Json::Value::UInt(1)]["credential"].asString() == "turn-pass");
        /* 原本没有账号的 stun 条目写回后也不能凭空多出 null 字段（解析端会报
         * "username must be a string" 导致设备起不来）。 */
        CHECK(!r["webrtc"]["ice_servers"][Json::Value::UInt(0)].isMember("username"));
        CHECK(!r["webrtc"]["ice_servers"][Json::Value::UInt(0)].isMember("credential"));
    }

    /* 3) 用户在页面显式改了别的字段 + 掩码回传：非敏感字段用新值，敏感字段保留旧值。 */
    {
        Json::Value m = parse(zsmart::web::mask_config_secrets(kBaseConfig));
        m["webrtc"]["signaling_url"] = "ws://newhost/ws";
        Json::StyledWriter w;
        std::string out;
        std::string err;
        CHECK(zsmart::web::restore_config_secrets(w.write(m), kBaseConfig, out, err));
        const Json::Value r = parse(out);
        CHECK(r["webrtc"]["signaling_url"].asString() == "ws://newhost/ws");
        CHECK(r["webrtc"]["signaling_token"].asString() == "viewer-token");
    }

    /* 4) 显式清空：用户发空串表示真的清掉，不被恢复。 */
    {
        std::string posted = kBaseConfig;
        Json::Value p = parse(posted);
        p["signaling"]["token"] = "";
        Json::StyledWriter w;
        std::string out;
        std::string err;
        CHECK(zsmart::web::restore_config_secrets(w.write(p), kBaseConfig, out, err));
        CHECK(parse(out)["signaling"]["token"].asString().empty());
    }

    /* 5) 上一版没有该字段：掩码不能被写回配置，字段应被删除。 */
    {
        const std::string prev = R"({"device_id":"door-1"})";
        const std::string posted = R"({"device_id":"door-1","signaling":{"token":"********"}})";
        std::string out;
        std::string err;
        CHECK(zsmart::web::restore_config_secrets(posted, prev, out, err));
        const Json::Value r = parse(out);
        CHECK(!r["signaling"].isMember("token"));
    }

    /* 6) 按字段揭示明文：只允许白名单路径，登录账号密码不可揭示。 */
    {
        std::string out;
        CHECK(zsmart::web::reveal_config_secret(kBaseConfig, "signaling.token", out));
        CHECK(out == "dev-token");
        CHECK(zsmart::web::reveal_config_secret(kBaseConfig, "onvif.password", out) == false);
        CHECK(zsmart::web::reveal_config_secret(kBaseConfig, "upload_token", out));
        CHECK(out == "up-secret");
        CHECK(zsmart::web::reveal_config_secret(kBaseConfig, "record.upload_token", out));
        CHECK(out == "rec-secret");
        CHECK(zsmart::web::reveal_config_secret(kBaseConfig, "webrtc.ice_servers[1].credential", out));
        CHECK(out == "turn-pass");
        CHECK(!zsmart::web::reveal_config_secret(kBaseConfig, "webrtc.ice_servers[0].username", out));
        CHECK(!zsmart::web::reveal_config_secret(kBaseConfig, "device_id", out));
        CHECK(!zsmart::web::reveal_config_secret(kBaseConfig, "web.password", out));
        CHECK(!zsmart::web::reveal_config_secret(kBaseConfig, "webrtc.ice_servers[-1].credential", out));
    }

    /* 7) 非法 JSON：GET 原样返回，POST 报错。 */
    {
        CHECK(zsmart::web::mask_config_secrets("{oops") == "{oops");
        std::string out;
        std::string err;
        CHECK(!zsmart::web::restore_config_secrets("{oops", kBaseConfig, out, err));
        CHECK(!err.empty());
    }

    if (g_failures) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("config_secrets: all checks passed\n");
    return 0;
}
