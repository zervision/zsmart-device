#include "transport/ps_muxer.h"

#include <cstdint>

namespace zsmart::transport {
namespace {

/* 视频 PES stream_id */
constexpr uint8_t kVideoStreamId = 0xE0;
/* 音频 PES stream_id（GB28181 常用 audio stream 0） */
constexpr uint8_t kAudioStreamId = 0xC0;

/* 简易 MSB-first 位写入器，保证 pack header / PTS 位域正确。 */
struct BitWriter {
    std::vector<uint8_t>& out;
    uint32_t acc{0};
    int nbits{0};

    void put(uint64_t val, int bits)
    {
        for (int i = bits - 1; i >= 0; --i) {
            acc = (acc << 1) | static_cast<uint32_t>((val >> i) & 1u);
            if (++nbits == 8) {
                out.push_back(static_cast<uint8_t>(acc & 0xFF));
                acc = 0;
                nbits = 0;
            }
        }
    }
    void align()
    {
        if (nbits) {
            acc <<= (8 - nbits);
            out.push_back(static_cast<uint8_t>(acc & 0xFF));
            acc = 0;
            nbits = 0;
        }
    }
};

void write_pack_header(std::vector<uint8_t>& out, uint64_t scr_90k)
{
    out.push_back(0x00);
    out.push_back(0x00);
    out.push_back(0x01);
    out.push_back(0xBA);
    BitWriter w{out};
    w.put(0b01, 2);                         /* '01' */
    w.put((scr_90k >> 30) & 0x07, 3);       /* SCR_base[32..30] */
    w.put(1, 1);                            /* marker */
    w.put((scr_90k >> 15) & 0x7FFF, 15);    /* SCR_base[29..15] */
    w.put(1, 1);                            /* marker */
    w.put(scr_90k & 0x7FFF, 15);            /* SCR_base[14..0] */
    w.put(1, 1);                            /* marker */
    w.put(0, 9);                            /* SCR_extension = 0 */
    w.put(1, 1);                            /* marker */
    w.put(0x6270, 22);                      /* program_mux_rate（保守值） */
    w.put(1, 1);
    w.put(1, 1);
    w.put(0x1F, 5);                         /* reserved */
    w.put(0, 3);                            /* pack_stuffing_length = 0 */
    w.align();
}

} // namespace

void PsMuxer::mux_pes(uint8_t stream_id, const uint8_t* data, size_t size,
                      int64_t pts_ms, std::vector<uint8_t>& out)
{
    const uint64_t pts_90k =
        (pts_ms > 0) ? static_cast<uint64_t>(pts_ms) * 90u : 0u;
    const uint64_t scr = pts_90k + scr_seq_++;

    write_pack_header(out, scr);

    /* PES start code + stream_id */
    out.push_back(0x00);
    out.push_back(0x00);
    out.push_back(0x01);
    out.push_back(stream_id);

    /* PES_packet_length：视频置 0（无界，避免超 64K 帧溢出）；音频写实长。 */
    if (stream_id == kVideoStreamId) {
        out.push_back(0x00);
        out.push_back(0x00);
    } else {
        const uint32_t pes_len = static_cast<uint32_t>(8 + size); /* 3 flags+5 pts */
        out.push_back(static_cast<uint8_t>((pes_len >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>(pes_len & 0xFF));
    }

    /* flags：'10' + 无扰码 + PTS only */
    out.push_back(0x80);
    out.push_back(0x80); /* PTS_DTS_flags = '10' */
    out.push_back(0x05); /* PES_header_data_length = 5（仅 PTS） */

    /* PTS（33 位，90kHz），前缀 '0010' */
    BitWriter w{out};
    w.put(0b0010, 4);
    w.put((pts_90k >> 30) & 0x07, 3);
    w.put(1, 1);
    w.put((pts_90k >> 15) & 0x7FFF, 15);
    w.put(1, 1);
    w.put(pts_90k & 0x7FFF, 15);
    w.put(1, 1);
    w.align();

    /* 负载 */
    if (data && size) {
        out.insert(out.end(), data, data + size);
    }
}

void PsMuxer::mux_video(const uint8_t* data, size_t size, int64_t pts_ms,
                        bool /*keyframe*/, ipc_mini::media::Codec /*codec*/,
                        std::vector<uint8_t>& out)
{
    mux_pes(kVideoStreamId, data, size, pts_ms, out);
}

void PsMuxer::mux_audio(const uint8_t* data, size_t size, int64_t pts_ms,
                        ipc_mini::media::Codec /*codec*/,
                        std::vector<uint8_t>& out)
{
    mux_pes(kAudioStreamId, data, size, pts_ms, out);
}

} // namespace zsmart::transport
