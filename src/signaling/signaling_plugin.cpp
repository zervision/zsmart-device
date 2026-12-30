#include "signaling/signaling_plugin.h"
#include "core/device_pipeline.h"
#include "config/stream_config.h"

#include "media/detection.h"

#include <zn/util/log.h>

#include <cstdio>
#include <cstring>
#include <utility>

namespace zsmart::signaling {

SignalingPlugin::SignalingPlugin(ipc_mini::config::SignalingConfig config,
                                 std::shared_ptr<zsmart::transport::IMediaPushBridge> bridge)
    : config_(std::move(config)), bridge_(std::move(bridge))
{
}

SignalingPlugin::~SignalingPlugin()
{
    stop();
}

int SignalingPlugin::cb_push_start(void* user, const char* stream, const char* whip_url,
                                   const char* token, int ai_detect)
{
    auto* self = static_cast<SignalingPlugin*>(user);
    if (!self || !self->bridge_ || !stream) {
        return -1;
    }
    zn_info("[signaling] stream.start stream=%s whip=%s ai=%d", stream,
            whip_url ? whip_url : "", ai_detect ? 1 : 0);
    /* push_start 异步建 WHIP，真正就绪/失败后再回报 stream.started，避免云端
     * 在媒体源还没上线时就切 pushing、观看端白等 WHEP 404 / P2P 超时。 */
    self->bridge_->push_start(
        stream, whip_url ? whip_url : "", token ? token : "", ai_detect != 0,
        [self](const std::string& s, bool ok, const std::string& err) {
            if (!self || !self->running_.load() || !self->client_) {
                return;
            }
            zn_info("[signaling] stream.started stream=%s ok=%d%s%s", s.c_str(), ok ? 1 : 0,
                    err.empty() ? "" : " err=", err.empty() ? "" : err.c_str());
            (void)zsig_client_send_stream_started(self->client_, s.c_str(), ok ? 1 : 0,
                                                  err.empty() ? nullptr : err.c_str());
        });
    return 0;
}

int SignalingPlugin::cb_push_stop(void* user, const char* stream, const char* reason)
{
    auto* self = static_cast<SignalingPlugin*>(user);
    if (!self || !self->bridge_ || !stream) {
        return -1;
    }
    zn_info("[signaling] stream.stop stream=%s reason=%s", stream, reason ? reason : "");
    self->bridge_->push_stop(stream, reason ? reason : "");
    return 0;
}

int SignalingPlugin::cb_control(void* user, const char* ref, const char* channel,
                                const char* payload_json)
{
    auto* self = static_cast<SignalingPlugin*>(user);
    if (!self) {
        return -1;
    }
    const std::string rf = ref ? ref : "";
    const std::string ch = channel ? channel : "";
    const std::string pl = payload_json ? payload_json : "{}";
    if (self->control_handler_) {
        return self->control_handler_(self->client_, rf, ch, pl) ? 0 : -1;
    }
    zn_info("[signaling] control.request channel=%s payload=%s (unsupported)", ch.c_str(),
            pl.c_str());
    return -1;
}

void SignalingPlugin::cb_ai_subscribe(void* user, const char* stream, int enabled)
{
    auto* self = static_cast<SignalingPlugin*>(user);
    if (!self) {
        return;
    }
    self->ai_subscribed_.store(enabled ? 1 : 0);
    /* 观看端订阅/退订检测框时按需启停 AI 检测流（streams.ai.start=on_demand）。 */
    const int ai_stream_id = ipc_mini::config::stream_id_from_name("ai");
    bool ai_started = true;
    if (self->context_.device && ai_stream_id >= 0) {
        ai_started = self->context_.device->set_stream_active(0, ai_stream_id, enabled != 0);
    }
    zn_info("[signaling] ai.subscribe stream=%s enabled=%d ai_stream=%s", stream ? stream : "",
            enabled ? 1 : 0, ai_started ? "ok" : "unavailable");
}

void SignalingPlugin::cb_turn_credentials(void* user, const char* username, const char* password,
                                          const char* realm, int ttl)
{
    auto* self = static_cast<SignalingPlugin*>(user);
    zn_info("[signaling] turn.credentials user=%s realm=%s ttl=%d", username ? username : "",
            realm ? realm : "", ttl);
    if (self && self->turn_handler_ && username && password) {
        self->turn_handler_(username, password);
        self->has_turn_creds_ = true;
        self->turn_creds_at_ = std::chrono::steady_clock::now();
    }
}

void SignalingPlugin::cb_connected(void* user, const char* session_id, int heartbeat_sec)
{
    auto* self = static_cast<SignalingPlugin*>(user);
    zn_info("[signaling] connected session=%s heartbeat=%ds", session_id ? session_id : "",
            heartbeat_sec);
    /* 连上云端后立刻换短时 TURN 凭证，替掉配置里的静态账号（安全文档 M1-1.3）。 */
    if (self && self->client_) {
        (void)zsig_client_request_turn_credentials(self->client_);
    }
}

void SignalingPlugin::cb_disconnected(void* user, int code, const char* reason)
{
    auto* self = static_cast<SignalingPlugin*>(user);
    zn_warn("[signaling] disconnected code=%d reason=%s", code, reason ? reason : "");
    /* 云端重启/网络断开后旧推流会话已失效，主动停掉全部推流，避免板端残留
     * WHIP 客户端；重连后由云端按需重新下发 stream.start。 */
    if (self && self->bridge_) {
        self->bridge_->push_stop_all("signaling disconnected");
    }
}

void SignalingPlugin::cb_p2p_request(void* user, const char* stream, const char* peer)
{
    auto* self = static_cast<SignalingPlugin*>(user);
    if (!self || !self->bridge_ || !stream || !peer) {
        return;
    }
    zn_info("[signaling] p2p.request stream=%s peer=%s", stream, peer);
    /* P2P 会话建连要用 TURN 临时凭证 gather relay 候选。长连设备凭证可能快过期
     * （ttl 3600s），这里提前刷新（30 分钟前）供本次/下次 P2P 使用；立即发请求，
     * 不等回复再开 P2P，避免阻塞建连。 */
    if (self->client_) {
        const auto now = std::chrono::steady_clock::now();
        const bool stale =
            !self->has_turn_creds_ ||
            now - self->turn_creds_at_ > std::chrono::minutes(30);
        if (stale) {
            zn_info("[signaling] p2p.request refresh turn.credentials (stale=%d)",
                    self->has_turn_creds_ ? 1 : 0);
            (void)zsig_client_request_turn_credentials(self->client_);
        }
    }
    self->bridge_->p2p_request(stream, peer);
}

void SignalingPlugin::cb_p2p_answer(void* user, const char* stream, const char* peer,
                                    const char* sdp)
{
    auto* self = static_cast<SignalingPlugin*>(user);
    if (!self || !self->bridge_ || !stream || !peer || !sdp) {
        return;
    }
    zn_info("[signaling] p2p.answer stream=%s peer=%s sdp=%zu", stream, peer, std::strlen(sdp));
    self->bridge_->p2p_answer(stream, peer, sdp);
}

void SignalingPlugin::cb_p2p_candidate(void* user, const char* stream, const char* peer,
                                       const char* candidate)
{
    auto* self = static_cast<SignalingPlugin*>(user);
    if (!self || !self->bridge_ || !stream || !peer || !candidate) {
        return;
    }
    self->bridge_->p2p_candidate(stream, peer, candidate);
}

void SignalingPlugin::cb_p2p_stop(void* user, const char* stream, const char* peer)
{
    auto* self = static_cast<SignalingPlugin*>(user);
    if (!self || !self->bridge_ || !stream || !peer) {
        return;
    }
    zn_info("[signaling] p2p.stop stream=%s peer=%s", stream, peer);
    self->bridge_->p2p_stop(stream, peer);
}

bool SignalingPlugin::start(const ipc_mini::core::ProtocolContext& context)
{
    if (running_.load()) {
        return true;
    }
    context_ = context;

    zsig_media_ops ops {};
    ops.user = this;
    ops.push_start = &SignalingPlugin::cb_push_start;
    ops.push_stop = &SignalingPlugin::cb_push_stop;
    ops.control = &SignalingPlugin::cb_control;
    ops.on_ai_subscribe = &SignalingPlugin::cb_ai_subscribe;
    ops.on_turn_credentials = &SignalingPlugin::cb_turn_credentials;
    ops.on_connected = &SignalingPlugin::cb_connected;
    ops.on_disconnected = &SignalingPlugin::cb_disconnected;
    ops.on_p2p_request = &SignalingPlugin::cb_p2p_request;
    ops.on_p2p_answer = &SignalingPlugin::cb_p2p_answer;
    ops.on_p2p_candidate = &SignalingPlugin::cb_p2p_candidate;
    ops.on_p2p_stop = &SignalingPlugin::cb_p2p_stop;

    const char* streams[ZSIG_MAX_STREAMS] = {nullptr};
    int stream_count = 0;
    for (const auto& s : config_.streams) {
        if (stream_count >= ZSIG_MAX_STREAMS) {
            break;
        }
        streams[stream_count++] = s.c_str();
    }
    if (stream_count == 0) {
        streams[stream_count++] = config_.engine.stream.c_str();
    }

    zsig_client_config zc {};
    zc.url = config_.url.c_str();
    zc.token = config_.token.empty() ? nullptr : config_.token.c_str();
    zc.device_id = config_.device_id.c_str();
    zc.app = config_.app.c_str();
    for (int i = 0; i < ZSIG_MAX_STREAMS; ++i) {
        zc.streams[i] = nullptr;
    }
    for (int i = 0; i < stream_count && i < ZSIG_MAX_STREAMS; ++i) {
        zc.streams[i] = streams[i];
    }
    zc.stream_count = stream_count;
    zc.caps_json = config_.caps_json.empty() ? nullptr : config_.caps_json.c_str();
    zc.video_codec = config_.video_codec.c_str();
    zc.audio_codec = config_.audio_codec.c_str();
    zc.ai_detect = config_.ai_detect ? 1 : 0;
    zc.heartbeat_sec = config_.heartbeat_sec;
    zc.tls_verify = config_.tls_verify ? 1 : 0;
    zc.ca_file = config_.ca_file.empty() ? nullptr : config_.ca_file.c_str();

    client_ = zsig_client_create(&zc, &ops);
    if (!client_) {
        zn_error("[signaling] client create failed url=%s", config_.url.c_str());
        return false;
    }
    if (zsig_client_start(client_) != ZSIG_OK) {
        zn_error("[signaling] client start failed url=%s", config_.url.c_str());
        zsig_client_destroy(&client_);
        client_ = nullptr;
        return false;
    }
    if (bridge_) {
        zsmart::transport::P2PSender sender;
        sender.offer = [this](const std::string& stream, const std::string& to,
                              const std::string& sdp) {
            if (client_) {
                (void)zsig_client_send_p2p_offer(client_, stream.c_str(), to.c_str(), sdp.c_str());
            }
        };
        sender.candidate = [this](const std::string& stream, const std::string& to,
                                  const std::string& cand) {
            if (client_) {
                (void)zsig_client_send_p2p_candidate(client_, stream.c_str(), to.c_str(),
                                                     cand.c_str());
            }
        };
        sender.closed = [this](const std::string& stream, const std::string& to,
                               const std::string& reason) {
            if (client_) {
                (void)zsig_client_send_p2p_closed(client_, stream.c_str(), to.c_str(),
                                                  reason.c_str());
            }
        };
        bridge_->p2p_set_sender(std::move(sender));
    }
    if (context_.detection_source && config_.ai_detect) {
        detect_sub_ = context_.detection_source->subscribe(
            [this](const ipc_mini::media::DetectionResult& result) {
                on_detection(result);
            });
    }
    running_.store(true);
    zn_info("[signaling] started url=%s device_id=%s app=%s streams=%d ai_detect=%d",
            config_.url.c_str(), config_.device_id.c_str(), config_.app.c_str(),
            stream_count, config_.ai_detect ? 1 : 0);
    return true;
}

void SignalingPlugin::stop()
{
    if (!running_.exchange(false)) {
        return;
    }
    if (context_.detection_source && detect_sub_) {
        context_.detection_source->unsubscribe(detect_sub_);
    }
    detect_sub_ = 0;
    /* 先停桥（会 join 工作线程，期间可能触发 push_start 回调），再销毁信令客户端，
     * 避免回调拿已释放的 client_。 */
    if (bridge_) {
        bridge_->shutdown();
    }
    if (client_) {
        zsig_client_destroy(&client_);
        client_ = nullptr;
    }
    zn_info("[signaling] stopped");
}

std::string SignalingPlugin::build_detect_json(
    const ipc_mini::media::DetectionResult& r) const
{
    std::string s;
    s.reserve(128 + r.boxes.size() * 96);
    char head[128];
    /* ts_ms：检测帧的 UTC 毫秒时间戳（与录像/事件同一时间轴，云端据此落事件库）；
     * pts_ms 保留兼容（同为 UTC 毫秒）。 */
    std::snprintf(head, sizeof(head),
                  "{\"pts_ms\":%lld,\"ts_ms\":%lld,\"w\":%d,\"h\":%d,\"objs\":[",
                  (long long)r.pts_ms, (long long)r.pts_ms, r.frame_width, r.frame_height);
    s += head;
    for (std::size_t i = 0; i < r.boxes.size(); ++i) {
        const auto& b = r.boxes[i];
        char one[160];
        std::snprintf(one, sizeof(one),
                      "%s{\"cls\":%d,\"s\":%.3f,\"x\":%.4f,\"y\":%.4f,\"bw\":%.4f,"
                      "\"bh\":%.4f}",
                      i ? "," : "", b.class_id, b.score, b.x, b.y, b.w, b.h);
        s += one;
    }
    s += "]}";
    return s;
}

void SignalingPlugin::on_detection(const ipc_mini::media::DetectionResult& result)
{
    if (!running_.load() || !client_) {
        return;
    }
    const std::string stream =
        config_.streams.empty() ? config_.engine.stream : config_.streams.front();
    const std::string json = build_detect_json(result);
    /* 客户端内部按服务端 ai.subscribe 状态门控并节流，未订阅时返回 STATE。 */
    (void)zsig_client_send_detect(client_, stream.c_str(), json.c_str());
}

} // namespace zsmart::signaling
