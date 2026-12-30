#include "transport/media_fusion_bridge.h"

#include "transport/media_fusion_engine.h"

#include <zn/platform.h>
#include <zn/util/log.h>

#include <chrono>

namespace zsmart::transport {

MediaFusionBridge::MediaFusionBridge(std::string app, std::vector<StreamFeed> feeds)
    : app_(std::move(app)), feeds_(std::move(feeds)),
      default_stream_(feeds_.empty() ? "main" : feeds_.front().name)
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

const MediaFusionBridge::StreamFeed* MediaFusionBridge::find_feed(
    const std::string& stream) const
{
    for (const auto& f : feeds_) {
        if (f.name == stream) {
            return &f;
        }
    }
    return feeds_.empty() ? nullptr : &feeds_.front();
}

std::string MediaFusionBridge::local_stream(const std::string& stream) const
{
    const StreamFeed* f = find_feed(stream);
    return f ? f->name : default_stream_;
}

bool MediaFusionBridge::wait_first_frames(const StreamFeed* feed, int timeout_ms)
{
    if (!feed || !feed->has_frames) {
        return sleep_interruptible(150);
    }
    if (feed->keyframe_request) {
        feed->keyframe_request();
    }
    for (int waited = 0; waited <= timeout_ms; waited += 100) {
        if (stopping_.load()) {
            return false;
        }
        if (feed->has_frames()) {
            return true;
        }
        if (!sleep_interruptible(100)) {
            return false;
        }
        if (waited % 500 == 400 && feed->keyframe_request) {
            feed->keyframe_request();
        }
    }
    return feed->has_frames();
}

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
                                   const std::string& token, bool ai_detect,
                                   PushStartedCallback on_started)
{
    Task t;
    t.kind = Task::Kind::Start;
    t.stream = stream;
    t.whip_url = whip_url;
    t.token = token;
    t.ai_detect = ai_detect;
    t.on_started = std::move(on_started);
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

void MediaFusionBridge::push_stop_all(const std::string& reason)
{
    Task t;
    t.kind = Task::Kind::StopAll;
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
        case Task::Kind::StopAll:
            do_stop_all(task.reason);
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
    for (const auto& active : std::vector<std::string>(active_streams_.begin(),
                                                        active_streams_.end())) {
        do_stop(active);
    }
    for (const auto& entry : p2p_peers_) {
        for (const auto& peer : entry.second) {
            MediaFusionEngine::instance().p2p_close(app_, entry.first, peer);
        }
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
    const StreamFeed* feed = find_feed(task.stream);
    const std::string local = local_stream(task.stream);
    /* 确保本地喂流已激活；正常顺序下 stream.start 已先行一步。 */
    if (!active_streams_.count(local)) {
        if (feed && feed->feed_switch) {
            feed->feed_switch(true);
        }
        if (!wait_first_frames(feed, 2000)) {
            return;
        }
    }
    if (feed && feed->keyframe_request) {
        feed->keyframe_request();
    }
    if (!MediaFusionEngine::instance().p2p_open(app_, local, task.peer)) {
        zn_warn("[zms-bridge] p2p_open failed stream=%s peer=%s", local.c_str(),
                task.peer.c_str());
        P2PSender s;
        {
            std::lock_guard<std::mutex> lk(sender_mtx_);
            s = p2p_sender_;
        }
        if (s.closed) {
            s.closed(local, task.peer, "p2p open failed");
        }
        return;
    }
    p2p_peers_[local].insert(task.peer);
}

void MediaFusionBridge::do_p2p_answer(const Task& task)
{
    if (stopping_.load()) {
        return;
    }
    const std::string local = local_stream(task.stream);
    if (!MediaFusionEngine::instance().p2p_answer(app_, local, task.peer, task.data)) {
        zn_warn("[zms-bridge] p2p_answer failed stream=%s peer=%s", local.c_str(),
                task.peer.c_str());
        return;
    }
    zn_info("[zms-bridge] p2p_answer ok stream=%s peer=%s sdp=%zu", local.c_str(),
            task.peer.c_str(), task.data.size());
    /* ICE/DTLS 建链后请求一个 IDR，让 P2P 首屏不用等下一个 GOP。
     * 不在这里阻塞 worker：IDR 立即请求，帧会留在 GOP 缓存里等 DTLS 就绪后发送。 */
    const StreamFeed* feed = find_feed(task.stream);
    if (feed && feed->keyframe_request) {
        feed->keyframe_request();
    }
}

void MediaFusionBridge::do_p2p_candidate(const Task& task)
{
    if (stopping_.load()) {
        return;
    }
    if (!MediaFusionEngine::instance().p2p_add_candidate(app_, local_stream(task.stream),
                                                         task.peer, task.data)) {
        zn_debug("[zms-bridge] p2p_candidate ignored peer=%s", task.peer.c_str());
    }
}

void MediaFusionBridge::do_p2p_stop(const Task& task)
{
    const std::string local = local_stream(task.stream);
    zn_info("[zms-bridge] p2p_stop stream=%s peer=%s", local.c_str(), task.peer.c_str());
    MediaFusionEngine::instance().p2p_close(app_, local, task.peer);
    auto it = p2p_peers_.find(local);
    if (it != p2p_peers_.end()) {
        it->second.erase(task.peer);
    }
}

bool MediaFusionBridge::wait_whip_connected(const Task& task, uint64_t created_after_ms,
                                            int timeout_ms)
{
    const std::string local = local_stream(task.stream);
    for (int waited = 0; waited <= timeout_ms; waited += 100) {
        if (stopping_.load()) {
            return false;
        }
        const int st = MediaFusionEngine::instance().whip_client_state(app_, local,
                                                                       created_after_ms);
        if (st >= 3) {
            return true;
        }
        if (st == -1) {
            zn_warn("[zms-bridge] whip client failed stream=%s", local.c_str());
            return false;
        }
        if (!sleep_interruptible(100)) {
            return false;
        }
    }
    zn_warn("[zms-bridge] whip connect timeout stream=%s waited=%dms", local.c_str(), timeout_ms);
    return false;
}

void MediaFusionBridge::notify_started(const Task& task, bool ok, const std::string& error)
{
    if (task.on_started) {
        task.on_started(task.stream, ok, error);
    }
}

void MediaFusionBridge::do_start(const Task& task)
{
    if (stopping_.load()) {
        return;
    }
    const StreamFeed* feed = find_feed(task.stream);
    const std::string local = local_stream(task.stream);
    if (active_streams_.count(local)) {
        /* 只要收到 stream.start 就重新建立：云端重启/网络中断会把 WHIP 会话冲掉，
         * 而板端仍记着在推。这里若按「相同就跳过」会认为还活着而不重推，
         * 云端就一直没有源（WHEP 404）。所以先停旧喂流/旧 WHIP，再干净重启。 */
        do_stop(local);
        if (stopping_.load()) {
            return;
        }
    }

    zn_info("[zms-bridge] push_start stream=%s -> %s/%s whip=%s ai=%d", task.stream.c_str(),
            app_.c_str(), local.c_str(), task.whip_url.c_str(), task.ai_detect ? 1 : 0);

    /* 1. 激活喂流：MediaSource → 引擎入站。 */
    if (feed && feed->feed_switch) {
        feed->feed_switch(true);
    }
    /* 2. 等本次激活后的首帧/IDR 进入引擎入站（按需流要先拉起编码通道，可能超
     * 150ms；源未创建就起 WHIP 会失败且云端一直等下不了发）。 */
    if (!wait_first_frames(feed, 2500)) {
        notify_started(task, false, "source not ready");
        do_stop(task.stream);
        return;
    }

    /* 3. 直接调引擎 WHIP 客户端推到云端。 */
    const uint64_t launched_ms = zn_monotonic_ms();
    bool launched = false;
    for (int attempt = 1; attempt <= 8 && !stopping_.load(); ++attempt) {
        if (MediaFusionEngine::instance().whip_start(task.whip_url, app_, local, task.token)) {
            launched = true;
            break;
        }
        zn_warn("[zms-bridge] whip_start attempt=%d not accepted", attempt);
        if (!sleep_interruptible(400)) {
            notify_started(task, false, "cancelled");
            do_stop(task.stream);
            return;
        }
    }
    if (!launched) {
        zn_warn("[zms-bridge] WHIP client failed to start stream=%s, rolling back",
                task.stream.c_str());
        notify_started(task, false, "whip_start rejected");
        do_stop(task.stream);
        return;
    }
    /* 等 WHIP 真正建好（HTTP answer + ICE + DTLS，state>=3）再回 stream.started：
     * 否则 zsignal 立刻回 ok=1，云端马上切 pushing，观看端在源还没上线时就发
     * WHEP（404）/P2P（connect timeout），冷启动被重试风暴拖到几十秒。 */
    if (!wait_whip_connected(task, launched_ms, 12000)) {
        notify_started(task, false, "whip connect timeout");
        do_stop(task.stream);
        return;
    }
    active_streams_.insert(local);
    pushing_.store(true);
    /* 4. 请求一个 IDR 后立即回报 ready（state>=3 说明 WHIP 首帧已发出）：
     * 观看端拿到 pushing 后会马上发 P2P 请求，worker 不能再 sleep 阻塞该任务。 */
    if (feed && feed->keyframe_request) {
        feed->keyframe_request();
    }
    notify_started(task, true, "");
}

void MediaFusionBridge::do_stop_all(const std::string& reason)
{
    /* 信令断开后云端会话已失效：停掉所有 WHIP 会话并释放喂流，避免残留推流
     * 客户端占内存/空转；P2P 对端也一并关闭。 */
    std::set<std::string> locals(active_streams_);
    for (const auto& entry : p2p_peers_) {
        locals.insert(entry.first);
    }
    for (const auto& local : locals) {
        zn_info("[zms-bridge] push_stop_all stream=%s reason=%s", local.c_str(), reason.c_str());
        do_stop(local);
    }
}

void MediaFusionBridge::do_stop(const std::string& stream)
{
    const std::string local = local_stream(stream);
    zn_info("[zms-bridge] push_stop stream=%s (%s/%s)", stream.c_str(), app_.c_str(),
            local.c_str());

    /* 1. 停 WHIP 客户端。 */
    MediaFusionEngine::instance().whip_stop(app_, local);
    /* 2. 关闭该路所有 P2P 会话。 */
    auto it = p2p_peers_.find(local);
    if (it != p2p_peers_.end()) {
        for (const auto& peer : it->second) {
            MediaFusionEngine::instance().p2p_close(app_, local, peer);
        }
        p2p_peers_.erase(it);
    }
    /* 3. 停喂流。 */
    const StreamFeed* feed = find_feed(stream);
    if (feed && feed->feed_switch) {
        feed->feed_switch(false);
    }

    active_streams_.erase(local);
    pushing_.store(!active_streams_.empty());
}

} // namespace zsmart::transport
