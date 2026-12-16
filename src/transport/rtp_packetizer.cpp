#include "transport/rtp_packetizer.h"

#include <cstring>

namespace zsmart::transport {

RtpPacketizer::RtpPacketizer(uint32_t ssrc, uint8_t payload_type,
                             size_t mtu_payload)
    : ssrc_(ssrc), pt_(payload_type), mtu_(mtu_payload ? mtu_payload : 1400)
{
}

void RtpPacketizer::packetize(const uint8_t* ps, size_t size, uint32_t ts_90k,
                              const SendFn& send)
{
    if (!ps || size == 0 || !send) {
        return;
    }
    uint8_t pkt[12 + 1500];
    size_t off = 0;
    while (off < size) {
        size_t chunk = size - off;
        if (chunk > mtu_) {
            chunk = mtu_;
        }
        const bool last = (off + chunk >= size);

        pkt[0] = 0x80; /* V=2 */
        pkt[1] = static_cast<uint8_t>((last ? 0x80 : 0x00) | (pt_ & 0x7F));
        pkt[2] = static_cast<uint8_t>((seq_ >> 8) & 0xFF);
        pkt[3] = static_cast<uint8_t>(seq_ & 0xFF);
        pkt[4] = static_cast<uint8_t>((ts_90k >> 24) & 0xFF);
        pkt[5] = static_cast<uint8_t>((ts_90k >> 16) & 0xFF);
        pkt[6] = static_cast<uint8_t>((ts_90k >> 8) & 0xFF);
        pkt[7] = static_cast<uint8_t>(ts_90k & 0xFF);
        pkt[8] = static_cast<uint8_t>((ssrc_ >> 24) & 0xFF);
        pkt[9] = static_cast<uint8_t>((ssrc_ >> 16) & 0xFF);
        pkt[10] = static_cast<uint8_t>((ssrc_ >> 8) & 0xFF);
        pkt[11] = static_cast<uint8_t>(ssrc_ & 0xFF);

        std::memcpy(pkt + 12, ps + off, chunk);
        send(pkt, 12 + chunk);

        ++seq_;
        off += chunk;
    }
}

} // namespace zsmart::transport
