#pragma once

#include "config/runtime_config.h"
#include "event/rules.h"

#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace ipc_mini::config {

/** 设备管线热应用结果（对应 core::DeviceApplyResult，避免本模块依赖 DevicePipeline 接口）。 */
struct DeviceApplyOutcome {
    bool ok{true};
    std::string error;
    std::vector<std::string> applied;
    std::vector<std::string> restarted;
    std::vector<std::string> need_restart;
};

/** 录制任务热应用结果（对应 record::RecordController::Result）。 */
struct RecordApplyOutcome {
    bool ok{true};
    std::string msg;
};

/**
 * 热应用协作者钩子：main 里接真实对象，单测里接 fake。
 * 回调为空表示该协作者不存在，行为与原来的空指针判断一致。
 */
struct ConfigApplyHooks {
    /** 设备侧字段（sensor / streams / audio）的分类应用；空 = 不分类（字段被忽略）。 */
    std::function<DeviceApplyOutcome(const RuntimeConfig&)> apply_device;
    /** 规则引擎更新；空 = 没有规则引擎（events 变更且非空 → need_restart）。 */
    std::function<void(const std::vector<zsmart::event::Rule>&)> update_rules;
    /** 录像任务热应用；须与 set_record_keep_active / set_feeder_active 同时提供才生效。 */
    std::function<RecordApplyOutcome(const RecordConfig&)> apply_record;
    std::function<void(bool)> set_record_keep_active;
    std::function<void(bool)> set_feeder_active;
    /** 当前是否有推流会话（关闭录制时决定是否保留喂流激活）；空 = 无推流。 */
    std::function<bool()> bridge_pushing;
    /** 系统时间（时区/NTP）热应用；空 = time.* 变更记为 need_restart。 */
    std::function<void(const TimeConfig&)> apply_time;
    /** 报警联动热应用；空 = alarm.* 变更记为 need_restart。 */
    std::function<void(const AlarmConfig&)> apply_alarm;
};

/**
 * 配置热应用：重新加载分层配置 → 设备管线/规则引擎/录像任务应用 → 汇总分类结果。
 *
 * 返回 JSON 字符串：
 *   {"ok":bool, "applied":[...], "restarted":[...], "need_restart":[...], "msg":"..."}
 * 每个变更字段必须归入三类之一，不能静默丢弃。apply() 串行执行（内部互斥）。
 */
class ConfigApplier {
public:
    ConfigApplier(std::string config_dir, std::string install_root,
                  std::string effective_json, ConfigApplyHooks hooks = {});

    std::string apply();

private:
    std::mutex mutex_;
    std::string config_dir_;
    std::string install_root_;
    std::string effective_json_;
    ConfigApplyHooks hooks_;
};

} // namespace ipc_mini::config
