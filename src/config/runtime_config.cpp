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

bool load_effective_json(const std::string& directory,
                         std::string& effective_json, std::string& error)
{
    const std::string unified = path_join(directory, "config.json");
    if (!file_is_regular(unified)) {
        error = "未找到配置文件: " + unified;
        return false;
    }
    RuntimeConfig config;
    ConfigDiagnostics diag;
    if (!load_layered_json(directory, unified, config, &diag, error)) {
        return false;
    }
    effective_json = diag.effective_json;
    return !effective_json.empty();
}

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
    {
        std::string out;
        size_t pos = 0;
        const std::string& models = config.streams.ai.model;
        while (pos <= models.size()) {
            const size_t comma = models.find(',', pos);
            const std::string part = models.substr(
                pos, comma == std::string::npos ? std::string::npos : comma - pos);
            if (!part.empty()) {
                if (!out.empty()) out += ',';
                out += resolve(part);
            }
            if (comma == std::string::npos) break;
            pos = comma + 1;
        }
        config.streams.ai.model = out;
    }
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

namespace {

bool json_leaf_equal(const Json::Value& a, const Json::Value& b)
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

/** 递归求 diff：返回 true 表示有差异；out 为嵌套结构的差异子树。 */
bool json_diff_node(const Json::Value& eff, const Json::Value& base, Json::Value& out)
{
    if (eff.isObject() && base.isObject()) {
        Json::Value obj(Json::objectValue);
        bool any = false;
        for (const auto& name : eff.getMemberNames()) {
            const Json::Value& bv = base.isMember(name) ? base[name] : Json::Value();
            Json::Value child;
            if (json_diff_node(eff[name], bv, child)) {
                obj[name] = child;
                any = true;
            }
        }
        if (any) {
            out = obj;
        }
        return any;
    }
    if (!json_leaf_equal(eff, base)) {
        out = eff;
        return true;
    }
    return false;
}

/** 写 diff 时排除的派生字段（重新加载会由归一化重新计算）。 */
bool is_derived_key(const std::string& path)
{
    static const char* const kDerived[] = {
        "audio_codec",
        "signaling.video_codec",
        "signaling.audio_codec",
        "signaling.device_id",
        "webrtc.signaling_url",
        "push.stream_id",
        "streams.main.encoder.mode",
        "streams.sub.encoder.mode",
        "streams.sub.mode",
        "streams.main.mode",
    };
    for (const char* k : kDerived) {
        if (path == k) {
            return true;
        }
    }
    return false;
}

/** 递归去掉派生字段；返回该节点是否保留（对象为空则丢弃）。 */
bool strip_derived(Json::Value& node, const std::string& prefix)
{
    if (node.isObject()) {
        std::vector<std::string> remove;
        for (const auto& name : node.getMemberNames()) {
            const std::string path = prefix.empty() ? name : prefix + "." + name;
            if (!strip_derived(node[name], path)) {
                remove.push_back(name);
            }
        }
        for (const auto& name : remove) {
            node.removeMember(name);
        }
        return !node.empty();
    }
    return !is_derived_key(prefix);
}

/** 读取 advanced → profile → config 三层并归一化（不含 runtime_overrides）。 */
bool load_base_layers_json(const std::string& directory, Json::Value& root,
                           std::string& error, Json::Value& base_no_profile_override)
{
    (void)base_no_profile_override;
    Json::Value entry;
    const std::string entry_path = path_join(directory, "config.json");
    if (!read_json(entry_path, entry, error)) {
        return false;
    }
    if (!entry.isObject()) {
        error = "config.json: root must be an object";
        return false;
    }
    root = Json::Value(Json::objectValue);
    std::map<std::string, std::string> sources;
    auto add_layer = [&](const std::string& path) -> bool {
        Json::Value layer;
        if (!read_json(path, layer, error)) {
            return false;
        }
        if (!layer.isObject()) {
            error = path + ": root must be an object";
            return false;
        }
        merge_json(root, layer, "", "base", sources);
        return true;
    };
    const std::string advanced = path_join(directory, "advanced.json");
    if (file_is_regular(advanced) && !add_layer(advanced)) {
        return false;
    }
    if (entry.isMember("profile") && entry["profile"].isString()) {
        const std::string pname = entry["profile"].asString();
        if (!pname.empty()) {
            const std::string ppath = directory + "/profiles/" + pname + ".json";
            if (file_is_regular(ppath) && !add_layer(ppath)) {
                return false;
            }
        }
    }
    merge_json(root, entry, "", "config", sources);
    std::vector<std::string> warnings;
    return normalize_config(root, warnings, error);
}

} // namespace

bool compute_overrides_diff(const std::string& config_directory,
                            const std::string& effective_json,
                            std::string& overrides_json, std::string& error)
{
    Json::Value eff;
    Json::Reader reader;
    if (!reader.parse(effective_json, eff, false) || !eff.isObject()) {
        error = "有效配置不是 JSON 对象";
        return false;
    }
    Json::Value base;
    Json::Value unused(Json::objectValue);
    if (!load_base_layers_json(config_directory, base, error, unused)) {
        return false;
    }
    Json::Value diff(Json::objectValue);
    if (!json_diff_node(eff, base, diff)) {
        diff = Json::Value(Json::objectValue);
    }
    strip_derived(diff, "");
    Json::StyledWriter writer;
    overrides_json = writer.write(diff);
    return true;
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
        out += "== 键来源（哪个文件设置了该键；越靠后的层优先级越高）==\n";
        for (const auto& kv : diagnostics.sources) {
            out += "  " + kv.first + " <- " + kv.second + "\n";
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
