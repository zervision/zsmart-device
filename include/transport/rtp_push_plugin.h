#pragma once

#include "core/protocol_plugin.h"
#include "transport/ps_muxer.h"
#include "transport/rtp_packetizer.h"
#include "transport/udp_sender.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

namespace zsmart::transport {

/**
 * 推流目标：zmedia-fusion 的 RTP-PS 收流端（方案 B）。
 * host/port 指向 zmedia-fusion 上 openRtpServer 打开的端口。
 */
struct PushTarget {
    std::string host{"127.0.0.1"};
    int port{0};
    std::string app{"live"};
    std::string stream{"main"};
    int stream_id{0};   /* 本端推哪一路：0=main 1=sub */
    uint32_t ssrc{0x5A4D0001u};
    /* 检测坐标上报端点（zmedia-fusion relay 收端；0=只打日志） */
    std::string detect_host{"127.0.0.1"};
    int detect_port{0};
};

/**
 * RtpPushPlugin —— 替代原 WebRtcPlugin(KVS) 的传输插件。
 *
 * 编码帧 → PS 封装 → RTP 分包 → UDP 推到 zmedia-fusion。
 * 设备端因此不再需要 usrsctp / libsrtp / mbedtls / KVS。
 * port==0 时只做帧统计（P0 校验模式）。
 */
class RtpPushPlugin final : public ipc_mini::core::IProtocolPlugin {
public:
    explicit RtpPushPlugin(PushTarget target);
    ~RtpPushPlugin() override;

    bool start(const ipc_mini::core::ProtocolContext& context) override;
    void stop() override;
    bool stop_after_device() const override { return false; }

    /**
     * 按需模式：start() 只保存上下文不推流；由 set_active(true/false)
     * 控制订阅与 UDP 发送（供信令插件按 viewer 需求启停）。
     */
    void set_demand_mode(bool on) { demand_mode_ = on; }
    bool set_active(bool on);
    bool is_active() const noexcept { return active_.load(); }

private:
    void on_video(const std::shared_ptr<const ipc_mini::media::MediaFrame>& frame);
    void on_audio(const std::shared_ptr<const ipc_mini::media::MediaFrame>& frame);

    PushTarget target_;
    ipc_mini::core::ProtocolContext context_{};
    uint64_t video_sub_{0};
    uint64_t audio_sub_{0};
    std::atomic<bool> running_{false};
    std::atomic<bool> active_{false};
    bool demand_mode_{false};

    std::mutex mutex_;
    PsMuxer ps_;
    RtpPacketizer rtp_;
    UdpSender udp_;

    std::atomic<uint64_t> video_frames_{0};
    std::atomic<uint64_t> audio_frames_{0};
    std::atomic<uint64_t> video_keyframes_{0};
    std::atomic<uint64_t> video_bytes_{0};
};

} // namespace zsmart::transport
