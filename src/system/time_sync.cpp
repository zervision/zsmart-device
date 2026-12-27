/**
 * @file time_sync.cpp
 * @brief 时区切换 + SNTP 校时（UDP 123）+ 手动设置系统时间。
 */
#include "system/time_sync.h"

#include <zn/util/log.h>

#include <arpa/inet.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstring>
#include <ctime>

namespace zsmart::system {
namespace {

/* NTP 时间戳纪元 1900-01-01 与 Unix 纪元 1970-01-01 的秒差。 */
constexpr int64_t kNtpUnixOffset = 2208988800LL;
constexpr int kSntpPacketSize = 48;
constexpr int kSntpTimeoutMs = 3000;

} // namespace

TimeManager::~TimeManager()
{
    stop();
}

void TimeManager::apply(const ipc_mini::config::TimeConfig& cfg)
{
    setenv("TZ", cfg.timezone.c_str(), 1);
    tzset();
    {
        std::lock_guard<std::mutex> lock(mu_);
        cfg_ = cfg;
        wake_ = true;
    }
    cv_.notify_one();
    zn_info("[time] timezone=%s ntp=%d server=%s interval=%ds",
            cfg.timezone.c_str(), cfg.ntp_enable ? 1 : 0,
            cfg.ntp_server.c_str(), cfg.sync_interval_sec);
}

void TimeManager::start()
{
    std::lock_guard<std::mutex> lock(mu_);
    if (started_) {
        return;
    }
    started_ = true;
    stop_ = false;
    thread_ = std::thread(&TimeManager::worker_loop, this);
}

void TimeManager::stop()
{
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!started_) {
            return;
        }
        stop_ = true;
    }
    cv_.notify_one();
    if (thread_.joinable()) {
        thread_.join();
    }
    started_ = false;
}

void TimeManager::worker_loop()
{
    for (;;) {
        bool do_sync = false;
        bool ntp_enabled = false;
        {
            std::unique_lock<std::mutex> lock(mu_);
            if (stop_) {
                return;
            }
            const int interval =
                cfg_.sync_interval_sec > 0 ? cfg_.sync_interval_sec : 3600;
            const bool woken = cv_.wait_for(
                lock, std::chrono::seconds(interval),
                [this] { return stop_ || wake_; });
            if (stop_) {
                return;
            }
            ntp_enabled = cfg_.ntp_enable;
            if (woken) {
                wake_ = false;
                do_sync = ntp_enabled;
            } else {
                do_sync = ntp_enabled;
            }
        }
        if (do_sync) {
            sync_once();
        }
    }
}

void TimeManager::sync_once()
{
    std::string server;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!cfg_.ntp_enable) {
            return;
        }
        server = cfg_.ntp_server;
    }
    int64_t sec = 0;
    int64_t usec = 0;
    if (!sntp_query(server, kSntpTimeoutMs, &sec, &usec)) {
        zn_warn("[time] ntp sync failed server=%s", server.c_str());
        return;
    }
    struct timeval tv;
    tv.tv_sec = static_cast<time_t>(sec);
    tv.tv_usec = static_cast<suseconds_t>(usec);
    if (settimeofday(&tv, nullptr) != 0) {
        zn_warn("[time] settimeofday failed: %s", std::strerror(errno));
        return;
    }
    zn_info("[time] ntp synced server=%s", server.c_str());
}

bool TimeManager::set_epoch_ms(int64_t epoch_ms, std::string* error)
{
    if (epoch_ms <= 0) {
        if (error) {
            *error = "invalid time";
        }
        return false;
    }
    struct timeval tv;
    tv.tv_sec = static_cast<time_t>(epoch_ms / 1000);
    tv.tv_usec = static_cast<suseconds_t>((epoch_ms % 1000) * 1000);
    if (settimeofday(&tv, nullptr) != 0) {
        if (error) {
            *error = std::strerror(errno);
        }
        return false;
    }
    zn_info("[time] manual set ok");
    return true;
}

bool TimeManager::sntp_query(const std::string& server, int timeout_ms,
                             int64_t* unix_sec, int64_t* usec)
{
    if (server.empty() || !unix_sec || !usec) {
        return false;
    }
    struct addrinfo hints;
    std::memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    struct addrinfo* res = nullptr;
    if (getaddrinfo(server.c_str(), "123", &hints, &res) != 0 || !res) {
        return false;
    }

    bool ok = false;
    for (struct addrinfo* ai = res; ai && !ok; ai = ai->ai_next) {
        const int fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) {
            continue;
        }
        unsigned char req[kSntpPacketSize];
        std::memset(req, 0, sizeof(req));
        req[0] = 0x1B; /* LI=0, VN=3, Mode=3 (client) */
        const ssize_t sent = sendto(fd, req, sizeof(req), 0,
                                    ai->ai_addr, ai->ai_addrlen);
        if (sent != static_cast<ssize_t>(sizeof(req))) {
            close(fd);
            continue;
        }
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1, timeout_ms) > 0 && (pfd.revents & POLLIN)) {
            unsigned char resp[kSntpPacketSize];
            const ssize_t n = recv(fd, resp, sizeof(resp), 0);
            if (n >= kSntpPacketSize && resp[0] != 0) {
                const uint32_t ntp_sec = (static_cast<uint32_t>(resp[40]) << 24) |
                    (static_cast<uint32_t>(resp[41]) << 16) |
                    (static_cast<uint32_t>(resp[42]) << 8) |
                    static_cast<uint32_t>(resp[43]);
                const uint32_t ntp_frac = (static_cast<uint32_t>(resp[44]) << 24) |
                    (static_cast<uint32_t>(resp[45]) << 16) |
                    (static_cast<uint32_t>(resp[46]) << 8) |
                    static_cast<uint32_t>(resp[47]);
                if (ntp_sec > kNtpUnixOffset) {
                    *unix_sec = static_cast<int64_t>(ntp_sec) - kNtpUnixOffset;
                    *usec = (static_cast<int64_t>(ntp_frac) * 1000000LL) >> 32;
                    ok = true;
                }
            }
        }
        close(fd);
    }
    freeaddrinfo(res);
    return ok;
}

} // namespace zsmart::system
