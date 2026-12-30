#pragma once

#include <functional>
#include <string>

namespace zsmart::transport {

/** 设备端 P2P：桥接层 -> 信令客户端的上行发送能力。 */
struct P2PSender {
    /** 发送 offer SDP 给观看端（to 为其会话 id）。参数：stream, to, sdp */
    std::function<void(const std::string&, const std::string&, const std::string&)> offer;
    /** trickle 本地 ICE 候选。参数：stream, to, candidate */
    std::function<void(const std::string&, const std::string&, const std::string&)> candidate;
    /** 通知观看端 P2P 已关闭。参数：stream, to, reason */
    std::function<void(const std::string&, const std::string&, const std::string&)> closed;
};

/**
 * 按需推流桥：信令插件收到 stream.start / stream.stop 后，把启停请求交给
 * 具体媒体推流实现。当前实现是本地流媒体引擎桥接（LocalEnginePushBridge），
 * 后续若板端内置 WHIP 客户端，只需替换此接口实现，不改信令插件。
 *
 * P2P 能力（可选）：信令插件把 viewer 的 p2p.request/answer/candidate/stop
 * 转给桥，桥再调引擎；引擎产生的 offer/候选/关闭经 P2PSender 上行。
 * 默认实现为空，不支持 P2P 的桥不受影响。
 */
class IMediaPushBridge {
public:
    /** push_start 的异步结果回调：WHIP 真正就绪（ok=true）或失败（ok=false + error）。 */
    using PushStartedCallback =
        std::function<void(const std::string& stream, bool ok, const std::string& error)>;

    virtual ~IMediaPushBridge() = default;

    /** 请求启动某路流的推流（异步实现，调用方不阻塞；结果经 on_started 回传）。 */
    virtual void push_start(const std::string& stream, const std::string& whip_url,
                            const std::string& token, bool ai_detect,
                            PushStartedCallback on_started) = 0;

    /** 请求停止某路流的推流（reason: idle/shutdown 等）。 */
    virtual void push_stop(const std::string& stream, const std::string& reason) = 0;

    /** 请求停止全部推流会话（信令断开/重连等场景）；默认无操作，按需实现。 */
    virtual void push_stop_all(const std::string& reason) { (void)reason; }

    /** 进程退出清理：停止所有已启动的推流（应可重复调用）。 */
    virtual void shutdown() = 0;

    /* ── P2P（默认空实现） ─────────────────────────────────────────────── */
    virtual void p2p_set_sender(P2PSender sender) { (void)sender; }
    virtual void p2p_request(const std::string& stream, const std::string& peer)
    {
        (void)stream;
        (void)peer;
    }
    virtual void p2p_answer(const std::string& stream, const std::string& peer,
                            const std::string& sdp)
    {
        (void)stream;
        (void)peer;
        (void)sdp;
    }
    virtual void p2p_candidate(const std::string& stream, const std::string& peer,
                               const std::string& candidate)
    {
        (void)stream;
        (void)peer;
        (void)candidate;
    }
    virtual void p2p_stop(const std::string& stream, const std::string& peer)
    {
        (void)stream;
        (void)peer;
    }
};

} // namespace zsmart::transport
