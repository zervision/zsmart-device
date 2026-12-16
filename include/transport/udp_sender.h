#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace zsmart::transport {

/** 极简 UDP 发送器（POSIX socket），用于把 RTP 包发给 zmedia-fusion。 */
class UdpSender {
public:
    UdpSender() = default;
    ~UdpSender();

    UdpSender(const UdpSender&) = delete;
    UdpSender& operator=(const UdpSender&) = delete;

    bool open(const std::string& host, int port);
    void close();
    bool send(const uint8_t* data, size_t len);

    bool is_open() const { return fd_ >= 0; }

private:
    int fd_{-1};
    uint32_t addr_be_{0};
    uint16_t port_be_{0};
};

} // namespace zsmart::transport
