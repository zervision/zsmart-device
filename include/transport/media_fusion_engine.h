#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

namespace ipc_mini::media {
enum class Codec : uint8_t;
class MediaFrame;
} // namespace ipc_mini::media

struct zms_live_ingest;
struct zms_server;

namespace zsmart::transport {

/**
 * MediaFusionEngine —— 进程内嵌入的媒体引擎（zmedia-fusion / zms）。
 *
 * 设计意图：板端不再通过 RTP-PS 本地回路把流转交给一个独立的 zmedia-fusion
 * 进程，而是把 zmedia-fusion 作为**源码/库**同进程集成（都是我们自己的库）。
 * SoC 流水线经 MediaSource 出来的 ES 帧直接写入本引擎的入站（ingest），
 * 再由本引擎内置的 WHIP 客户端把同一路流推到云端。对第三方集成同理：
 * 我们导出进程内 C API（zms_*），别人可直接调用。
 *
 * 线程模型：
 *   - init()/shutdown() 在进程启动/退出阶段单线程调用；
 *   - feed_*() 在 MediaSource 回调线程调用（内部加锁保护 ingest 句柄）；
 *   - whip_*() 在信令工作线程调用。
 *
 * 生命周期：进程级单例，init() 幂等。
 */
class MediaFusionEngine {
public:
    struct Options {
        std::string config_ini;  // zms 配置（config.ini）；空则用内置默认配置
        std::string module_dir;  // 模块目录（webrtc/storage 等 .so）
        std::string app{"live"};
        std::string stream{"main"};
    };

    static MediaFusionEngine& instance();

    /** 创建并启动 zms 服务、加载模块、打开日志。幂等，成功返回 true。 */
    bool init(const Options& opts);

    bool ready() const noexcept { return ready_.load(); }

    /** 把一路 ES 帧写入入站（按 app/stream 惰性创建 publish ingest）。
     *  不指定流名时写入 Options 默认 app/stream（单流场景）；多流时显式传流名。 */
    void feed_video(const ipc_mini::media::MediaFrame& frame);
    void feed_audio(const ipc_mini::media::MediaFrame& frame);
    void feed_video(const std::string& app, const std::string& stream,
                    const ipc_mini::media::MediaFrame& frame);
    void feed_audio(const std::string& app, const std::string& stream,
                    const ipc_mini::media::MediaFrame& frame);

    /** 启动 WHIP 客户端：把本地 app/stream 推到 url。成功排队返回 true。 */
    bool whip_start(const std::string& url, const std::string& app,
                    const std::string& stream, const std::string& token);

    /** 运行期刷新 TURN 临时凭证（来自信令 turn.credentials）；未配置 TURN 时返回 false。
     *  只影响之后创建的 WHIP 会话。 */
    bool set_turn_credentials(const std::string& user, const std::string& pass);

    /** 停止匹配 app/stream 的 WHIP 客户端（异步，发往引擎 poller）。 */
    void whip_stop(const std::string& app, const std::string& stream);

    /**
     * 查询 created_ms 之后创建的、匹配 app/stream 的 WHIP 客户端状态：
     * -2 = 尚未出现，-1 = 失败，0..3 = 协商/ICE/DTLS/媒体就绪（media_started）。
     * 多个匹配取最新创建的一个；只在推流工作线程调用。
     */
    int whip_client_state(const std::string& app, const std::string& stream,
                          uint64_t created_after_ms) const;

    /** 停服并释放（对应 init，可重复调用）。 */
    void shutdown();

    /* ── 设备端 P2P（full ICE offerer 出流，经信令转发 SDP/候选） ───────── */
    struct P2PCallbacks {
        /** 参数：app, stream, peer, sdp */
        std::function<void(const std::string&, const std::string&, const std::string&,
                           const std::string&)>
            on_offer;
        /** 参数：app, stream, peer, sdp_frag（可含多行 a=candidate） */
        std::function<void(const std::string&, const std::string&, const std::string&,
                           const std::string&)>
            on_candidates;
        /** 参数：app, stream, peer, reason */
        std::function<void(const std::string&, const std::string&, const std::string&,
                           const std::string&)>
            on_closed;
    };

    /** 设置 P2P 事件回调（引擎线程触发，回调内不要阻塞）。 */
    void set_p2p_callbacks(P2PCallbacks cbs);

    /* ── 媒体反馈（PLI 关键帧请求）：引擎 poller 线程触发 ── */
    struct MediaCallbacks {
        /** 参数：app, stream */
        std::function<void(const std::string&, const std::string&)> on_keyframe_request;
    };
    void set_media_callbacks(MediaCallbacks cbs);
    bool p2p_open(const std::string& app, const std::string& stream, const std::string& peer);
    bool p2p_answer(const std::string& app, const std::string& stream, const std::string& peer,
                    const std::string& sdp);
    bool p2p_add_candidate(const std::string& app, const std::string& stream,
                           const std::string& peer, const std::string& candidate);
    void p2p_close(const std::string& app, const std::string& stream, const std::string& peer);

    const std::string& app() const noexcept { return opts_.app; }
    const std::string& stream() const noexcept { return opts_.stream; }

private:
    MediaFusionEngine() = default;
    ~MediaFusionEngine();
    MediaFusionEngine(const MediaFusionEngine&) = delete;
    MediaFusionEngine& operator=(const MediaFusionEngine&) = delete;

    zms_live_ingest* ensure_ingest(const std::string& app, const std::string& stream);
    void apply_p2p_cbs_locked();

    static void p2p_cb_offer(void* user, const char* app, const char* stream, const char* peer,
                             const char* sdp);
    static void p2p_cb_candidates(void* user, const char* app, const char* stream,
                                  const char* peer, const char* sdp_frag);
    static void p2p_cb_closed(void* user, const char* app, const char* stream, const char* peer,
                              const char* reason);
    static void media_cb_keyframe_request(void* user, const char* app, const char* stream);

    Options opts_;
    zms_server* server_{nullptr};
    std::thread run_thread_;

    mutable std::mutex mutex_;
    std::unordered_map<std::string, zms_live_ingest*> ingests_;  // "app/stream" -> ingest
    std::mutex p2p_mtx_;
    P2PCallbacks p2p_cbs_;
    std::mutex media_mtx_;
    MediaCallbacks media_cbs_;

    std::atomic<bool> ready_{false};
    std::atomic<bool> init_tried_{false};
};

} // namespace zsmart::transport
