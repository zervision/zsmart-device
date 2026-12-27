#include "event/alarm_rule_plugin.h"

#include "media/detection.h"

#include <zn/util/log.h>

#include <algorithm>
#include <chrono>

namespace zsmart::event {
namespace {

int64_t now_ms()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch())
        .count();
}

const char* rule_type_name(RuleType t)
{
    return t == RuleType::Intrusion ? "intrusion" : "line_cross";
}

bool class_allowed(const Rule& r, int class_id)
{
    if (r.classes.empty()) {
        return true;
    }
    return std::find(r.classes.begin(), r.classes.end(), class_id) !=
           r.classes.end();
}

} // namespace

AlarmRulePlugin::AlarmRulePlugin(std::vector<Rule> rules, std::string stream,
                                 int track_timeout_ms)
    : rules_(std::move(rules)), stream_(std::move(stream)),
      track_timeout_ms_(track_timeout_ms)
{
}

AlarmRulePlugin::~AlarmRulePlugin()
{
    stop();
}

bool AlarmRulePlugin::start(const ipc_mini::core::ProtocolContext& context)
{
    if (running_.load()) {
        return true;
    }
    if (!context.detection_source) {
        zn_error("[alarm] no detection_source");
        return false;
    }
    context_ = context;
    zn_info("[alarm] start: stream=%s rules=%zu", stream_.c_str(), rules_.size());
    for (const auto& r : rules_) {
        zn_info("[alarm]   rule '%s' type=%s dwell=%dms dir=%d classes=%zu",
                r.name.c_str(), rule_type_name(r.type), r.min_dwell_ms,
                r.direction, r.classes.size());
    }

    subscription_ = context_.detection_source->subscribe(
        [this](const ipc_mini::media::DetectionResult& result) {
            on_detection(result);
        });
    running_.store(true);
    return true;
}

void AlarmRulePlugin::update_rules(std::vector<Rule> rules)
{
    std::lock_guard<std::mutex> lock(mutex_);
    rules_ = std::move(rules);
    tracks_.clear();
    zn_info("[alarm] rules updated: %zu", rules_.size());
    for (const auto& r : rules_) {
        zn_info("[alarm]   rule '%s' type=%s dwell=%dms dir=%d classes=%zu",
                r.name.c_str(), rule_type_name(r.type), r.min_dwell_ms,
                r.direction, r.classes.size());
    }
}

void AlarmRulePlugin::set_alarm_callback(AlarmCallback cb)
{
    std::lock_guard<std::mutex> lock(mutex_);
    alarm_cb_ = std::move(cb);
}

void AlarmRulePlugin::on_detection(
    const ipc_mini::media::DetectionResult& result)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (rules_.empty()) {
        return;
    }
    const int64_t now = now_ms();
    prune(now);

    std::unordered_map<uint64_t, bool> used;
    for (const auto& d : result.boxes) {
        Box db{d.x, d.y, d.w, d.h};
        const Point cur{db.cx(), db.cy()};

        uint64_t best = 0;
        float best_iou = 0.25f;
        for (const auto& kv : tracks_) {
            if (used[kv.first]) {
                continue;
            }
            const float i = box_iou(kv.second.box, db);
            if (i > best_iou) {
                best_iou = i;
                best = kv.first;
            }
        }

        if (best != 0) {
            Track& t = tracks_[best];
            const Point prev = t.has_prev ? t.prev_center : cur;
            const bool allow_cross = t.has_prev;
            t.box = db;
            t.class_id = d.class_id;
            t.last_seen = now;
            eval_rules(t, prev, cur, now, d.class_id, allow_cross);
            t.prev_center = cur;
            t.has_prev = true;
            used[best] = true;
        } else {
            Track t;
            t.id = next_track_id_++;
            t.box = db;
            t.prev_center = cur;
            t.has_prev = true;
            t.class_id = d.class_id;
            t.last_seen = now;
            t.dwell_start.assign(rules_.size(), 0);
            t.last_fire.assign(rules_.size(), 0);
            eval_rules(t, cur, cur, now, d.class_id, false);
            tracks_.emplace(t.id, std::move(t));
        }
    }
}

void AlarmRulePlugin::eval_rules(Track& t, const Point& prev, const Point& cur,
                                 int64_t now, int class_id, bool allow_cross)
{
    for (size_t i = 0; i < rules_.size(); ++i) {
        const Rule& rule = rules_[i];
        if (!class_allowed(rule, class_id)) {
            continue;
        }
        if (rule.type == RuleType::Intrusion) {
            const bool in_zone = point_in_polygon(rule.polygon, cur);
            if (in_zone) {
                if (t.dwell_start[i] == 0) {
                    t.dwell_start[i] = now;
                } else if (now - t.dwell_start[i] >= rule.min_dwell_ms) {
                    if (t.last_fire[i] == 0 ||
                        now - t.last_fire[i] > rule.min_dwell_ms) {
                        fire(rule, t, now);
                        t.last_fire[i] = now;
                    }
                }
            } else {
                t.dwell_start[i] = 0;
            }
        } else if (rule.type == RuleType::LineCross) {
            if (allow_cross && line_cross_matches(rule, prev, cur)) {
                if (t.last_fire[i] == 0 || now - t.last_fire[i] > 1000) {
                    fire(rule, t, now);
                    t.last_fire[i] = now;
                }
            }
        }
    }
}

void AlarmRulePlugin::fire(const Rule& rule, const Track& t, int64_t now)
{
    alarms_.fetch_add(1);
    zn_warn("[alarm] stream=%s rule='%s' type=%s track=%llu ts=%lld",
            stream_.c_str(), rule.name.c_str(), rule_type_name(rule.type),
            (unsigned long long)t.id, (long long)now);
    /* 联动（如声音报警）：回调由应用层注入，保持本模块与设备无关。 */
    if (alarm_cb_) {
        alarm_cb_(rule);
    }
}

void AlarmRulePlugin::prune(int64_t now)
{
    for (auto it = tracks_.begin(); it != tracks_.end();) {
        if (now - it->second.last_seen > track_timeout_ms_) {
            it = tracks_.erase(it);
        } else {
            ++it;
        }
    }
}

void AlarmRulePlugin::stop()
{
    if (!running_.exchange(false)) {
        return;
    }
    if (context_.detection_source && subscription_) {
        context_.detection_source->unsubscribe(subscription_);
    }
    subscription_ = 0;
    std::lock_guard<std::mutex> lock(mutex_);
    tracks_.clear();
    zn_info("[alarm] stop: alarms=%llu",
            (unsigned long long)alarms_.load());
}

} // namespace zsmart::event
