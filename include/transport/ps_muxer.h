#pragma once

#include "media/media_format.h"

#include <cstdint>
#include <vector>

namespace zsmart::transport {

/**
 * 极简 MPEG-PS 封装器（GB28181 风格 PS-over-RTP 推流用）。
 *
 * 每帧产出一个 PS 访问单元：pack_header + PES。视频 stream_id=0xE0，
 * 音频(G711) stream_id=0xC0。时间戳按 90kHz 写入 PTS（无 B 帧，DTS=PTS）。
 * 不写 system_header（ffmpeg/zmedia 系 demuxer 可容忍缺省）。
 */
class PsMuxer {
public:
    void mux_video(const uint8_t* data, size_t size, int64_t pts_ms,
                   bool keyframe, ipc_mini::media::Codec codec,
                   std::vector<uint8_t>& out);

    void mux_audio(const uint8_t* data, size_t size, int64_t pts_ms,
                   ipc_mini::media::Codec codec, std::vector<uint8_t>& out);

private:
    /* 写一个完整 PS 访问单元（pack header + 单个 PES）。 */
    void mux_pes(uint8_t stream_id, const uint8_t* data, size_t size,
                 int64_t pts_ms, std::vector<uint8_t>& out);

    uint32_t scr_seq_{0};
    /* 最近一次音频编码类型（PSM 里声明用，默认 G711U）。 */
    ipc_mini::media::Codec audio_codec_{ipc_mini::media::Codec::G711U};
};

} // namespace zsmart::transport
