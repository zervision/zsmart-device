#pragma once

#include "config/stream_config.h"
#include "core/device_pipeline.h"
#include "media/detection_source.h"
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace hisilicon::dev {
class svp_detector;
class snap;
}

namespace ipc_mini::device_adapter {

class AiStreamPublisher;
class EncodedStreamChannel;

struct HisiliconPipelineOptions {
    int32_t sys_flag{0};
    int32_t lane_mode{0};
    int32_t sensor_width{2560};
    int32_t sensor_height{1440};
    int32_t sensor_fps{30};
    int32_t wdr_mode{0};
    std::string sensor_name{"SC4336P"};
    int32_t channel_id{0};
    config::StreamsConfig streams;
    bool audio_enabled{false};
    bool audio_microphone{false};
    std::string audio_codec{"G711U"};
    config::ImageConfig image;
    /** Empty → keep FontRenderer default (/opt/ipc_mini/fonts/...). */
    std::string font_path;
    /** IQ 参数目录（etc/iq/<sensor_name>）；空 → 用 ISP 默认参数。 */
    std::string iq_dir;
};

/** 把 RuntimeConfig 的设备相关字段映射到 HisiliconPipelineOptions。 */
HisiliconPipelineOptions hisilicon_options_from_runtime_config(
    const ipc_mini::config::RuntimeConfig& config);

/**
 * HiSilicon adapter implementing IDevicePipeline (DIP adapter).
 * Only place that may call chn / MPP APIs.
 */
class HisiliconPipeline final : public core::IDevicePipeline {
public:
    explicit HisiliconPipeline(HisiliconPipelineOptions options);
    ~HisiliconPipeline() override;

    device::DeviceCapabilities capabilities() const override;
    device::DeviceMetrics metrics() const override;
    bool start(const std::shared_ptr<media::MediaSource>& source) override;
    void stop() override;
    bool request_keyframe(int channel_id, int stream_id) override;
    bool set_stream_active(int channel_id, int stream_id,
                           bool active) override;
    bool set_ai_keep_active(bool active) override;
    bool play_g711u(const uint8_t* data, size_t len) override;
    void set_detection_source(
        std::shared_ptr<media::DetectionSource> source) override;
    core::DeviceApplyResult apply_config(
        const ipc_mini::config::RuntimeConfig& config) override;
    int get_encoder_params(int channel_id, int stream_id,
                           device::EncoderParams* out) const override;
    int set_encoder_params(int channel_id, int stream_id,
                           const device::EncoderParams& update,
                           std::string* error) override;
    bool snapshot_jpeg(int channel_id, int stream_id,
                       std::vector<uint8_t>* out) override;

private:
    void stream_lifecycle_worker();
    void ai_lifecycle_worker();
    bool start_yolov8_async(uint64_t generation);
    void stop_yolov8_locked();
    int ai_idle_stop_seconds() const;

    HisiliconPipelineOptions options_;
    std::shared_ptr<media::MediaSource> source_;
    std::mutex apply_mutex_;
    std::shared_ptr<EncodedStreamChannel> encoded_channel_;
    std::shared_ptr<AiStreamPublisher> ai_publisher_;
    std::shared_ptr<media::DetectionSource> detection_source_;
    std::shared_ptr<hisilicon::dev::svp_detector> yolov8_;
    std::mutex stream_mutex_;
    std::condition_variable stream_cv_;
    std::condition_variable ai_cv_;
    std::thread stream_worker_;
    std::thread ai_worker_;
    uint64_t stream_generation_{0};
    uint64_t ai_generation_{0};
    bool stream_worker_stop_{false};
    bool ai_worker_stop_{false};
    bool sub_stream_required_{false};
    bool ai_stream_required_{false}; /* 实际生效 = ai_subscribed_ || ai_keep_active_ */
    bool ai_subscribed_{false};      /* 观看端 ai.subscribe 订阅 */
    bool ai_keep_active_{false};     /* 本地录像事件常驻检测 */
    bool running_{false};
    bool sys_inited_{false};
    bool osd_inited_{false};
    bool svp_inited_{false};
    std::mutex snap_mutex_;
    std::shared_ptr<hisilicon::dev::snap> snap_;
};

} // namespace ipc_mini::device_adapter
