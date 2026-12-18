#pragma once

#include "transport/media_push_bridge.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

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

    MediaFusionBridge(std::string app, std::string stream, LocalFeedSwitch feed_switch,
                      KeyframeRequest keyframe_request = {});
    ~MediaFusionBridge() override;

    MediaFusionBridge(const MediaFusionBridge&) = delete;
    MediaFusionBridge& operator=(const MediaFusionBridge&) = delete;

    void push_start(const std::string& stream, const std::string& whip_url,
                    const std::string& token, bool ai_detect) override;
    void push_stop(const std::string& stream, const std::string& reason) override;
    void shutdown() override;

private:
    struct Task {
        enum class Kind { Start, Stop };
        Kind kind{Kind::Start};
        std::string stream;
        std::string whip_url;
        std::string token;
        std::string reason;
        bool ai_detect{false};
    };

    void worker_loop();
    void do_start(const Task& task);
    void do_stop(const std::string& stream);
    void post(Task task);
    bool sleep_interruptible(int ms) const;

    std::string app_;
    std::string stream_;  // 本地引擎 app/stream 名
    LocalFeedSwitch feed_switch_;
    KeyframeRequest keyframe_request_;

    std::thread worker_;
    mutable std::mutex mutex_;
    mutable std::condition_variable cv_;
    std::deque<Task> queue_;
    std::atomic<bool> stopping_{false};
    std::atomic<bool> shutdown_done_{false};

    /* 仅工作线程访问 */
    std::string active_stream_;
    std::string active_whip_url_;
};

} // namespace zsmart::transport
