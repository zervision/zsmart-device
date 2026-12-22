#pragma once

#include <cstdint>
#include <vector>

namespace ipc_mini::device {

/**
 * 单条编码流的运行期遥测（厂商无关）。
 * 适配器按自身 SDK 填充；未知字段保持 0 / -1。
 */
struct StreamMetrics {
    int stream_id{0};
    /** 最近采样窗口的实测编码帧率。 */
    int fps_actual{0};
    /** 最近一帧编码字节数。 */
    int frame_bytes{0};
    /** 编码器统计的平均 QP（-1 = 不可用）。 */
    int mean_qp{-1};
    /** 编码缓冲丢帧累计（0 = 不可用/无丢帧）。 */
    int discard_pics{0};
};

/**
 * 设备级运行期遥测（厂商无关契约）。
 * 用于调参、画质回归、跨机型对比与后续自适应策略。
 */
struct DeviceMetrics {
    /** ISP 实际曝光时间（微秒，0 = 不可用）。 */
    int64_t exp_time_us{0};
    /** 模拟增益（倍率×1024，0 = 不可用）。 */
    int gain_x1024{0};
    /** ISO（0 = 不可用）。 */
    int iso{0};
    /** 曝光是否顶到上限（暗光/长快门告警）。 */
    bool exposure_is_max{false};
    /** 各视频码流遥测。 */
    std::vector<StreamMetrics> streams;
    /** NPU 推理最近一次耗时（毫秒，0 = 不可用）。 */
    int npu_ms{0};
};

} // namespace ipc_mini::device
