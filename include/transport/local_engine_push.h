#pragma once

#include "config/runtime_config.h"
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
 * LocalEnginePushBridge —— 板端媒体引擎（本地 zmedia-fusion 进程）桥接。
 *
 * stream.start 到达时：
 *   1. 调本地引擎 /index/api/rtp/open 打开本地 RTP-PS 收流端口；
 *   2. 激活 RtpPushPlugin 把板端编码帧推到本地引擎；
 *   3. 等本地媒体源上线后调 /index/api/webrtc/client_start 启动 WHIP 推流
 *      （引擎把本地流推到云端 whip_url）。
 * stream.stop 到达时反向执行：client_stop、停 RTP、rtp/close。
 *
 * 所有 HTTP 调用与等待都在独立工作线程，不阻塞 zsignal poller 回调。
 */
class LocalEnginePushBridge final : public IMediaPushBridge {
public:
    using LocalPushSwitch = std::function<void(bool active)>;

    LocalEnginePushBridge(ipc_mini::config::SignalingEngineConfig engine,
                          LocalPushSwitch local_push);
    ~LocalEnginePushBridge() override;

    LocalEnginePushBridge(const LocalEnginePushBridge&) = delete;
    LocalEnginePushBridge& operator=(const LocalEnginePushBridge&) = delete;

    void push_start(const std::string& stream, const std::string& whip_url,
                    const std::string& token, bool ai_detect,
                    PushStartedCallback on_started) override;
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
        PushStartedCallback on_started;
    };

    void worker_loop();
    void do_start(const Task& task);
    void do_stop(const std::string& stream);
    void post(Task task);
    bool sleep_interruptible(int ms) const;

    ipc_mini::config::SignalingEngineConfig engine_;
    LocalPushSwitch local_push_;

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
