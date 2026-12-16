#include "transport/rtp_push_plugin.h"

#include "media/media_frame.h"
#include "media/media_format.h"

#include <zn/util/log.h>

#include <memory>

namespace zsmart::transport {
namespace {

const char* codec_name(ipc_mini::media::Codec codec)
{
    using ipc_mini::media::Codec;
    switch (codec) {
    case Codec::H264:  return "H264";
    case Codec::H265:  return "H265";
    case Codec::AAC:   return "AAC";
    case Codec::G711A: return "G711A";
    case Codec::G711U: return "G711U";
    default:           return "unknown";
    }
}

} // namespace

RtpPushPlugin::RtpPushPlugin(PushTarget target)
    : target_(std::move(target)), rtp_(target_.ssrc, 96, 1400)
{
}

RtpPushPlugin::~RtpPushPlugin()
{
    stop();
}

bool RtpPushPlugin::start(const ipc_mini::core::ProtocolContext& context)
{
    if (running_.load()) {
        return true;
    }
    if (!context.media_source) {
        zn_error("[rtp-push] no media_source");
        return false;
    }
    context_ = context;
    running_.store(true);

    if (demand_mode_) {
        zn_info("[rtp-push] start(demand): target=%s:%d app=%s stream=%s stream_id=%d",
                target_.host.c_str(), target_.port, target_.app.c_str(),
                target_.stream.c_str(), target_.stream_id);
        return true;
    }
    set_active(true);
    return true;
}

bool RtpPushPlugin::set_active(bool on)
{
    if (!running_.load()) {
        return false;
    }
    if (on) {
        if (active_.load()) {
            return true;
        }
        if (target_.port > 0) {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!udp_.open(target_.host, target_.port)) {
                zn_error("[rtp-push] udp open failed %s:%d",
                         target_.host.c_str(), target_.port);
                return false;
            }
        }
        active_.store(true);
        zn_info("[rtp-push] active: target=%s:%d app=%s stream=%s stream_id=%d mode=%s",
                target_.host.c_str(), target_.port, target_.app.c_str(),
                target_.stream.c_str(), target_.stream_id,
                target_.port > 0 ? "PS-over-RTP push" : "log-only(P0)");
        const int sid = target_.stream_id;
        video_sub_ = context_.media_source->subscribe(
            sid, [this](std::shared_ptr<const ipc_mini::media::MediaFrame> frame) {
                if (frame && frame->type() == ipc_mini::media::MediaType::Video) {
                    on_video(frame);
                }
            });
        audio_sub_ = context_.media_source->subscribe(
            sid, [this](std::shared_ptr<const ipc_mini::media::MediaFrame> frame) {
                if (frame && frame->type() == ipc_mini::media::MediaType::Audio) {
                    on_audio(frame);
                }
            });
        context_.media_source->request_keyframe(sid);
        return true;
    }

    if (!active_.exchange(false)) {
        return true;
    }
    if (context_.media_source) {
        if (video_sub_) {
            context_.media_source->unsubscribe(target_.stream_id, video_sub_);
        }
        if (audio_sub_) {
            context_.media_source->unsubscribe(target_.stream_id, audio_sub_);
        }
    }
    video_sub_ = 0;
    audio_sub_ = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        udp_.close();
    }
    zn_info("[rtp-push] inactive: video_frames=%llu key=%llu audio_frames=%llu "
            "video_bytes=%llu",
            (unsigned long long)video_frames_.load(),
            (unsigned long long)video_keyframes_.load(),
            (unsigned long long)audio_frames_.load(),
            (unsigned long long)video_bytes_.load());
    return true;
}

void RtpPushPlugin::on_video(
    const std::shared_ptr<const ipc_mini::media::MediaFrame>& frame)
{
    const uint64_t n = ++video_frames_;
    video_bytes_.fetch_add(frame->size());
    if (frame->keyframe()) {
        video_keyframes_.fetch_add(1);
    }
    if (n <= 3 || (n % 60) == 0) {
        zn_info("[rtp-push] video #%llu codec=%s key=%d size=%zu pts=%lld",
                (unsigned long long)n, codec_name(frame->codec()),
                frame->keyframe() ? 1 : 0, frame->size(),
                (long long)frame->pts_ms());
    }
    if (!active_.load() || !udp_.is_open()) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!active_.load() || !udp_.is_open()) {
        return;
    }
    std::vector<uint8_t> ps;
    ps.reserve(frame->size() + 64);
    ps_.mux_video(frame->data(), frame->size(), frame->pts_ms(),
                  frame->keyframe(), frame->codec(), ps);
    const uint32_t ts90 = static_cast<uint32_t>(
        (frame->pts_ms() > 0 ? frame->pts_ms() : 0) * 90);
    rtp_.packetize(ps.data(), ps.size(), ts90,
                   [this](const uint8_t* d, size_t l) { udp_.send(d, l); });
}

void RtpPushPlugin::on_audio(
    const std::shared_ptr<const ipc_mini::media::MediaFrame>& frame)
{
    const uint64_t n = ++audio_frames_;
    if (n <= 3 || (n % 120) == 0) {
        zn_info("[rtp-push] audio #%llu codec=%s size=%zu pts=%lld",
                (unsigned long long)n, codec_name(frame->codec()),
                frame->size(), (long long)frame->pts_ms());
    }
    if (!active_.load() || !udp_.is_open()) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!active_.load() || !udp_.is_open()) {
        return;
    }
    std::vector<uint8_t> ps;
    ps.reserve(frame->size() + 64);
    ps_.mux_audio(frame->data(), frame->size(), frame->pts_ms(), frame->codec(),
                  ps);
    const uint32_t ts90 = static_cast<uint32_t>(
        (frame->pts_ms() > 0 ? frame->pts_ms() : 0) * 90);
    rtp_.packetize(ps.data(), ps.size(), ts90,
                   [this](const uint8_t* d, size_t l) { udp_.send(d, l); });
}

void RtpPushPlugin::stop()
{
    if (!running_.exchange(false)) {
        return;
    }
    active_.store(false);
    if (context_.media_source) {
        if (video_sub_) {
            context_.media_source->unsubscribe(target_.stream_id, video_sub_);
        }
        if (audio_sub_) {
            context_.media_source->unsubscribe(target_.stream_id, audio_sub_);
        }
    }
    video_sub_ = 0;
    audio_sub_ = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        udp_.close();
    }
    zn_info("[rtp-push] stop: video_frames=%llu key=%llu audio_frames=%llu "
            "video_bytes=%llu",
            (unsigned long long)video_frames_.load(),
            (unsigned long long)video_keyframes_.load(),
            (unsigned long long)audio_frames_.load(),
            (unsigned long long)video_bytes_.load());
}

} // namespace zsmart::transport
