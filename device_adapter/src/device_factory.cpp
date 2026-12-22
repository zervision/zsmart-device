/**
 * @file device_factory.cpp
 * @brief 设备管线工厂实现：把通用配置 / 环境信息翻译成具体 SoC 适配器的选项。
 *
 * 这是应用层与厂商适配器之间唯一的装配点——main.cpp 不再 include
 * hisilicon_pipeline.h。接新平台时在此增加一个分支（或按 device.driver
 * 查表），适配器内部细节留在各自目录。
 */
#include "device/device_factory.h"

#include "hisilicon_pipeline.h"

#include <sys/stat.h>

namespace ipc_mini::device {
namespace {

bool path_is_dir(const std::string& path)
{
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool path_is_file(const std::string& path)
{
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

std::unique_ptr<core::IDevicePipeline> create_hisilicon_pipeline(
    const config::RuntimeConfig& config, const DevicePipelineOptions& options)
{
    auto opt = device_adapter::hisilicon_options_from_runtime_config(config);
    opt.channel_id = options.channel_id;

    /* 字体：安装根 fonts/DejaVuSans.ttf，缺失时用适配器默认 */
    const std::string font_path = options.install_root + "/fonts/DejaVuSans.ttf";
    if (path_is_file(font_path)) {
        opt.font_path = font_path;
    }

    /* IQ 参数：厂商私有资产 etc/iq/<sensor_name>/，缺失时回退 ISP 默认参数 */
    const std::string iq_dir = options.config_dir + "/iq/" + opt.sensor_name;
    if (path_is_dir(iq_dir)) {
        opt.iq_dir = iq_dir;
    }
    return std::make_unique<device_adapter::HisiliconPipeline>(std::move(opt));
}

} // namespace

std::unique_ptr<core::IDevicePipeline> create_device_pipeline(
    const config::RuntimeConfig& config, const DevicePipelineOptions& options)
{
    return create_hisilicon_pipeline(config, options);
}

} // namespace ipc_mini::device
