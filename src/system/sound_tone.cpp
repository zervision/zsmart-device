/**
 * @file sound_tone.cpp
 * @brief 事件报警提示音：纯代码生成 8kHz µ-law 断续蜂鸣，不依赖音频资产。
 */
#include "system/sound_tone.h"

#include <cmath>

namespace zsmart::system {
namespace {

/* 线性 PCM(16bit) → G.711 µ-law。 */
uint8_t linear_to_ulaw(int16_t pcm)
{
    constexpr int kClip = 32635;
    int sample = pcm;
    int sign = 0;
    if (sample < 0) {
        sample = -sample;
        sign = 0x80;
    }
    if (sample > kClip) {
        sample = kClip;
    }
    sample += 0x84;
    int exponent = 7;
    for (int mask = 0x4000; (sample & mask) == 0 && exponent > 0; --exponent) {
        mask >>= 1;
    }
    const int mantissa = (sample >> (exponent + 3)) & 0x0F;
    const uint8_t ulaw = static_cast<uint8_t>(~(sign | (exponent << 4) | mantissa));
    return ulaw;
}

void append_silence(std::vector<uint8_t>& out, int ms, int sample_rate)
{
    const int count = sample_rate * ms / 1000;
    out.insert(out.end(), static_cast<size_t>(count), 0xFF);
}

void append_beep(std::vector<uint8_t>& out, int freq_hz, int ms, int sample_rate)
{
    const int count = sample_rate * ms / 1000;
    for (int i = 0; i < count; ++i) {
        const double t = static_cast<double>(i) / sample_rate;
        const int16_t pcm = static_cast<int16_t>(
            12000.0 * std::sin(2.0 * 3.14159265358979323846 * freq_hz * t));
        out.push_back(linear_to_ulaw(pcm));
    }
}

} // namespace

std::vector<uint8_t> make_g711u_alarm_tone()
{
    constexpr int kRate = 8000;
    std::vector<uint8_t> out;
    /* 3 短声（1000Hz, 180ms），声间 120ms 静音。 */
    for (int i = 0; i < 3; ++i) {
        append_beep(out, 1000, 180, kRate);
        append_silence(out, 120, kRate);
    }
    return out;
}

} // namespace zsmart::system
