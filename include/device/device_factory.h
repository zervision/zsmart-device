#pragma once

#include "config/runtime_config.h"
#include "core/device_pipeline.h"

#include <memory>
#include <string>

namespace ipc_mini::device {

/**
 * 创建设备管线时的环境信息（与具体平台无关）。
 * 适配器需要的厂商私有资产（IQ 参数目录等）由适配器自己按 config_dir 解析，
 * 不进入通用配置。
 */
struct DevicePipelineOptions {
    int channel_id{0};
    /** 配置文件目录（如 /mnt/nfs/zsd/etc）：适配器据此找 etc/iq/<sensor>/ 等私有资产。 */
    std::string config_dir;
    /** 安装根目录（如 /opt/zsmart）：适配器据此找 assets/ 等。 */
    std::string install_root;
};

/**
 * 设备管线工厂：应用层只依赖本函数，不 include 任何具体 SoC 适配器头文件。
 * 驱动选择由构建期决定（当前只编译了 Hi3516CV610 适配器）；
 * 接入多平台后可按 config 的 device.driver 字段或能力表分发。
 * 未知驱动返回 nullptr。
 */
std::unique_ptr<core::IDevicePipeline> create_device_pipeline(
    const config::RuntimeConfig& config,
    const DevicePipelineOptions& options);

} // namespace ipc_mini::device
