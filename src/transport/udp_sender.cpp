#include "transport/udp_sender.h"

#include <zn/util/log.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstring>

namespace zsmart::transport {

UdpSender::~UdpSender()
{
    close();
}

bool UdpSender::open(const std::string& host, int port)
{
    close();
    if (host.empty() || port <= 0 || port > 65535) {
        return false;
    }
    struct in_addr a4 {};
    if (::inet_pton(AF_INET, host.c_str(), &a4) != 1) {
        zn_error("[udp] invalid host: %s", host.c_str());
        return false;
    }
    fd_ = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd_ < 0) {
        zn_error("[udp] socket() failed");
        return false;
    }
    addr_be_ = a4.s_addr;
    port_be_ = htons(static_cast<uint16_t>(port));
    zn_info("[udp] opened -> %s:%d", host.c_str(), port);
    return true;
}

void UdpSender::close()
{
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

bool UdpSender::send(const uint8_t* data, size_t len)
{
    if (fd_ < 0 || !data || len == 0) {
        return false;
    }
    struct sockaddr_in dst {};
    dst.sin_family = AF_INET;
    dst.sin_addr.s_addr = addr_be_;
    dst.sin_port = port_be_;
    const ssize_t n = ::sendto(fd_, data, len, 0,
                               reinterpret_cast<struct sockaddr*>(&dst),
                               sizeof(dst));
    return n == static_cast<ssize_t>(len);
}

} // namespace zsmart::transport
