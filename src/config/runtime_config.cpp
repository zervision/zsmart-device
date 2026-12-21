/**
 * @file runtime_config.cpp
 * @brief 配置加载编排：分层读取（advanced → profile → config → overrides）→
 *        归一化 → 校验；以及路径解析与诊断格式化。
 *
 * 各阶段实现分文件：
 *   config_json.cpp       JSONC/字段取值底层
 *   config_parse.cpp      段解析、深合并、JSON → RuntimeConfig
 *   config_normalize.cpp  归一化与未知键/占位值告警
 *   config_validate.cpp   语义校验
 *   config_legacy.cpp     旧版多文件配置回退
 */
#include "config/runtime_config.h"
#include "config/config_internal.h"

#include <json/json.h>

#include <cstdio>
#include <string>
#include <vector>

namespace ipc_mini::config {

namespace {

using namespace detail;

/* ── 分层加载 ──────────────────────────────────────────────────────────── */

bool load_layered_json(const std::string& directory,
                       const std::string& entry_path, RuntimeConfig& config,
                       ConfigDiagnostics* diagnostics, std::string& error)
{
    Json::Value entry;
    if (!read_json(entry_path, entry, error)) {
        return false;
    }
    if (!entry.isObject()) {
        const auto slash = entry_path.find_last_of('/');
        const std::string name = slash == std::string::npos
            ? entry_path : entry_path.substr(slash + 1);
        error = name + ": root must be an object";
        return false;
    }

    ConfigDiagnostics local_diag;
    ConfigDiagnostics& diag = diagnostics ? *diagnostics : local_diag;
    Json::Value root(Json::objectValue);

    auto load_layer = [&](const std::string& path, const std::string& layer) -> bool {
        Json::Value layer_json;
        if (!read_json(path, layer_json, error)) {
            return false;
        }
        if (!layer_json.isObject()) {
            error = path + ": root must be an object";
            return false;
        }
        merge_json(root, layer_json, "", layer, diag.sources);
        diag.files.push_back(path);
        return true;
    };

    /* 1) 场景名：只允许 [a-z0-9_-]，防止路径穿越 */
    std::string profile_name;
    if (entry.isMember("profile")) {
        if (!entry["profile"].isString()) {
            error = "profile must be a string";
            return false;
        }
        profile_name = entry["profile"].asString();
        for (char c : profile_name) {
            const bool ok = (c >= 'a' && c <= 'z') ||
                (c >= '0' && c <= '9') || c == '_' || c == '-';
            if (!ok) {
                error = "profile 名称只允许 [a-z0-9_-]: \"" + profile_name + "\"";
                return false;
            }
        }
    }

    /* 2) 加载顺序：advanced（全局默认）→ profile（场景）→ 入口 → overrides */
    const std::string advanced = path_join(directory, "advanced.json");
    if (file_is_regular(advanced) &&
        !load_layer(advanced, "advanced")) {
        return false;
    }
    if (!profile_name.empty()) {
        const std::string profile_path =
            directory + "/profiles/" + profile_name + ".json";
        if (!file_is_regular(profile_path)) {
            error = "profile \"" + profile_name + "\" 不存在: " + profile_path;
            return false;
        }
        if (!load_layer(profile_path, "profile:" + profile_name)) {
            return false;
        }
    }
    merge_json(root, entry, "", "config", diag.sources);
    diag.files.push_back(entry_path);

    const std::string overrides = path_join(directory, "runtime_overrides.json");
    if (file_is_regular(overrides) &&
        !load_layer(overrides, "runtime_overrides")) {
        return false;
    }

    /* 3) 归一化 + 告警 + 解析 + 校验 */
    if (!normalize_config(root, diag.warnings, error)) {
        return false;
    }
    collect_unknown_keys(root, "", diag.sources, diag.warnings);
    collect_placeholder_warnings(root, "", diag.warnings);
    if (!parse_merged_config(root, config, diag.warnings, error)) {
        return false;
    }

    Json::StyledWriter writer;
    diag.effective_json = writer.write(root);
    return true;
}

} // namespace

bool load_runtime_config(const std::string& directory,
                         RuntimeConfig& config, std::string& error,
                         ConfigDiagnostics* diagnostics)
{
    const std::string unified = path_join(directory, "config.json");
    if (file_is_regular(unified)) {
        return load_layered_json(directory, unified, config, diagnostics,
                                 error);
    }
    const std::string legacy_vi = path_join(directory, "vi.json");
    if (!file_is_regular(legacy_vi)) {
        error = "未找到配置文件: " + unified +
                "（旧版 vi.json 多文件配置也不存在）";
        return false;
    }
    if (diagnostics) {
        diagnostics->warnings.push_back(
            "未找到 config.json，回退旧版 vi.json/venc.json/... 配置"
            "（已废弃，请迁移到 config.json + profiles/）");
    }
    return load_legacy_files(directory, config, error);
}

void resolve_runtime_paths(RuntimeConfig& config,
                           const std::string& install_root)
{
    auto resolve = [&install_root](std::string path) {
        static constexpr char kLegacyZeroMini[] = "/opt/zero_mini";
        static constexpr char kLegacyIpcMini[] = "/opt/ipc_mini";
        if (path.empty()) {
            return path;
        }
        if (path.rfind(kLegacyIpcMini, 0) == 0) {
            return install_root + path.substr(sizeof(kLegacyIpcMini) - 1);
        }
        if (path.rfind(kLegacyZeroMini, 0) == 0) {
            return install_root + path.substr(sizeof(kLegacyZeroMini) - 1);
        }
        if (path[0] == '/') {
            return path;
        }
        if (!install_root.empty() && install_root.back() == '/') {
            return install_root + path;
        }
        return install_root + "/" + path;
    };
    config.streams.ai.model = resolve(config.streams.ai.model);
    config.streams.ai.acl = resolve(config.streams.ai.acl);
    config.record.directory = resolve(config.record.directory);
    config.web.www = resolve(config.web.www);
}

std::string format_streams_summary(const RuntimeConfig& config)
{
    const auto& main = config.streams.main;
    const auto& sub = config.streams.sub;
    const auto& ai = config.streams.ai;
    char buffer[384];
    std::snprintf(
        buffer, sizeof(buffer),
        "main %dx%d@%d %s%s | sub %dx%d@%d %s%s | ai %dx%d@%d %s %s | record %s",
        main.width, main.height, main.fps, stream_start_name(main.start),
        main.osd.enable ? " osd" : "",
        sub.width, sub.height, sub.fps, stream_start_name(sub.start),
        sub.osd.enable ? " osd" : "",
        ai.width, ai.height, ai.fps, stream_start_name(ai.start),
        ai.enable ? ai.engine.c_str() : "off",
        config.record.enable ? "on" : "off");
    return buffer;
}

std::string format_config_diagnostics(const ConfigDiagnostics& diagnostics)
{
    std::string out;
    out += "== 配置加载顺序（后者覆盖前者）==\n";
    if (diagnostics.files.empty()) {
        out += "  （旧版多文件配置）\n";
    }
    for (const auto& f : diagnostics.files) {
        out += "  - " + f + "\n";
    }
    if (!diagnostics.sources.empty()) {
        out += "== 顶层段来源 ==\n";
        for (const auto& kv : diagnostics.sources) {
            if (kv.first.find('.') == std::string::npos) {
                out += "  " + kv.first + " <- " + kv.second + "\n";
            }
        }
    }
    if (!diagnostics.warnings.empty()) {
        out += "== 告警 ==\n";
        for (const auto& w : diagnostics.warnings) {
            out += "  ! " + w + "\n";
        }
    }
    out += "== 生效配置（合并 + 归一化后）==\n";
    out += diagnostics.effective_json;
    return out;
}

} // namespace ipc_mini::config
