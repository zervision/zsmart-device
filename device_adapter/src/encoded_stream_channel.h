#pragma once

#include "encoded_frame.h"
#include "config/stream_config.h"
#include "media/media_source.h"
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

/*
 * stream_observer.h includes <thread>, and also declares on_stream_error(..., int32_t errno).
 * Pre-include <thread> while errno macro is intact, then undef only for stream_observer parse.
 */
#include <cerrno>
#include <mutex>
#include <thread>

#pragma push_macro("errno")
#undef errno
#include <stream_observer.h>
#pragma pop_macro("errno")

#include <dev_chn.h>

namespace ipc_mini::device_adapter {

class EncodedStreamChannel final : public hisilicon::dev::chn {
public:
    EncodedStreamChannel(const char* sensor_name, const char* encoder_mode,
                         int32_t channel_id,
                         std::shared_ptr<media::MediaSource> media_source);

    void on_stream_come(ipc_mini::util::stream_obj_ptr sobj,
                        ipc_mini::util::stream_head* head,
                        const char* buf, int32_t len) override;
    void on_stream_error(ipc_mini::util::stream_obj_ptr sobj, int32_t error_code) override;

    bool register_encoded_tracks(const config::StreamsConfig& streams,
                                 media::Codec video_codec);
    bool start_encoders(const config::EncodedStreamConfig& main,
                        const config::EncodedStreamConfig& sub);
    bool register_audio_tracks(media::Codec audio_codec, int sample_rate,
                               int channels, int bits_per_sample);

    /** 遥测：最近一帧编码字节数（视频；stream_id 越界返回 0）。 */
    int last_frame_bytes(int stream_id) const;
    /** 遥测：按 PTS 间隔估算的实测帧率。调用方（pipeline.metrics）低频读取。 */
    int sample_fps(int stream_id) const;

private:
    /** 帧回调内只做 relaxed 原子累加（HiSilicon venc 回调栈很小，禁止加重活）。 */
    struct StreamCounters {
        std::atomic<uint64_t> frames{0};
        std::atomic<uint32_t> last_bytes{0};
        std::atomic<int64_t> last_pts_ms{0};
    };
    static constexpr int kMaxTrackedStreams = 3;

    std::shared_ptr<media::MediaSource> media_source_;
    std::string encoder_mode_;
    media::Codec audio_codec_{media::Codec::Unknown};
    StreamCounters counters_[kMaxTrackedStreams];
    /* sample_fps 的采样基线：仅 metrics 读取方使用（单读者），不加锁 */
    mutable uint64_t sample_prev_frames_[kMaxTrackedStreams]{};
    mutable int64_t sample_prev_pts_ms_[kMaxTrackedStreams]{};
};

} // namespace ipc_mini::device_adapter
