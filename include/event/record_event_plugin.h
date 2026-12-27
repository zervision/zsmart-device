#pragma once

#include "core/protocol_plugin.h"
#include "media/detection.h"
#include "media/detection_source.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

namespace zsmart::event {

/**
 * RecordEventPlugin —— 本地录像的事件落盘（AI 检测结果 → zms 录像事件库）。
 *
 * 录制开启时（record.enable）订阅检测结果，按 500ms 节流（只发有目标的帧）把
 * 目标框 JSON 经 zms_record_event_add() 交给存储模块，和本地录像槽位按
 * channel + 时间关联。桌面客户端回放时可据此叠加目标框、标记有事件的时段。
 *
 * 只订阅上报：检测流的启停由 main 侧 set_ai_keep_active() 负责（录像开启时
 * 检测常驻，不依赖云端 ai.subscribe）。
 */
class RecordEventPlugin final : public ipc_mini::core::IProtocolPlugin {
public:
    RecordEventPlugin() = default;
    ~RecordEventPlugin() override;

    bool start(const ipc_mini::core::ProtocolContext& context) override;
    void stop() override;

    /** 本地录像开关/通道对齐（启动与配置热生效后调用）。 */
    void set_recording(bool on, const std::string& channel);

private:
    void on_detection(const ipc_mini::media::DetectionResult& result);

    std::shared_ptr<ipc_mini::media::DetectionSource> detection_source_;
    uint64_t detection_sub_{0};
    std::atomic<bool> on_{false};
    std::mutex mu_;
    std::string channel_{"main"};
    std::chrono::steady_clock::time_point last_emit_{};
};

} // namespace zsmart::event
