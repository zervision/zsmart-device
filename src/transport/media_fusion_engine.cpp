#include "transport/media_fusion_engine.h"

#include "media/media_format.h"
#include "media/media_frame.h"

#include <zms/server.h>
#include <zms/core/module.h>
#include <zms/publish/ingest/common/stream_ingest.h>
#include <zms/session/webrtc/webrtc_port.h>
#include <zms/media/codec/codec_id.h>

#include <zn/util/log.h>
#include <zn/zn_errno.h>

#include <cstdint>
#include <cstring>

namespace zsmart::transport {
namespace {

using ipc_mini::media::Codec;

zms_codec_id to_zms_codec(Codec c)
{
    switch (c) {
    case Codec::H264:  return ZMS_CODEC_H264;
    case Codec::H265:  return ZMS_CODEC_H265;
    case Codec::AAC:   return ZMS_CODEC_AAC;
    case Codec::G711A: return ZMS_CODEC_G711A;
    case Codec::G711U: return ZMS_CODEC_G711U;
    default:           return ZMS_CODEC_INVALID;
    }
}

uint32_t ms_u32(int64_t v) { return v > 0 ? static_cast<uint32_t>(v) : 0u; }

} // namespace

MediaFusionEngine& MediaFusionEngine::instance()
{
    static MediaFusionEngine eng;
    return eng;
}

MediaFusionEngine::~MediaFusionEngine() { shutdown(); }

bool MediaFusionEngine::init(const Options& opts)
{
    if (init_tried_.exchange(true)) {
        return ready_.load();
    }
    opts_ = opts;

    /* 1. 加载动态模块（webrtc / storage 等 .so）；目录不存在视为无模块。 */
    if (!opts_.module_dir.empty()) {
        const int n = zms_module_load_dir(opts_.module_dir.c_str());
        zn_info("[zms] module_load_dir=%s loaded=%d", opts_.module_dir.c_str(), n);
    }

    /* 2. 创建并启动服务（内部装配模块、注入 WebRTC 端口、起 poller）。 */
    const char* ini = opts_.config_ini.empty() ? nullptr : opts_.config_ini.c_str();
    server_ = zms_server_create_from_ini(ini, nullptr);
    if (!server_) {
        zn_error("[zms] server create failed (ini=%s)",
                 ini ? ini : "<default>");
        return false;
    }
    const zn_err_t err = zms_server_start(server_);
    if (err != ZN_OK) {
        zn_error("[zms] server start failed: %s", zn_strerror(err));
        zms_server_destroy(server_);
        server_ = nullptr;
        return false;
    }
    if (!zms_webrtc_port_ready()) {
        zn_warn("[zms] webrtc port not ready (module not loaded?)");
    }

    /* 3. run() 仅阻塞并等待停止标志；克隆生产生命周期。 */
    run_thread_ = std::thread([this] {
        if (server_) {
            zms_server_run(server_, -1);
        }
    });

    ready_.store(true);
    zn_info("[zms] in-process engine started app=%s stream=%s",
            opts_.app.c_str(), opts_.stream.c_str());
    return true;
}

zms_live_ingest* MediaFusionEngine::ensure_ingest(const std::string& app,
                                                  const std::string& stream)
{
    const std::string key = app + "/" + stream;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = ingests_.find(key);
        if (it != ingests_.end()) {
            return it->second;
        }
    }
    zms_live_ingest* in = zms_live_ingest_create_publish(app.c_str(), stream.c_str(), nullptr);
    if (!in) {
        zn_error("[zms] create_publish ingest failed app=%s stream=%s", app.c_str(),
                 stream.c_str());
        return nullptr;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ingests_[key] = in;
    }
    zn_info("[zms] ingest ready app=%s stream=%s", app.c_str(), stream.c_str());
    return in;
}

