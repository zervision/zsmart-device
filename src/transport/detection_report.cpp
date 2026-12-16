#include "transport/detection_report.h"

#include "media/detection.h"

#include <zn/util/log.h>

#include <chrono>
#include <cstdio>
#include <cstring>

namespace zsmart::transport {
namespace {

int64_t now_ms()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch())
        .count();
}

} // namespace

DetectionReportPlugin::DetectionReportPlugin(std::string host, int port,
                                             std::string stream,
                                             int throttle_ms)
    : host_(std::move(host)), port_(port), stream_(std::move(stream)),
      throttle_ms_(throttle_ms)
{
}

DetectionReportPlugin::~DetectionReportPlugin()
{
    stop();
}

bool DetectionReportPlugin::start(const ipc_mini::core::ProtocolContext& context)
{
    if (running_.load()) {
        return true;
    }
    if (!context.detection_source) {
        zn_error("[detect-report] no detection_source");
        return false;
    }
    context_ = context;

    const bool sending = (port_ > 0);
    if (sending && !udp_.open(host_, port_)) {
        zn_error("[detect-report] udp open failed %s:%d", host_.c_str(), port_);
        return false;
    }
    zn_info("[detect-report] start: %s:%d stream=%s mode=%s", host_.c_str(),
            port_, stream_.c_str(), sending ? "UDP json" : "log-only(P0)");

    subscription_ = context_.detection_source->subscribe(
        [this](const ipc_mini::media::DetectionResult& result) {
            on_detection(result);
        });

    running_.store(true);
    return true;
}

std::string DetectionReportPlugin::build_json(
    const ipc_mini::media::DetectionResult& r) const
{
    std::string s;
    s.reserve(128 + r.boxes.size() * 96);
    char head[160];
    std::snprintf(head, sizeof(head),
                  "{\"stream\":\"%s\",\"pts_ms\":%lld,\"w\":%d,\"h\":%d,\"boxes\":[",
                  stream_.c_str(), (long long)r.pts_ms, r.frame_width,
                  r.frame_height);
    s += head;
    for (size_t i = 0; i < r.boxes.size(); ++i) {
        const auto& b = r.boxes[i];
        char one[160];
        std::snprintf(one, sizeof(one),
                      "%s{\"cls\":%d,\"score\":%.3f,\"x\":%.4f,\"y\":%.4f,"
                      "\"w\":%.4f,\"h\":%.4f}",
                      i ? "," : "", b.class_id, b.score, b.x, b.y, b.w, b.h);
        s += one;
    }
    s += "]}";
    return s;
}

void DetectionReportPlugin::on_detection(
    const ipc_mini::media::DetectionResult& result)
{
    reports_.fetch_add(1);
    const int64_t t = now_ms();
    if (t - last_send_ms_.load() < throttle_ms_) {
        return;
    }
    last_send_ms_.store(t);

    if (udp_.is_open()) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string json = build_json(result);
        udp_.send(reinterpret_cast<const uint8_t*>(json.data()), json.size());
        return;
    }
    /* log-only 模式 */
    zn_info("[detect-report] pts=%lld frame=%dx%d boxes=%zu", (long long)result.pts_ms,
            result.frame_width, result.frame_height, result.boxes.size());
    for (const auto& b : result.boxes) {
        zn_debug("[detect-report]   cls=%d score=%.2f box=[%.3f,%.3f %.3fx%.3f]",
                 b.class_id, b.score, b.x, b.y, b.w, b.h);
    }
}

void DetectionReportPlugin::stop()
{
    if (!running_.exchange(false)) {
        return;
    }
    if (context_.detection_source && subscription_) {
        context_.detection_source->unsubscribe(subscription_);
    }
    subscription_ = 0;
    udp_.close();
    zn_info("[detect-report] stop: reports=%llu",
            (unsigned long long)reports_.load());
}

} // namespace zsmart::transport
