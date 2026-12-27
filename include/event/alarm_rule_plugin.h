#pragma once

#include "core/protocol_plugin.h"
#include "event/rules.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace zsmart::event {

/**
 * AlarmRulePlugin —— 区域入侵规则引擎。
 *
 * 订阅 DetectionSource 的 bbox，做轻量 IoU 跟踪给目标分配 track_id 并维护轨迹，
 * 再按配置的多边形（Intrusion）/ 线段（LineCross）规则判定并产生 AlarmEvent。
 * 输出：当前打日志 + 计数（后续可接录像 / 上报 zmedia-fusion）。
 */
class AlarmRulePlugin final : public ipc_mini::core::IProtocolPlugin {
public:
    AlarmRulePlugin(std::vector<Rule> rules, std::string stream,
                    int track_timeout_ms = 2000);
    ~AlarmRulePlugin() override;

    bool start(const ipc_mini::core::ProtocolContext& context) override;
    void stop() override;
    /** 热更新规则（清空跟踪状态，后续检测按新规则判定）。 */
    void update_rules(std::vector<Rule> rules);
    /** 报警回调（联动执行者，如声音报警）；在检测线程里同步调用，须轻量。 */
    using AlarmCallback = std::function<void(const Rule&)>;
    void set_alarm_callback(AlarmCallback cb);

private:
    struct Track {
        uint64_t id{0};
        Box box;
        Point prev_center;
        bool has_prev{false};
        int class_id{0};
        int64_t last_seen{0};
        std::vector<int64_t> dwell_start;
        std::vector<int64_t> last_fire;
    };

    void on_detection(const ipc_mini::media::DetectionResult& result);
    void eval_rules(Track& t, const Point& prev, const Point& cur, int64_t now,
                    int class_id, bool allow_cross);
    void fire(const Rule& rule, const Track& t, int64_t now);
    void prune(int64_t now);

    std::vector<Rule> rules_;
    std::string stream_;
    int track_timeout_ms_;
    AlarmCallback alarm_cb_;

    ipc_mini::core::ProtocolContext context_{};
    uint64_t subscription_{0};
    std::atomic<bool> running_{false};
    std::atomic<uint64_t> alarms_{0};

    std::mutex mutex_;
    std::unordered_map<uint64_t, Track> tracks_;
    uint64_t next_track_id_{1};
};

} // namespace zsmart::event
