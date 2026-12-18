#include "transport/media_fusion_feeder_plugin.h"

#include "media/media_format.h"
#include "media/media_frame.h"
#include "transport/media_fusion_engine.h"

#include <zn/util/log.h>

#include <chrono>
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

MediaFusionFeederPlugin::MediaFusionFeederPlugin(Config cfg) : cfg_(std::move(cfg)) {}

MediaFusionFeederPlugin::~MediaFusionFeederPlugin() { stop(); }

bool MediaFusionFeederPlugin::start(const ipc_mini::core::ProtocolContext& context)
{
    if (running_.load()) {
        return true;
    }
    if (!context.media_source) {
        zn_error("[zms-feed] no media_source");
        return false;
    }
    context_ = context;

    /* 进程内引擎初始化（幂等；失败则退化为仅本地，不影响设备其它功能）。 */
    MediaFusionEngine::Options opts;
    opts.config_ini = cfg_.zms_config;
    opts.module_dir = cfg_.module_dir;
    opts.app = cfg_.app;
    opts.stream = cfg_.stream;
    if (!MediaFusionEngine::instance().init(opts)) {
        zn_warn("[zms-feed] engine init failed, feeding disabled");
        return false;
    }
    running_.store(true);

    /* 不再每秒额外请求 IDR：编码器本身 GOP=1s（gop=venc_fr=15 帧），再叠加每秒一次
     * 请求会把 IDR 频率翻倍到 ~2/s（90KB 级大帧吃掉一半码率、P 帧运动发糊），且每个
     * IDR 都是一次突发。这里只保留「激活时 + WHIP 建链后」的按需请求（见 bridge）。 */

    if (demand_mode_) {
        zn_info("[zms-feed] start(demand): app=%s stream=%s stream_id=%d", cfg_.app.c_str(),
                cfg_.stream.c_str(), cfg_.stream_id);
        return true;
    }
    set_active(true);
    return true;
}

bool MediaFusionFeederPlugin::request_keyframe()
{
    if (!context_.media_source) {
        return false;
    }
    return context_.media_source->request_keyframe(cfg_.stream_id);
}

bool MediaFusionFeederPlugin::set_active(bool on)
{
    if (!running_.load()) {
        return false;
    }
    if (!on && keep_active_.load()) {
        /* 录像开启时常驻喂流：信令 stream.stop 只停 WHIP，不解除 MediaSource 订阅。 */
        return true;
    }
    if (on) {
        if (active_.load()) {
            return true;
        }
        active_.store(true);
        zn_info("[zms-feed] active: app=%s stream=%s stream_id=%d", cfg_.app.c_str(),
                cfg_.stream.c_str(), cfg_.stream_id);
        const int sid = cfg_.stream_id;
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
            context_.media_source->unsubscribe(cfg_.stream_id, video_sub_);
        }
        if (audio_sub_) {
            context_.media_source->unsubscribe(cfg_.stream_id, audio_sub_);
        }
    }
    video_sub_ = 0;
    audio_sub_ = 0;
    zn_info("[zms-feed] inactive: video_frames=%llu key=%llu audio_frames=%llu",
            (unsigned long long)video_frames_.load(),
            (unsigned long long)video_keyframes_.load(),
            (unsigned long long)audio_frames_.load());
    return true;
}

void MediaFusionFeederPlugin::on_video(
    const std::shared_ptr<const ipc_mini::media::MediaFrame>& frame)
{
    const uint64_t n = ++video_frames_;
    if (frame->keyframe()) {
        video_keyframes_.fetch_add(1);
    }
    if (n <= 3 || (n % 90) == 0) {
        zn_info("[zms-feed] video #%llu codec=%s key=%d size=%zu pts=%lld",
                (unsigned long long)n, codec_name(frame->codec()),
                frame->keyframe() ? 1 : 0, frame->size(), (long long)frame->pts_ms());
    }
    if (!active_.load()) {
        return;
    }
    MediaFusionEngine::instance().feed_video(*frame);
}

void MediaFusionFeederPlugin::on_audio(
    const std::shared_ptr<const ipc_mini::media::MediaFrame>& frame)
{
    const uint64_t n = ++audio_frames_;
    if (n <= 3 || (n % 150) == 0) {
        zn_info("[zms-feed] audio #%llu codec=%s size=%zu pts=%lld",
                (unsigned long long)n, codec_name(frame->codec()), frame->size(),
                (long long)frame->pts_ms());
    }
    if (!active_.load()) {
        return;
    }
    MediaFusionEngine::instance().feed_audio(*frame);
}

void MediaFusionFeederPlugin::stop()
{
    if (!running_.exchange(false)) {
        return;
    }
    set_active(false);
    zn_info("[zms-feed] stop: video_frames=%llu key=%llu audio_frames=%llu",
            (unsigned long long)video_frames_.load(),
            (unsigned long long)video_keyframes_.load(),
            (unsigned long long)audio_frames_.load());
}

} // namespace zsmart::transport
