#pragma once

#include <string>
#include <vector>

namespace ipc_mini::device {

/**
 * 设备管线能力声明（厂商无关契约）。
 *
 * core 只通过 IDevicePipeline::capabilities() 询问"这台设备能做到什么"，
 * 不关心底下是哪家 SDK。配置校验、Web 管理台展示、跨机型对比都以它为准。
 * 适配器按实际 SoC/sensor 填真实值；字段默认值刻意保守。
 */
struct DeviceCapabilities {
    /** 适配器标识（如 "hisilicon" / "generic"），用于日志与诊断。 */
    std::string driver{"generic"};
    /** 支持的视频编码模式（当前配置词表：H264_CBR / H264_AVBR / H265_CBR / H265_AVBR）。 */
    std::vector<std::string> encoder_modes;
    /** 采集/编码分辨率上限（像素）。 */
    int max_width{0};
    int max_height{0};
    /** 采集/编码帧率上限。 */
    int max_fps{0};
    /** 可配置视频码流通道数（main + sub）。 */
    int max_encode_streams{0};
    /** 是否具备 NPU（YOLOv8 推理流可用）。 */
    bool has_npu{false};
    /** 是否支持 WDR 采集模式。 */
    bool has_wdr{false};
    /** 是否支持运行期下发 AE 快门上限（isp 曝光属性可写）。 */
    bool has_isp_ae_control{false};
    /** 支持的音频编码（G711U / G711A / AAC）。 */
    std::vector<std::string> audio_codecs;
};

/**
 * 通用/未知设备的保守能力：用于 host 单测与未完整声明能力的适配器，
 * 保证"不做设备校验也能跑"的旧行为不丢。
 */
inline DeviceCapabilities generic_capabilities()
{
    DeviceCapabilities caps;
    caps.driver = "generic";
    caps.encoder_modes = {"H264_CBR", "H264_AVBR", "H265_CBR", "H265_AVBR"};
    caps.max_width = 3840;
    caps.max_height = 2160;
    caps.max_fps = 60;
    caps.max_encode_streams = 2;
    caps.has_npu = true;
    caps.has_wdr = true;
    caps.has_isp_ae_control = true;
    caps.audio_codecs = {"G711U", "G711A", "AAC"};
    return caps;
}

} // namespace ipc_mini::device
