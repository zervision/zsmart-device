#pragma once

#include <cstdint>
#include <vector>

namespace zsmart::system {

/**
 * 生成 G.711 µ-law 提示音（8kHz 单声道），用于事件声音报警。
 * 输出为 0xFF 静音交替的断续蜂鸣音（3 短声），请勿在音频线程高频调用。
 */
std::vector<uint8_t> make_g711u_alarm_tone();

} // namespace zsmart::system
