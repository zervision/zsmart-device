#pragma once

#include "media/detection_source.h"
#include "media/media_source.h"
#include <cstddef>
#include <memory>

namespace ipc_mini::core {

class IDevicePipeline;

/**
 * Shared runtime injected into every protocol plugin (DIP / LoD).
 * Plugins talk to MediaSource + DetectionSource only — never HiSilicon SDK.
 * Each plugin owns its own I/O poller and worker threads.
 */
struct ProtocolContext {
    std::shared_ptr<media::MediaSource> media_source;
    std::shared_ptr<media::DetectionSource> detection_source;
    std::size_t output_high_water_bytes{64 * 1024};
    std::size_t pending_frame_bytes_per_session{512 * 1024};
    /**
     * 设备管线（可选）：协议插件需要设备命令能力（抓拍/改编码参数）时使用；
     * 生命周期由 Application 持有，插件 stop 时仍有效。
     */
    IDevicePipeline* device{nullptr};
};

/**
 * Protocol plugin lifecycle contract.
 * OCP: add RTMP/GB28181/ONVIF by implementing this interface — no Application edit.
 */
class IProtocolPlugin {
public:
    virtual ~IProtocolPlugin() = default;

    virtual bool start(const ProtocolContext& context) = 0;
    virtual void stop() = 0;
    /** KVS / usrsctp teardown can block; run it after MPP release. */
    virtual bool stop_after_device() const { return false; }
};

} // namespace ipc_mini::core
