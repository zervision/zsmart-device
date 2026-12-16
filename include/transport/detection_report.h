#pragma once

#include "core/protocol_plugin.h"
#include "transport/udp_sender.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

namespace zsmart::transport {

/**
 * DetectionReportPlugin —— 把 YOLO 检测框（bbox）上报给 zmedia-fusion，
 * 替代原 KVS 的 DataChannel 坐标通道（避免视频流二次编码）。
 *
 * 上报协议：UDP，每帧一条 JSON（换行分隔），例如：
 *   {"stream":"main","pts_ms":123,"w":1280,"h":720,
 *    "boxes":[{"cls":0,"score":0.91,"x":0.1,"y":0.2,"w":0.3,"h":0.4}]}
 * zmedia-fusion 侧收下后 relay 给浏览器（WS 或 WHEP DataChannel）。
 *
 * port==0 时只打日志（P0 校验模式）。
 */
class DetectionReportPlugin final : public ipc_mini::core::IProtocolPlugin {
public:
    DetectionReportPlugin(std::string host, int port, std::string stream,
                          int throttle_ms = 200);
    ~DetectionReportPlugin() override;

    bool start(const ipc_mini::core::ProtocolContext& context) override;
    void stop() override;

private:
    void on_detection(const ipc_mini::media::DetectionResult& result);
    std::string build_json(const ipc_mini::media::DetectionResult& r) const;

    std::string host_;
    int port_;
    std::string stream_;
    int throttle_ms_;

    ipc_mini::core::ProtocolContext context_{};
    uint64_t subscription_{0};
    std::atomic<bool> running_{false};
    std::atomic<uint64_t> reports_{0};
    std::atomic<int64_t> last_send_ms_{0};
    std::mutex mutex_;
    UdpSender udp_;
};

} // namespace zsmart::transport
