#include "event/record_event_plugin.h"

#include <zms/core/record_event.h>

#include <zn/util/log.h>

#include <algorithm>
#include <cstdio>
#include <vector>

namespace zsmart::event {
namespace {

constexpr auto kEmitMinInterval = std::chrono::milliseconds(500);
/* 单帧最多上报的目标框数（按置信度取前 N）：目标框 JSON 上限 1280 字节（存储侧），
 * 16 个框约 1KB，留足余量；SVP 一帧最多可出 64 个框，超出部分丢弃低分框。 */
constexpr std::size_t kMaxBoxes = 16;

int64_t wall_utc_ms()
{
    return static_cast<int64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
}

} // namespace

RecordEventPlugin::~RecordEventPlugin()
{
    stop();
}

bool RecordEventPlugin::start(const ipc_mini::core::ProtocolContext& context)
{
    if (!context.detection_source) {
        zn_warn("[record-event] no detection source in context; events disabled");
        return true;
    }
    detection_source_ = context.detection_source;
    detection_sub_ = context.detection_source->subscribe(
        [this](const ipc_mini::media::DetectionResult& result) {
            on_detection(result);
        });
    return true;
}

void RecordEventPlugin::stop()
{
    if (detection_source_ && detection_sub_ != 0) {
        detection_source_->unsubscribe(detection_sub_);
    }
    detection_sub_ = 0;
    detection_source_.reset();
    on_.store(false);
}

void RecordEventPlugin::set_recording(bool on, const std::string& channel)
{
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!channel.empty()) {
            channel_ = channel;
        }
        on_.store(on);
    }
    zn_info("[record-event] recording=%d channel=%s", on ? 1 : 0,
            channel.empty() ? "-" : channel.c_str());
}

void RecordEventPlugin::on_detection(const ipc_mini::media::DetectionResult& result)
{
    if (!on_.load() || result.boxes.empty()) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (last_emit_.time_since_epoch().count() != 0 &&
        now - last_emit_ < kEmitMinInterval) {
        return;
    }
    last_emit_ = now;

    std::string channel;
    {
        std::lock_guard<std::mutex> lock(mu_);
        channel = channel_;
    }

    /* 目标框 JSON 与云端 ai.detect 的 objs 同构：[{"cls","s","x","y","bw","bh"}]，
     * 坐标为归一化 [0,1]，客户端画框与实时叠加共用同一套解析。 */
    std::vector<std::size_t> order(result.boxes.size());
    for (std::size_t i = 0; i < order.size(); ++i) {
        order[i] = i;
    }
    if (order.size() > kMaxBoxes) {
        std::partial_sort(order.begin(), order.begin() + kMaxBoxes, order.end(),
                          [&result](std::size_t a, std::size_t b) {
                              return result.boxes[a].score > result.boxes[b].score;
                          });
        order.resize(kMaxBoxes);
    }
    std::string boxes;
    boxes.reserve(64 + order.size() * 72);
    boxes.push_back('[');
    float best = 0.f;
    for (std::size_t i = 0; i < order.size(); ++i) {
        const auto& b = result.boxes[order[i]];
        char one[128];
        std::snprintf(one, sizeof(one),
                      "%s{\"cls\":%d,\"s\":%.3f,\"x\":%.4f,\"y\":%.4f,\"bw\":%.4f,\"bh\":%.4f}",
                      i ? "," : "", b.class_id, b.score, b.x, b.y, b.w, b.h);
        boxes += one;
        if (b.score > best) {
            best = b.score;
        }
    }
    boxes.push_back(']');

    const uint64_t utc_ms =
        result.pts_ms > 0 ? static_cast<uint64_t>(result.pts_ms)
                          : static_cast<uint64_t>(wall_utc_ms());
    if (zms_record_event_add(channel.c_str(), utc_ms, static_cast<double>(best),
                             boxes.c_str()) != 0) {
        zn_debug("[record-event] dropped (storage disabled or invalid) channel=%s",
                 channel.c_str());
    }
}

} // namespace zsmart::event
