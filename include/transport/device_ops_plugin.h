#pragma once

#include "core/protocol_plugin.h"

#include <zms/core/device_ops.h>

#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>

namespace zsmart::transport {

/**
 * 设备命令/事件通道插件：把设备管线能力挂到 zms 设备通道上。
 *
 *   - 命令回调（zms_device_ops_register）：改编码参数、读编码参数、抓拍 JPEG；
 *   - 事件（zms_device_event_publish）：订阅设备检测结果，映射成
 *     human / vehicle / motion 事件发布，供 ONVIF PullPoint / GB28181 Alarm 消费。
 *
 * 只在进程内嵌 zms 引擎时有效（zms 符号来自 libzms.so）。
 */
class DeviceOpsPlugin final : public ipc_mini::core::IProtocolPlugin {
public:
    DeviceOpsPlugin() = default;
    ~DeviceOpsPlugin() override;

    bool start(const ipc_mini::core::ProtocolContext& context) override;
    void stop() override;

private:
    static int cb_set_video_encoder(void* user, const char* stream,
                                    const zms_device_encoder_param* p);
    static int cb_get_video_encoder(void* user, const char* stream,
                                    zms_device_encoder_param* out);
    static int cb_snapshot(void* user, const char* stream, uint8_t** buf, size_t* len);
    static int cb_reboot(void* user);
    static int cb_ptz(void* user, const char* stream, int pan, int tilt, int zoom);
    static int cb_audio_out(void* user, const char* stream, const char* codec,
                            const uint8_t* data, size_t len);

    void on_detection(const ipc_mini::media::DetectionResult& result);

    ipc_mini::core::IDevicePipeline* device_{nullptr};
    std::shared_ptr<ipc_mini::media::DetectionSource> detection_source_;
    uint64_t detection_sub_{0};
    std::mutex mutex_;
    std::chrono::steady_clock::time_point last_pub_{};
    int last_state_{-1};
    int last_type_{0};
    bool registered_{false};
};

} // namespace zsmart::transport
