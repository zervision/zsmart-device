#pragma once

/**
 * 画质/性能派生规则（与芯片、厂商 SDK 无关的物理与策略约束）。
 *
 * 这些规则在 core 定义，适配器只负责按解出来的值去执行（能做就做，
 * 做不到按 DeviceCapabilities 报 warning）。目的是把调参经验沉淀在框架里，
 * 而不是散落在某个机型的 IQ ini 或适配器代码里。
 */
namespace ipc_mini::config {

/** 运动清晰优先的快门上限基准：1/50s。
 *  - 50Hz 市电下是防频闪安全线（长于此会出现横纹）；
 *  - 同时是肉眼可感的运动拖影阈值（1/15s 时人走快一点就糊）。 */
constexpr int kMotionSafeExposureUs = 20000;

/**
 * 由编码帧率派生的 AE 快门上限（微秒）：不超过帧间隔（1/fps），也不超过 1/50s。
 * 例：fps=25 → min(40000, 20000) = 20000；fps=60 → 16666；fps=15 → 20000。
 */
inline int max_exposure_us_for_fps(int fps)
{
    if (fps <= 0) {
        return kMotionSafeExposureUs;
    }
    const int frame_interval_us = 1000000 / fps;
    return frame_interval_us < kMotionSafeExposureUs ? frame_interval_us
                                                     : kMotionSafeExposureUs;
}

} // namespace ipc_mini::config
