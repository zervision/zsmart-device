#pragma once

#include "config/runtime_config.h"
#include "device/capabilities.h"
#include "device/device_control.h"
#include "device/telemetry.h"
#include "media/detection_source.h"
#include "media/media_source.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ipc_mini::core {

/**
 * 运行时热应用配置的结果（点分键路径，如 "streams.main.encoder.bitrate_kbps"）。
 *   applied     —— 在线生效（不断流）
 *   restarted   —— 进程内重启编码管线/通道后生效（短暂断流，进程不退出）
 *   need_restart —— 必须重启进程才能生效（本次未应用，保持旧值）
 */
struct DeviceApplyResult {
    bool ok{true};
    std::string error;
    std::vector<std::string> applied;
    std::vector<std::string> restarted;
    std::vector<std::string> need_restart;
};

/**
 * Device / capture boundary (DIP).
 * Application depends on this abstraction; HiSilicon lives behind it.
 */
class IDevicePipeline {
public:
    virtual ~IDevicePipeline() = default;

    /**
     * 能力声明：核心据此做配置校验与能力查询。
     * 默认返回通用保守能力（适配器没声明时保持旧行为）。
     */
    virtual device::DeviceCapabilities capabilities() const
    {
        return device::generic_capabilities();
    }

    /**
     * 运行期遥测：曝光/增益/QP/每帧字节/帧率。默认返回空（零值）。
     * 只读快照，允许从任意线程低频调用（不要放进帧回调高频路径）。
     */
    virtual device::DeviceMetrics metrics() const
    {
        return device::DeviceMetrics{};
    }

    virtual bool start(const std::shared_ptr<media::MediaSource>& source) = 0;
    virtual void stop() = 0;
    virtual bool request_keyframe(int channel_id, int stream_id) = 0;
    virtual bool set_stream_active(int channel_id, int stream_id,
                                   bool active) = 0;
    /** Play raw G711U/µ-law payload on the local speaker (optional). */
    virtual bool play_g711u(const uint8_t* /*data*/, size_t /*len*/)
    {
        return false;
    }
    virtual void set_detection_source(
        std::shared_ptr<media::DetectionSource> /*source*/)
    {
    }
    /* ── 设备命令通道（ONVIF SetVideoEncoderConfiguration / Snapshot 等） ── */

    /**
     * 读取编码参数（stream_id: 0=main 1=sub）。成功返回 0。
     * 默认不支持（-1），协议模块会退回用码流轨道参数。
     */
    virtual int get_encoder_params(int /*channel_id*/, int /*stream_id*/,
                                   device::EncoderParams* /*out*/) const
    {
        return -1;
    }

    /**
     * 在线修改编码参数：fps/bitrate 应即时生效；分辨率/编码族变更若需
     * 重建通道返回 -2（需重启），其他失败返回 -1 并在 error 写原因。
     */
    virtual int set_encoder_params(int /*channel_id*/, int /*stream_id*/,
                                   const device::EncoderParams& /*update*/,
                                   std::string* /*error*/)
    {
        return -2;
    }

    /**
     * 动态码率提示（弱网自适应闭环）：在线把指定码流的编码码率调到
     * bitrate_kbps（保持当前 fps），并刷新内部有效参数；成功返回 true。
     * 默认不支持。可在引擎回调线程调用，实现方需自行串行化。
     */
    virtual bool set_stream_bitrate(int /*channel_id*/, int /*stream_id*/,
                                    int /*bitrate_kbps*/)
    {
        return false;
    }

    /** 抓拍一帧 JPEG 到内存（实现可缓存编码通道）。默认不支持。 */
    virtual bool snapshot_jpeg(int /*channel_id*/, int /*stream_id*/,
                               std::vector<uint8_t>* /*out*/)
    {
        return false;
    }

    /**
     * 热应用新配置：按字段分类为在线生效 / 进程内重启 / 需重启进程。
     * 默认实现不支持热应用，全部记为 need_restart。
     */
    virtual DeviceApplyResult apply_config(
        const config::RuntimeConfig& /*config*/)
    {
        DeviceApplyResult result;
        result.need_restart.push_back("config");
        return result;
    }
};

} // namespace ipc_mini::core
