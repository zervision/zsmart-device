#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>

namespace zsmart::transport {

/**
 * 把 PS 访问单元切成 RTP 包（GB28181：RTP 负载 = 原始 PS 字节）。
 * 每个 RTP 包 = 12 字节头 + PS 分片；一帧最后一包置 marker。
 */
class RtpPacketizer {
public:
    using SendFn = std::function<void(const uint8_t* data, size_t len)>;

    RtpPacketizer(uint32_t ssrc, uint8_t payload_type = 96,
                  size_t mtu_payload = 1400);

    void packetize(const uint8_t* ps, size_t size, uint32_t ts_90k,
                   const SendFn& send);

    uint16_t seq() const { return seq_; }

private:
    uint32_t ssrc_;
    uint8_t pt_;
    size_t mtu_;
    uint16_t seq_{0};
};

} // namespace zsmart::transport
