/**
 * @file config_apply.cpp
 * @brief 配置热应用：重新加载 → 分类应用 → 汇总 applied/restarted/need_restart。
 *
 * 从 main.cpp 的 ConfigApplyState 原样抽出，便于 host 单测；分类规则是
 * zdevice/01-配置体系.md 契约的一部分，改这里必须同步文档与测试。
 */
#include "config/config_apply.h"

#include <json/json.h>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace ipc_mini::config {
namespace {

bool json_value_equal(const Json::Value& a, const Json::Value& b)
{
    if (a.isBool() || b.isBool()) {
        return a.isBool() && b.isBool() && a.asBool() == b.asBool();
    }
    if (a.isNumeric() && b.isNumeric()) {
        return a.asDouble() == b.asDouble();
    }
    if (a.isString() && b.isString()) {
        return a.asString() == b.asString();
    }
    if (a.isNull() && b.isNull()) {
        return true;
    }
    return a.toStyledString() == b.toStyledString();
}

/** 比较两份生效配置 JSON，收集叶子路径差异（数组/对象整体视为叶子）。 */
void json_diff(const Json::Value& a, const Json::Value& b,
               const std::string& prefix, std::vector<std::string>& out)
{
    if (a.isObject() && b.isObject()) {
        Json::Value::Members names = a.getMemberNames();
        for (const auto& m : b.getMemberNames()) {
            if (std::find(names.begin(), names.end(), m) == names.end()) {
                names.push_back(m);
            }
        }
        for (const auto& m : names) {
            const std::string path = prefix.empty() ? m : prefix + "." + m;
            json_diff(a[m], b[m], path, out);
        }
        return;
    }
    if (!json_value_equal(a, b)) {
        out.push_back(prefix);
    }
}

} // namespace

ConfigApplier::ConfigApplier(std::string config_dir, std::string install_root,
                             std::string effective_json, ConfigApplyHooks hooks)
    : config_dir_(std::move(config_dir)),
      install_root_(std::move(install_root)),
      effective_json_(std::move(effective_json)),
      hooks_(std::move(hooks))
{
}

std::string ConfigApplier::apply()
{
    std::lock_guard<std::mutex> lock(mutex_);
    Json::Value out(Json::objectValue);
    out["ok"] = true;
    out["applied"] = Json::Value(Json::arrayValue);
    out["restarted"] = Json::Value(Json::arrayValue);
    out["need_restart"] = Json::Value(Json::arrayValue);
    auto push_all = [&out](const char* key, const std::vector<std::string>& values) {
        for (const auto& v : values) {
            out[key].append(v);
        }
    };

    RuntimeConfig next;
    ConfigDiagnostics diag;
    std::string err;
    if (!load_runtime_config(config_dir_, next, err, &diag)) {
        out["ok"] = false;
        out["msg"] = err;
        Json::FastWriter writer;
        return writer.write(out);
    }
    resolve_runtime_paths(next, install_root_);

    if (hooks_.apply_device) {
        const DeviceApplyOutcome r = hooks_.apply_device(next);
        if (!r.ok) {
            out["ok"] = false;
            out["msg"] = r.error;
        }
        push_all("applied", r.applied);
        push_all("restarted", r.restarted);
        push_all("need_restart", r.need_restart);
    }

    /* 非设备字段：与上次生效配置做叶子路径 diff。 */
    Json::Value old_root, new_root;
    Json::Reader old_reader, new_reader;
    const bool have_old = old_reader.parse(effective_json_, old_root, false);
    new_reader.parse(diag.effective_json, new_root, false);
    std::vector<std::string> changed;
    if (have_old) {
        json_diff(old_root, new_root, "", changed);
    }
    std::vector<std::string> record_hot_fields;
    std::vector<std::string> record_restart_fields;
    std::vector<std::string> time_fields;
    std::vector<std::string> items_applied;
    for (const auto& path : changed) {
        if (path == "events") {
            if (hooks_.update_rules) {
                hooks_.update_rules(next.events);
                out["applied"].append("events");
            } else if (!next.events.empty()) {
                out["need_restart"].append("events");
            }
            continue;
        }
        /* 录像：任务开关/流/格式走本地存储 API 热生效；目录/分片/保留/容量是
         * storage 模块初始化项（下次启动由 runtime_zms.ini 生成生效）。 */
        if (path.rfind("record.", 0) == 0) {
            const std::string key = path.substr(7);
            if (key == "enable" || key == "stream" || key == "format") {
                record_hot_fields.push_back(path);
            } else if (key == "directory" || key == "segment_sec" ||
                       key == "retain_sec" || key == "max_bytes_mb") {
                record_restart_fields.push_back(path);
            }
            /* record.audio 跟随 audio.enable；upload_* 暂未实现。 */
            continue;
        }
        /* 设备字段已由 apply_device 分类。 */
        if (path.rfind("sensor.", 0) == 0 || path.rfind("streams.", 0) == 0 ||
            path.rfind("audio.", 0) == 0 || path.rfind("image.", 0) == 0) {
            continue;
        }
        /* 设备信息（管理台展示用，无运行期副作用）。 */
        if (path.rfind("device.", 0) == 0) {
            out["applied"].append(path);
            continue;
        }
        /* 系统时间：时区立即生效 + 触发 NTP 校时。 */
        if (path.rfind("time.", 0) == 0) {
            if (hooks_.apply_time) {
                time_fields.push_back(path);
            } else {
                out["need_restart"].append(path);
            }
            continue;
        }
        /* 报警联动。 */
        if (path.rfind("alarm.", 0) == 0) {
            if (hooks_.apply_alarm) {
                items_applied.push_back(path);
            } else {
                out["need_restart"].append(path);
            }
            continue;
        }
        /* 派生字段，不是独立配置项。 */
        if (path == "video_codec" || path == "audio_codec") {
            continue;
        }
        out["need_restart"].append(path);
    }
    for (const auto& f : record_restart_fields) {
        out["need_restart"].append(f);
    }
    for (const auto& f : items_applied) {
        out["applied"].append(f);
    }
    if (!time_fields.empty() && hooks_.apply_time) {
        hooks_.apply_time(next.time);
        for (const auto& f : time_fields) {
            out["applied"].append(f);
        }
    }
    if (!items_applied.empty() && hooks_.apply_alarm) {
        hooks_.apply_alarm(next.alarm);
    }
    if (!record_hot_fields.empty()) {
        if (hooks_.apply_record && hooks_.set_record_keep_active && hooks_.set_feeder_active) {
            hooks_.set_record_keep_active(next.record.enable);
            if (next.record.enable) {
                hooks_.set_feeder_active(true);
            } else if (!hooks_.bridge_pushing || !hooks_.bridge_pushing()) {
                hooks_.set_feeder_active(false);
            }
            const RecordApplyOutcome rec = hooks_.apply_record(next.record);
            if (rec.ok) {
                for (const auto& f : record_hot_fields) {
                    out["applied"].append(f);
                }
            } else {
                out["ok"] = false;
                out["msg"] = rec.msg;
                for (const auto& f : record_hot_fields) {
                    out["need_restart"].append(f);
                }
            }
        } else {
            /* 没有录制协作者：不能静默丢弃，记为需重启。 */
            for (const auto& f : record_hot_fields) {
                out["need_restart"].append(f);
            }
        }
    }
    effective_json_ = diag.effective_json;

    Json::FastWriter writer;
    return writer.write(out);
}

} // namespace ipc_mini::config
