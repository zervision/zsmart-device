#pragma once

#include "core/protocol_plugin.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>

namespace zsmart::transport {

/**
 * MediaFusionFeederPlugin —— 把 MediaSource 的编码帧直接喂进进程内媒体引擎。
 *
 * 替代旧 RtpPushPlugin（PS 封装 → RTP 分包 → UDP 推到独立 zmedia-fusion 进程）。
 * 现在 media-fusion 以库形式同进程集成：SoC 流水线 → MediaSource → 本插件
 * → 引擎入站（zms_live_ingest_input_*）→ 引擎内部 WHIP 客户端推到云端。
 *
 * 按需模式：信令 stream.start/stop 经 MediaFusionBridge 调 set_active() 控制
 * 订阅与喂流。
 */
class MediaFusionFeederPlugin final : public ipc_mini::core::IProtocolPlugin {
public:
    struct Config {
        int stream_id{0};        // 本端喂哪一路：0=main 1=sub
        std::string app{"live"};
        std::string stream{"main"};
        std::string zms_config;  // zms config.ini 路径
        std::string module_dir;  // zms 模块目录
    };

    explicit MediaFusionFeederPlugin(Config cfg);
    ~MediaFusionFeederPlugin() override;

    bool start(const ipc_mini::core::ProtocolContext& context) override;
    void stop() override;

    void set_demand_mode(bool on) { demand_mode_ = on; }
    bool set_active(bool on);
    /** true：常驻喂流（本地录像需要 ingest 持续有帧），忽略信令发来的停流。 */
    void set_keep_active(bool on) { keep_active_.store(on); }
    bool keep_active() const noexcept { return keep_active_.load(); }
    bool is_active() const noexcept { return active_.load(); }
    /** 激活后是否已有编码帧（主/子码流按需启动时等首帧，避免 WHIP 早于源创建）。 */
    bool has_video_frames() const noexcept { return video_frames_.load() > 0; }
    /** 向编码器请求一个 IDR（WHIP 建立后/PLI 时用，保证首屏与丢包恢复）。 */
    bool request_keyframe();

private:
    void on_video(const std::shared_ptr<const ipc_mini::media::MediaFrame>& frame);
    void on_audio(const std::shared_ptr<const ipc_mini::media::MediaFrame>& frame);

    Config cfg_;
    ipc_mini::core::ProtocolContext context_{};
    uint64_t video_sub_{0};
    uint64_t audio_sub_{0};
    std::atomic<bool> running_{false};
    std::atomic<bool> active_{false};
    std::atomic<bool> keep_active_{false};
    bool demand_mode_{false};

    std::atomic<uint64_t> video_frames_{0};
    std::atomic<uint64_t> audio_frames_{0};
    std::atomic<uint64_t> video_keyframes_{0};
};

} // namespace zsmart::transport
