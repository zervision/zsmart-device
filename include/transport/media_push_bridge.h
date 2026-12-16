#pragma once

#include <string>

namespace zsmart::transport {

/**
 * 按需推流桥：信令插件收到 stream.start / stream.stop 后，把启停请求交给
 * 具体媒体推流实现。当前实现是本地流媒体引擎桥接（LocalEnginePushBridge），
 * 后续若板端内置 WHIP 客户端，只需替换此接口实现，不改信令插件。
 */
class IMediaPushBridge {
public:
    virtual ~IMediaPushBridge() = default;

    /** 请求启动某路流的推流（异步实现，调用方不阻塞）。 */
    virtual void push_start(const std::string& stream, const std::string& whip_url,
                            const std::string& token, bool ai_detect) = 0;

    /** 请求停止某路流的推流（reason: idle/shutdown 等）。 */
    virtual void push_stop(const std::string& stream, const std::string& reason) = 0;

    /** 进程退出清理：停止所有已启动的推流（应可重复调用）。 */
    virtual void shutdown() = 0;
};

} // namespace zsmart::transport
