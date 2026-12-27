#pragma once

#include "config/runtime_config.h"

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

namespace zsmart::system {

/**
 * 系统时间管理：时区切换 + SNTP 自动校时 + 手动校时。
 *
 * 板端进程以 root 运行；settimeofday 失败（无权限/容器环境）只记日志，
 * 不阻断其它功能。时区用 POSIX TZ 字符串（如 "CST-8"），经 TZ 环境变量
 * 生效，不依赖 /usr/share/zoneinfo（板端 rootfs 通常没有）。
 */
class TimeManager {
public:
    TimeManager() = default;
    ~TimeManager();
    TimeManager(const TimeManager&) = delete;
    TimeManager& operator=(const TimeManager&) = delete;

    /** 应用配置：时区立即生效，NTP 开关/周期立即生效并触发一次校时。 */
    void apply(const ipc_mini::config::TimeConfig& cfg);
    /** 启动后台校时线程（apply 之后调用一次）。 */
    void start();
    void stop();

    /** 手动校时（epoch 毫秒）。失败返回 false 并写 error。 */
    static bool set_epoch_ms(int64_t epoch_ms, std::string* error = nullptr);
    /** 单次 SNTP 查询。成功返回 true 并输出 Unix 时间（秒 + 微秒）。 */
    static bool sntp_query(const std::string& server, int timeout_ms,
                           int64_t* unix_sec, int64_t* usec);

private:
    void worker_loop();
    void sync_once();

    mutable std::mutex mu_;
    std::condition_variable cv_;
    ipc_mini::config::TimeConfig cfg_;
    bool wake_{false};
    bool stop_{false};
    bool started_{false};
    std::thread thread_;
};

} // namespace zsmart::system
