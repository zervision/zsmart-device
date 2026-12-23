#pragma once

#include "config/runtime_config.h"

#include <string>

namespace zsmart::record {

/**
 * RecordController —— 本地录像任务控制。
 *
 * 存储模块（zms_storage）是进程内引擎动态加载的模块（RTLD_LOCAL），设备
 * 进程不能直接链接它的符号；控制面统一走引擎自带的 HTTP 接口
 * （zms.ini [ports] http，默认 0.0.0.0:8080）：
 *   GET /index/api/storage/record/start?channel=<stream>&format=<1|2|3>
 *   GET /index/api/storage/record/stop?channel=<stream>
 * 按当前生效的 RecordConfig 幂等对齐录制任务（enable/stream/format）。
 */
class RecordController {
public:
    struct Result {
        bool ok{false};
        std::string msg;
    };

    /** 指定引擎配置 ini（解析 [ports] http）与直播 app 名（惯例 "live"）。 */
    void configure(const std::string& zms_ini_path, const std::string& app);

    /** 按配置对齐录制任务：enable → 确保目标流在录；否则停止。 */
    Result apply(const ipc_mini::config::RecordConfig& cfg);

    /** 停止当前录制任务（幂等）。 */
    void stop();

    bool active() const noexcept { return !active_channel_.empty(); }
    const std::string& active_channel() const noexcept { return active_channel_; }

private:
    bool request(const std::string& path, std::string& body) const;

    std::string app_{"live"};
    int port_{8080};
    std::string active_channel_;
    int active_format_{0};
};

/** 读取 zms ini 的 [ports] http 端口；未配置/解析失败返回 -1。 */
int zms_ini_http_port(const std::string& ini_path);

/**
 * 生成引擎实际使用的 zms 配置：复制 src_ini，并把 JSON 配置映射进若干段：
 *   [storage]（录像）、[onvif]、[gb28181]，写入 dst_ini。
 * 返回 dst_ini；任何失败返回空串（调用方回退 src_ini）。
 *
 * 录像项说明：segment_sec→slot_max_second；retain_sec 向上取整到天；
 * max_bytes_mb 向上取整到 GB，0 表示不限制。
 */
std::string write_effective_zms_ini(const std::string& src_ini,
                                    const std::string& dst_ini,
                                    const ipc_mini::config::RuntimeConfig& cfg);

} // namespace zsmart::record
