#pragma once

#include "transport/media_push_bridge.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace zsmart::transport {

/**
 * MediaFusionBridge —— 进程内媒体引擎的按需推流桥。
 *
 * 替代 LocalEnginePushBridge（旧实现通过 HTTP 控制一个独立 zmedia-fusion 进程，
 * 并依赖 RTP-PS 本地回路把流转交过去）。现在引擎同进程：
 *   stream.start 到达时：
 *     1. 激活 feeder 插件 → 订阅 MediaSource，把 ES 帧直接喂进引擎入站；
 *     2. 稍候（等关键帧）后，直接调引擎 WHIP 客户端把 app/stream 推到 whip_url。
 *   stream.stop 到达时反向：停 WHIP 客户端、停喂流。
 *
 * 所有等待与引擎调用都在独立工作线程，不阻塞 zsignal poller 回调。
 */
class MediaFusionBridge final : public IMediaPushBridge {
public:
    using LocalFeedSwitch = std::function<void(bool active)>;
    using KeyframeRequest = std::function<void()>;

    /** 一路可推的本地流：流名（main/sub）+ 启停本地喂流 + 请求关键帧。 */
    struct StreamFeed {
        std::string name;
        LocalFeedSwitch feed_switch;
        KeyframeRequest keyframe_request;
        /** 激活后是否已收到编码帧（按需流需要等源就绪再起 WHIP）。 */
        std::function<bool()> has_frames;
    };

    MediaFusionBridge(std::string app, std::vector<StreamFeed> feeds);
    ~MediaFusionBridge() override;

    MediaFusionBridge(const MediaFusionBridge&) = delete;
    MediaFusionBridge& operator=(const MediaFusionBridge&) = delete;

    void push_start(const std::string& stream, const std::string& whip_url,
                    const std::string& token, bool ai_detect,
                    PushStartedCallback on_started) override;
    void push_stop(const std::string& stream, const std::string& reason) override;
    void push_stop_all(const std::string& reason) override;
    void shutdown() override;

    void p2p_set_sender(P2PSender sender) override;
    void p2p_request(const std::string& stream, const std::string& peer) override;
    void p2p_answer(const std::string& stream, const std::string& peer,
                    const std::string& sdp) override;
    void p2p_candidate(const std::string& stream, const std::string& peer,
                       const std::string& candidate) override;
    void p2p_stop(const std::string& stream, const std::string& peer) override;

    /** 是否有活跃的云端推流会话（WHIP 已建立）。 */
    bool pushing() const noexcept { return pushing_.load(); }

private:
    struct Task {
        enum class Kind { Start, Stop, StopAll, P2PRequest, P2PAnswer, P2PCandidate, P2PStop };
        Kind kind{Kind::Start};
        std::string stream;
        std::string whip_url;
        std::string token;
        std::string reason;
        bool ai_detect{false};
        std::string peer;
        std::string data;  // answer SDP / candidate / reason
        PushStartedCallback on_started;  // Start：WHIP 就绪/失败后回调
    };

    void worker_loop();
    void do_start(const Task& task);
    void do_stop(const std::string& stream);
    void do_stop_all(const std::string& reason);
    void do_p2p_request(const Task& task);
    void do_p2p_answer(const Task& task);
    void do_p2p_candidate(const Task& task);
    void do_p2p_stop(const Task& task);
    void post(Task task);
    bool sleep_interruptible(int ms) const;
    /** 信令流名 → 本地喂流配置；未登记的流名回退到第一路（兼容单流配置）。 */
    const StreamFeed* find_feed(const std::string& stream) const;
    std::string local_stream(const std::string& stream) const;
    /** 激活喂流后等待首帧（最多 timeout_ms），期间按需重复请求关键帧。 */
    bool wait_first_frames(const StreamFeed* feed, int timeout_ms);
    /** 等待本次启动的 WHIP 客户端媒体就绪（state>=3）；返回 true=就绪，false=失败/超时。 */
    bool wait_whip_connected(const Task& task, uint64_t created_after_ms, int timeout_ms);
    void notify_started(const Task& task, bool ok, const std::string& error);

    std::string app_;
    std::vector<StreamFeed> feeds_;
    std::string default_stream_;

    std::thread worker_;
    mutable std::mutex mutex_;
    mutable std::condition_variable cv_;
    std::deque<Task> queue_;
    std::atomic<bool> stopping_{false};
    std::atomic<bool> shutdown_done_{false};
    std::atomic<bool> pushing_{false};

    /* 仅工作线程访问 */
    std::set<std::string> active_streams_;                    // 正在推的本地流名集合
    std::map<std::string, std::set<std::string>> p2p_peers_;  // 本地流名 -> 对端集合

    std::mutex sender_mtx_;
    P2PSender p2p_sender_;  // 由信令插件注入，供引擎回调上行 offer/候选/关闭
};

} // namespace zsmart::transport
