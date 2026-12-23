#pragma once

#include <string>

namespace zsmart::web {

/**
 * 配置里的敏感字段掩码：管理台 GET 一律返回掩码值，POST 回写时
 * 掩码字段恢复成上一版真值。避免局域网页面/浏览器直接拿到 device token、
 * viewer token、上传 token 与 TURN 账号。
 *
 * 敏感路径（写死在下面的表里，新增密钥字段要同步）：
 *   upload_token
 *   record.upload_token
 *   signaling.token
 *   webrtc.signaling_token
 *   webrtc.ice_servers[].username / credential
 *   web.user / web.password（且 POST 时强制恢复旧值，页面不可修改）
 *   onvif.password / gb28181.password
 */

/** 掩码占位值；GET 返回它，POST 原样回传表示"保持原值"。 */
extern const char* const kSecretMask;

/** 把敏感字段替换为 kSecretMask；JSON 解析失败时原样返回。 */
std::string mask_config_secrets(const std::string& json);

/**
 * POST 写回前恢复敏感字段：
 *   - posted 中值为 kSecretMask 的字段，取 previous 同路径的原值；
 *   - previous 没有该字段（或路径越界）时删除该字段；
 *   - 其余字段原样保留。
 * 解析失败返回 false 并写 err。
 */
bool restore_config_secrets(const std::string& posted, const std::string& previous,
                            std::string& out, std::string& err);

} // namespace zsmart::web
