#include "event/rules.h"

#include <algorithm>

namespace zsmart::event {
namespace {

float side(const Point& a, const Point& b, const Point& p)
{
    return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
}

} // namespace

float box_iou(const Box& a, const Box& b)
{
    const float ax2 = a.x + a.w;
    const float ay2 = a.y + a.h;
    const float bx2 = b.x + b.w;
    const float by2 = b.y + b.h;
    const float ix1 = std::max(a.x, b.x);
    const float iy1 = std::max(a.y, b.y);
    const float ix2 = std::min(ax2, bx2);
    const float iy2 = std::min(ay2, by2);
    const float iw = ix2 - ix1;
    const float ih = iy2 - iy1;
    if (iw <= 0.f || ih <= 0.f) {
        return 0.f;
    }
    const float inter = iw * ih;
    const float uni = a.w * a.h + b.w * b.h - inter;
    return uni > 0.f ? inter / uni : 0.f;
}

bool point_in_polygon(const std::vector<Point>& poly, const Point& p)
{
    const int n = static_cast<int>(poly.size());
    if (n < 3) {
        return false;
    }
    bool inside = false;
    for (int i = 0, j = n - 1; i < n; j = i++) {
        const Point& a = poly[i];
        const Point& b = poly[j];
        const bool cond =
            ((a.y > p.y) != (b.y > p.y)) &&
            (p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y + 1e-12f) + a.x);
        if (cond) {
            inside = !inside;
        }
    }
    return inside;
}

bool segments_intersect(const Point& p1, const Point& p2, const Point& p3,
                        const Point& p4, bool* out_side_positive)
{
    const float d1 = side(p3, p4, p1);
    const float d2 = side(p3, p4, p2);
    const float d3 = side(p1, p2, p3);
    const float d4 = side(p1, p2, p4);
    if (out_side_positive) {
        *out_side_positive = d2 > d1;
    }
    return ((d1 > 0.f && d2 < 0.f) || (d1 < 0.f && d2 > 0.f)) &&
           ((d3 > 0.f && d4 < 0.f) || (d3 < 0.f && d4 > 0.f));
}

bool line_cross_matches(const Rule& rule, const Point& prev, const Point& cur)
{
    const float sp = side(rule.line_a, rule.line_b, prev);
    const float sc = side(rule.line_a, rule.line_b, cur);
    /* 必须真正穿过线段（含端点范围） */
    bool going_pos = false;
    if (!segments_intersect(prev, cur, rule.line_a, rule.line_b, &going_pos)) {
        return false;
    }
    (void)sp;
    (void)sc;
    if (rule.direction == 0) {
        return true;
    }
    /* going_pos: 朝正侧（a->b 左侧）移动 */
    if (rule.direction == 1) {
        return going_pos;
    }
    if (rule.direction == 2) {
        return !going_pos;
    }
    return true;
}

} // namespace zsmart::event
