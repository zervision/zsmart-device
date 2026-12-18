#include "transport/media_fusion_bridge.h"

#include "transport/media_fusion_engine.h"

#include <zn/util/log.h>

#include <chrono>

namespace zsmart::transport {

MediaFusionBridge::MediaFusionBridge(std::string app, std::string stream,
                                     LocalFeedSwitch feed_switch,
                                     KeyframeRequest keyframe_request)
    : app_(std::move(app)), stream_(std::move(stream)), feed_switch_(std::move(feed_switch)),
      keyframe_request_(std::move(keyframe_request))
{
    worker_ = std::thread([this] { worker_loop(); });
}

MediaFusionBridge::~MediaFusionBridge() { shutdown(); }

void MediaFusionBridge::post(Task task)
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_.load()) {
            return;
        }
        queue_.push_back(std::move(task));
    }
    cv_.notify_all();
}

void MediaFusionBridge::push_start(const std::string& stream, const std::string& whip_url,
                                   const std::string& token, bool ai_detect)
{
    Task t;
    t.kind = Task::Kind::Start;
    t.stream = stream;
    t.whip_url = whip_url;
    t.token = token;
    t.ai_detect = ai_detect;
    post(std::move(t));
}

void MediaFusionBridge::push_stop(const std::string& stream, const std::string& reason)
{
    Task t;
    t.kind = Task::Kind::Stop;
    t.stream = stream;
    t.reason = reason;
    post(std::move(t));
}

void MediaFusionBridge::shutdown()
{
    if (shutdown_done_.exchange(true)) {
        return;
    }
    stopping_.store(true);
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

bool MediaFusionBridge::sleep_interruptible(int ms) const
{
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait_for(lock, std::chrono::milliseconds(ms),
                 [this] { return stopping_.load(); });
    return !stopping_.load();
}

void MediaFusionBridge::worker_loop()
{
    for (;;) {
        Task task;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this] { return stopping_.load() || !queue_.empty(); });
            if (!queue_.empty()) {
                task = std::move(queue_.front());
                queue_.pop_front();
            } else if (stopping_.load()) {
                break;
            } else {
                continue;
            }
        }
        if (task.kind == Task::Kind::Start) {
            do_start(task);
        } else {
            do_stop(task.stream);
        }
    }
    if (!active_stream_.empty()) {
        do_stop(active_stream_);
    }
}

void MediaFusionBridge::do_start(const Task& task)
{
    if (stopping_.load()) {
        return;
    }
    if (!active_stream_.empty()) {
        /* 只要收到 stream.start 就重新建立：云端重启/网络中断会把 WHIP 会话冲掉，
         * 而板端仍记着 active_stream_。这里若按「相同就跳过」会认为还活着而不重推，
         * 云端就一直没有源（WHEP 404）。所以先停旧喂流/旧 WHIP，再干净重启。 */
        do_stop(active_stream_);
        if (stopping_.load()) {
            return;
        }
    }

    zn_info("[zms-bridge] push_start stream=%s -> %s/%s whip=%s ai=%d", task.stream.c_str(),
            app_.c_str(), stream_.c_str(), task.whip_url.c_str(), task.ai_detect ? 1 : 0);

    /* 1. 激活喂流：MediaSource → 引擎入站。 */
    if (feed_switch_) {
        feed_switch_(true);
    }
    /* 2. 稍等激活时请求的 IDR 进入 gop_queue（编码器 ~30-70ms 出帧；WHIP 建链本身
     * 要 ~400ms，等 150ms 足够且不拖慢首屏）。 */
    if (!sleep_interruptible(150)) {
        do_stop(task.stream);
        return;
    }

    /* 3. 直接调引擎 WHIP 客户端推到云端。 */
    bool launched = false;
    for (int attempt = 1; attempt <= 8 && !stopping_.load(); ++attempt) {
        if (MediaFusionEngine::instance().whip_start(task.whip_url, app_, stream_, task.token)) {
            launched = true;
            break;
        }
        zn_warn("[zms-bridge] whip_start attempt=%d not accepted", attempt);
        if (!sleep_interruptible(400)) {
            do_stop(task.stream);
            return;
        }
    }
    if (!launched) {
        zn_warn("[zms-bridge] WHIP client failed to start stream=%s, rolling back",
                task.stream.c_str());
        do_stop(task.stream);
        return;
    }
    active_stream_ = task.stream;
    active_whip_url_ = task.whip_url;
    /* 4. WHIP 建链（HTTP answer + ICE + DTLS，约几百 ms）完成后立刻请求一个 IDR：
     * 激活时那个 IDR 通常早于会话的 mux 就绪，云端会一直等下一个关键帧才提交发布
     * ——这就是之前首屏要等 ~10s、出现蓝条的直接原因。 */
    if (keyframe_request_ && sleep_interruptible(600)) {
        keyframe_request_();
    }
}

void MediaFusionBridge::do_stop(const std::string& stream)
{
    zn_info("[zms-bridge] push_stop stream=%s (%s/%s)", stream.c_str(), app_.c_str(),
            stream_.c_str());

    /* 1. 停 WHIP 客户端。 */
    MediaFusionEngine::instance().whip_stop(app_, stream_);
    /* 2. 停喂流。 */
    if (feed_switch_) {
        feed_switch_(false);
    }

    active_stream_.clear();
    active_whip_url_.clear();
}

} // namespace zsmart::transport