void MediaFusionEngine::feed_video(const ipc_mini::media::MediaFrame& frame)
{
    if (!ready_.load()) {
        return;
    }
    zms_live_ingest* in = ensure_ingest(opts_.app, opts_.stream);
    if (!in) {
        return;
    }
    const uint32_t dts = ms_u32(frame.dts_ms());
    const uint32_t pts = ms_u32(frame.pts_ms());
    const int key = frame.keyframe() ? 1 : 0;
    if (frame.codec() == Codec::H265) {
        zms_live_ingest_input_h265_annexb(in, frame.data(), frame.size(), dts, pts, key);
    } else {
        zms_live_ingest_input_h264_annexb(in, frame.data(), frame.size(), dts, pts, key);
    }
}

void MediaFusionEngine::feed_audio(const ipc_mini::media::MediaFrame& frame)
{
    if (!ready_.load()) {
        return;
    }
    zms_live_ingest* in = ensure_ingest(opts_.app, opts_.stream);
    if (!in) {
        return;
    }
    const uint32_t dts = ms_u32(frame.dts_ms());
    if (frame.codec() == Codec::AAC) {
        zms_live_ingest_input_aac_es(in, frame.data(), frame.size(), dts);
    } else {
        const zms_codec_id codec = to_zms_codec(frame.codec());
        if (codec == ZMS_CODEC_INVALID) {
            return;
        }
        /* 防御：G711 单帧应为 20ms（8k 单声道 = 160B）。上游若误报整块缓冲长度
         * （曾出现 1.3MB/帧），直接喂给 ingest 会撑爆 gop ring 并拖垮 CPU，这里
         * 按上限截断兜底。 */
        std::size_t size = frame.size();
        if (size > 640) {
            size = 640;
        }
        zms_live_ingest_input_g711_es(in, codec, frame.data(), size, dts);
    }
}

bool MediaFusionEngine::whip_start(const std::string& url, const std::string& app,
                                   const std::string& stream, const std::string& token)
{
    const zms_webrtc_port_ops* port = zms_webrtc_port_get();
    if (!port || !port->client_launch) {
        zn_error("[zms] webrtc port not available, cannot launch WHIP");
        return false;
    }
    const int rc = port->client_launch("whip", url.c_str(), app.c_str(), stream.c_str(),
                                       token.empty() ? nullptr : token.c_str(), nullptr);
    if (rc != 0) {
        zn_warn("[zms] WHIP client_launch rc=%d url=%s", rc, url.c_str());
        return false;
    }
    zn_info("[zms] WHIP client queued url=%s -> %s/%s", url.c_str(), app.c_str(),
            stream.c_str());
    return true;
}

void MediaFusionEngine::whip_stop(const std::string& app, const std::string& stream)
{
    const zms_webrtc_port_ops* port = zms_webrtc_port_get();
    if (!port || !port->client_stats_all || !port->client_stop) {
        return;
    }
    zms_webrtc_client_stats stats[16];
    const std::size_t n = port->client_stats_all(stats, 16);
    for (std::size_t i = 0; i < n; ++i) {
        if (std::strcmp(stats[i].kind, "whip") == 0 && app == stats[i].app &&
            stream == stats[i].stream) {
            port->client_stop(stats[i].id);
            zn_info("[zms] WHIP client_stop id=%s %s/%s", stats[i].id, app.c_str(),
                    stream.c_str());
        }
    }
}

void MediaFusionEngine::shutdown()
{
    if (!init_tried_.load()) {
        return;
    }
    if (server_) {
        zms_server_request_stop(server_);
    }
    if (run_thread_.joinable()) {
        run_thread_.join();
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& kv : ingests_) {
            if (kv.second) {
                zms_live_ingest_destroy(kv.second);
            }
        }
        ingests_.clear();
    }
    if (server_) {
        zms_server_stop(server_);
        zms_server_destroy(server_);
        server_ = nullptr;
    }
    ready_.store(false);
    zn_info("[zms] engine shutdown");
}

} // namespace zsmart::transport
