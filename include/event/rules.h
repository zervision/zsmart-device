#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace zsmart::event {

/** 归一化坐标 [0,1]。 */
struct Point {
    float x{0.f};
    float y{0.f};
};

/** 归一化检测框。 */
struct Box {
    float x{0.f};
    float y{0.f};
    float w{0.f};
    float h{0.f};
    float cx() const { return x + w * 0.5f; }
    float cy() const { return y + h * 0.5f; }
};

enum class RuleType {
    Intrusion,   /* 区域内驻留 >= min_dwell_ms */
    LineCross,   /* 轨迹穿越线段 */
};

struct Rule {
    std::string name;
    RuleType type{RuleType::Intrusion};
    /* Intrusion */
    std::vector<Point> polygon;
    int min_dwell_ms{2000};
    /* LineCross */
    Point line_a;
    Point line_b;
    int direction{0};   /* 0=双向 1=a->b 2=b->a */
    /* 通用：类别过滤（空=全部），如 {0}=person */
    std::vector<int> classes;
};

struct AlarmEvent {
    std::string rule;
    uint64_t track_id{0};
    int64_t ts_ms{0};
    RuleType type{RuleType::Intrusion};
};

/* 几何工具 */
float box_iou(const Box& a, const Box& b);
bool point_in_polygon(const std::vector<Point>& poly, const Point& p);
/* 返回是否相交；若相交，通过 out_a_to_b 返回穿越方向是否 a->b 侧到 b 侧。 */
bool segments_intersect(const Point& p1, const Point& p2, const Point& p3,
                        const Point& p4, bool* out_side_positive);

/* 判断一条轨迹边 (prev->cur) 是否按规则方向穿越线段 line_a-line_b。 */
bool line_cross_matches(const Rule& rule, const Point& prev, const Point& cur);

} // namespace zsmart::event
