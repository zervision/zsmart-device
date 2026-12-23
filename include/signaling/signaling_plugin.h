#pragma once

#include "config/runtime_config.h"
#include "core/protocol_plugin.h"
#include "transport/media_push_bridge.h"

#include <zsignal/zsignal.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <string>

namespace zsmart::signaling {

/**
 * SignalingPlugin —— 板端 zsignal 信令接入插件（协议插件之一）。
 *
 * 生命周期与 RtpPushPlugin 一致：Application 启动/停止。职责：
 *   - 常驻 WS 连接云端信令服务器（device.hello/welcome、心跳、自动重连）
 *   - stream.start / stream.stop -> IMediaPushBridge 按需启停媒体推流
 *   - ai.subscribe 订阅开关 -> 按需启停设备 AI 检测流（stream_id=2，on_demand 模式）
 *   - detection_source 结果 -> zsig_client_send_detect（服务端按订阅转发）
 *   - control.request -> 可选业务处理（未注册时自动回复 unsupported）
 */
class SignalingPlugin final : public ipc_mini::core::IProtocolPlugin {
public:
    using ControlHandler = std::function<bool(zsig_client* client, const std::string& ref,
                                              const std::string& channel,
                                              const std::string& payload_json)>;

    SignalingPlugin(ipc_mini::config::SignalingConfig config,
                    std::shared_ptr<zsmart::transport::IMediaPushBridge> bridge);
    ~SignalingPlugin() override;

    SignalingPlugin(const SignalingPlugin&) = delete;
    SignalingPlugin& operator=(const SignalingPlugin&) = delete;

    /** 注册控制指令处理（需在 start 前调用）；返回 true 表示已处理。 */
    void set_control_handler(ControlHandler handler) { control_handler_ = std::move(handler); }

    /** TURN 临时凭证回调（云端 turn.credentials 下发后调用，用于刷新引擎 ICE 配置）。 */
    using TurnCredentialsHandler = std::function<void(const std::string& user,
                                                      const std::string& pass)>;
    void set_turn_credentials_handler(TurnCredentialsHandler handler)
    {
        turn_handler_ = std::move(handler);
    }

    bool start(const ipc_mini::core::ProtocolContext& context) override;
    void stop() override;

private:
    void on_detection(const ipc_mini::media::DetectionResult& result);
    std::string build_detect_json(const ipc_mini::media::DetectionResult& r) const;

    static int cb_push_start(void* user, const char* stream, const char* whip_url,
                             const char* token, int ai_detect);
    static int cb_push_stop(void* user, const char* stream, const char* reason);
    static int cb_control(void* user, const char* ref, const char* channel,
                          const char* payload_json);
    static void cb_ai_subscribe(void* user, const char* stream, int enabled);
    static void cb_turn_credentials(void* user, const char* username, const char* password,
                                    const char* realm, int ttl);
    static void cb_connected(void* user, const char* session_id, int heartbeat_sec);
    static void cb_disconnected(void* user, int code, const char* reason);
    static void cb_p2p_request(void* user, const char* stream, const char* peer);
    static void cb_p2p_answer(void* user, const char* stream, const char* peer, const char* sdp);
    static void cb_p2p_candidate(void* user, const char* stream, const char* peer,
                                 const char* candidate);
    static void cb_p2p_stop(void* user, const char* stream, const char* peer);

    ipc_mini::config::SignalingConfig config_;
    std::shared_ptr<zsmart::transport::IMediaPushBridge> bridge_;
    ControlHandler control_handler_;
    TurnCredentialsHandler turn_handler_;

    zsig_client* client_{nullptr};
    ipc_mini::core::ProtocolContext context_{};
    /* 最近一次 TURN 临时凭证的接收时间；p2p.request 时若临近过期会主动刷新。 */
    bool has_turn_creds_{false};
    std::chrono::steady_clock::time_point turn_creds_at_{};
    uint64_t detect_sub_{0};
    std::atomic<bool> running_{false};
    std::atomic<int> ai_subscribed_{0};
};

} // namespace zsmart::signaling
