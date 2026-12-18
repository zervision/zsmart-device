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
    /* 引擎侧 P2P 事件（zms poller 线程）经 p2p_sender_ 上行业务；发送 API 线程安全。 */
    MediaFusionEngine::P2PCallbacks cbs;
    cbs.on_offer = [this](const std::string&, const std::string& stream, const std::string& peer,
                          const std::string& sdp) {
        P2PSender s;
        {
            std::lock_guard<std::mutex> lk(sender_mtx_);
            s = p2p_sender_;
        }
        zn_info("[zms-bridge] p2p offer peer=%s len=%zu", peer.c_str(), sdp.size());
        if (s.offer) {
            s.offer(stream, peer, sdp);
        }
    };
    cbs.on_candidates = [this](const std::string&, const std::string& stream,
                               const std::string& peer, const std::string& frag) {
        P2PSender s;
        {
            std::lock_guard<std::mutex> lk(sender_mtx_);
            s = p2p_sender_;
        }
        zn_info("[zms-bridge] p2p candidates peer=%s len=%zu", peer.c_str(), frag.size());
        if (s.candidate) {
            s.candidate(stream, peer, frag);
        }
    };
    cbs.on_closed = [this](const std::string&, const std::string& stream, const std::string& peer,
                           const std::string& reason) {
        P2PSender s;
        {
            std::lock_guard<std::mutex> lk(sender_mtx_);
            s = p2p_sender_;
        }
        zn_info("[zms-bridge] p2p closed peer=%s reason=%s", peer.c_str(), reason.c_str());
        if (s.closed) {
            s.closed(stream, peer, reason);
        }
    };
    MediaFusionEngine::instance().set_p2p_callbacks(std::move(cbs));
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

void MediaFusionBridge::p2p_set_sender(P2PSender sender)
{
    std::lock_guard<std::mutex> lk(sender_mtx_);
    p2p_sender_ = std::move(sender);
}

void MediaFusionBridge::p2p_request(const std::string& stream, const std::string& peer)
{
    Task t;
    t.kind = Task::Kind::P2PRequest;
    t.stream = stream;
    t.peer = peer;
    post(std::move(t));
}

void MediaFusionBridge::p2p_answer(const std::string& stream, const std::string& peer,
                                   const std::string& sdp)
{
    Task t;
    t.kind = Task::Kind::P2PAnswer;
    t.stream = stream;
    t.peer = peer;
    t.data = sdp;
    post(std::move(t));
}

void MediaFusionBridge::p2p_candidate(const std::string& stream, const std::string& peer,
                                      const std::string& candidate)
{
    Task t;
    t.kind = Task::Kind::P2PCandidate;
    t.stream = stream;
    t.peer = peer;
    t.data = candidate;
    post(std::move(t));
}

void MediaFusionBridge::p2p_stop(const std::string& stream, const std::string& peer)
{
    Task t;
    t.kind = Task::Kind::P2PStop;
    t.stream = stream;
    t.peer = peer;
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
        switch (task.kind) {
        case Task::Kind::Start:
            do_start(task);
            break;
        case Task::Kind::Stop:
            do_stop(task.stream);
            break;
        case Task::Kind::P2PRequest:
            do_p2p_request(task);
            break;
        case Task::Kind::P2PAnswer:
            do_p2p_answer(task);
            break;
        case Task::Kind::P2PCandidate:
            do_p2p_candidate(task);
            break;
        case Task::Kind::P2PStop:
            do_p2p_stop(task);
            break;
        }
    }
    if (!active_stream_.empty()) {
        do_stop(active_stream_);
    }
    for (const auto& peer : p2p_peers_) {
        MediaFusionEngine::instance().p2p_close(app_, stream_, peer);
    }
    p2p_peers_.clear();
}

void MediaFusionBridge::do_p2p_request(const Task& task)
{
    if (stopping_.load()) {
        return;
    }
    zn_info("[zms-bridge] p2p_request stream=%s peer=%s", task.stream.c_str(),
            task.peer.c_str());
    /* 确保本地喂流已激活；正常顺序下 stream.start 已先行一步。 */
    if (active_stream_.empty()) {
        if (feed_switch_) {
            feed_switch_(true);
        }
        if (keyframe_request_) {
            keyframe_request_();
        }
        if (!sleep_interruptible(150)) {
            return;
        }
    }
    if (keyframe_request_) {
        keyframe_request_();
    }
    if (!MediaFusionEngine::instance().p2p_open(app_, stream_, task.peer)) {
        zn_warn("[zms-bridge] p2p_open failed peer=%s", task.peer.c_str());
        P2PSender s;
        {
            std::lock_guard<std::mutex> lk(sender_mtx_);
            s = p2p_sender_;
        }
        if (s.closed) {
            s.closed(stream_, task.peer, "p2p open failed");
        }
        return;
    }
    p2p_peers_.insert(task.peer);
}

void MediaFusionBridge::do_p2p_answer(const Task& task)
{
    if (stopping_.load()) {
        return;
    }
    if (!MediaFusionEngine::instance().p2p_answer(app_, stream_, task.peer, task.data)) {
        zn_warn("[zms-bridge] p2p_answer failed peer=%s", task.peer.c_str());
        return;
    }
    zn_info("[zms-bridge] p2p_answer ok peer=%s sdp=%zu", task.peer.c_str(), task.data.size());
    /* ICE/DTLS 建链后请求一个 IDR，让 P2P 首屏不用等下一个 GOP。 */
    if (keyframe_request_ && sleep_interruptible(600)) {
        keyframe_request_();
    }
}

void MediaFusionBridge::do_p2p_candidate(const Task& task)
{
    if (stopping_.load()) {
        return;
    }
    if (!MediaFusionEngine::instance().p2p_add_candidate(app_, stream_, task.peer, task.data)) {
        zn_debug("[zms-bridge] p2p_candidate ignored peer=%s", task.peer.c_str());
    }
}

void MediaFusionBridge::do_p2p_stop(const Task& task)
{
    zn_info("[zms-bridge] p2p_stop peer=%s", task.peer.c_str());
    MediaFusionEngine::instance().p2p_close(app_, stream_, task.peer);
    p2p_peers_.erase(task.peer);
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
    pushing_.store(true);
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
    /* 2. 关闭该路所有 P2P 会话。 */
    for (const auto& peer : p2p_peers_) {
        MediaFusionEngine::instance().p2p_close(app_, stream_, peer);
    }
    p2p_peers_.clear();
    /* 3. 停喂流。 */
    if (feed_switch_) {
        feed_switch_(false);
    }

    active_stream_.clear();
    active_whip_url_.clear();
    pushing_.store(false);
}

} // namespace zsmart::transport
