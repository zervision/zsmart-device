#include "config/runtime_config.h"

#include <json/json.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <sys/stat.h>
#include <utility>

namespace ipc_mini::config {
namespace {

constexpr long kMaxConfigBytes = 128 * 1024;

bool file_is_regular(const std::string& path)
{
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

std::string path_join(const std::string& directory, const char* file)
{
    if (!directory.empty() && directory.back() == '/') {
        return directory + file;
    }
    return directory + "/" + file;
}

/**
 * 剥离 JSONC 注释（行注释 // 与块注释），保留字符串内的 "//"（如 ws://）。
 * 同时跳过 UTF-8 BOM。行号保持不变，便于 jsoncpp 报错定位。
 */
std::string strip_jsonc_comments(const std::string& input)
{
    std::string out;
    out.reserve(input.size());
    size_t i = 0;
    if (input.size() >= 3 &&
        static_cast<unsigned char>(input[0]) == 0xEF &&
        static_cast<unsigned char>(input[1]) == 0xBB &&
        static_cast<unsigned char>(input[2]) == 0xBF) {
        i = 3;
    }
    bool in_string = false;
    bool escape = false;
    for (; i < input.size(); ++i) {
        const char c = input[i];
        if (in_string) {
            out.push_back(c);
            if (escape) {
                escape = false;
            } else if (c == '\\') {
                escape = true;
            } else if (c == '"') {
                in_string = false;
            }
            continue;
        }
        if (c == '"') {
            in_string = true;
            out.push_back(c);
            continue;
        }
        if (c == '/' && i + 1 < input.size() && input[i + 1] == '/') {
            i += 2;
            while (i < input.size() && input[i] != '\n') {
                ++i;
            }
            if (i < input.size()) {
                out.push_back('\n');
            }
            continue;
        }
        if (c == '/' && i + 1 < input.size() && input[i + 1] == '*') {
            i += 2;
            while (i + 1 < input.size() &&
                   !(input[i] == '*' && input[i + 1] == '/')) {
                if (input[i] == '\n') {
                    out.push_back('\n');
                }
                ++i;
            }
            ++i; /* 跳过块注释结尾的 '/' */
            continue;
        }
        out.push_back(c);
    }
    return out;
}

bool read_json(const std::string& path, Json::Value& root, std::string& error)
{
    FILE* file = std::fopen(path.c_str(), "rb");
    if (!file) {
        error = "cannot open " + path;
        return false;
    }

    if (std::fseek(file, 0, SEEK_END) != 0) {
        std::fclose(file);
        error = "cannot seek " + path;
        return false;
    }
    const long size = std::ftell(file);
    if (size <= 0 || size > kMaxConfigBytes ||
        std::fseek(file, 0, SEEK_SET) != 0) {
        std::fclose(file);
        error = "invalid config size: " + path;
        return false;
    }

    std::string text(static_cast<std::size_t>(size), '\0');
    const std::size_t read = std::fread(text.data(), 1, text.size(), file);
    std::fclose(file);
    if (read != text.size()) {
        error = "cannot read " + path;
        return false;
    }

    Json::Reader reader;
    if (!reader.parse(strip_jsonc_comments(text), root, false)) {
        error = "invalid JSON in " + path + ": " +
                reader.getFormatedErrorMessages();
        return false;
    }
    return true;
}

bool required_string(const Json::Value& object, const char* where,
                     const char* field, std::string& value,
                     std::string& error)
{
    if (!object.isObject() || !object.isMember(field) ||
        !object[field].isString() || object[field].asString().empty()) {
        error = std::string(where) + "." + field +
                " must be a non-empty string";
        return false;
    }
    value = object[field].asString();
    return true;
}

bool optional_string(const Json::Value& object, const char* where,
                     const char* field, const std::string& default_value,
                     std::string& value, std::string& error)
{
    if (!object.isObject() || !object.isMember(field)) {
        value = default_value;
        return true;
    }
    if (!object[field].isString()) {
        error = std::string(where) + "." + field + " must be a string";
        return false;
    }
    value = object[field].asString();
    return true;
}

bool required_int(const Json::Value& object, const char* where,
                  const char* field, int& value, std::string& error)
{
    if (!object.isObject() || !object.isMember(field) ||
        !object[field].isInt()) {
        error = std::string(where) + "." + field + " must be an integer";
        return false;
    }
    value = object[field].asInt();
    return true;
}

bool optional_int(const Json::Value& object, const char* where,
                  const char* field, int default_value, int& value,
                  std::string& error)
{
    if (!object.isObject() || !object.isMember(field)) {
        value = default_value;
        return true;
    }
    return required_int(object, where, field, value, error);
}

bool parse_bool(const Json::Value& value, bool& out)
{
    if (value.isBool()) {
        out = value.asBool();
        return true;
    }
    if (value.isInt()) {
        out = value.asInt() != 0;
        return true;
    }
    return false;
}

bool required_bool(const Json::Value& object, const char* where,
                   const char* field, bool& value, std::string& error)
{
    if (!object.isObject() || !object.isMember(field) ||
        !parse_bool(object[field], value)) {
        error = std::string(where) + "." + field +
                " must be a boolean or 0/1";
        return false;
    }
    return true;
}

bool optional_bool(const Json::Value& object, const char* where,
                   const char* field, bool default_value, bool& value,
                   std::string& error)
{
    if (!object.isObject() || !object.isMember(field)) {
        value = default_value;
        return true;
    }
    return required_bool(object, where, field, value, error);
}

bool parse_start(const Json::Value& object, const char* where,
                 StreamStart default_value, StreamStart& value,
                 std::string& error)
{
    if (!object.isObject() || !object.isMember("start")) {
        value = default_value;
        return true;
    }
    if (!object["start"].isString()) {
        error = std::string(where) + ".start must be \"boot\" or \"on_demand\"";
        return false;
    }
    const std::string text = object["start"].asString();
    if (text == "boot") {
        value = StreamStart::Boot;
        return true;
    }
    if (text == "on_demand") {
        value = StreamStart::OnDemand;
        return true;
    }
    error = std::string(where) + ".start must be \"boot\" or \"on_demand\"";
    return false;
}

bool supported_encoder_mode(const std::string& mode)
{
    return mode == "H264_CBR" || mode == "H264_AVBR" ||
        mode == "H265_CBR" || mode == "H265_AVBR";
}

bool positive(int value)
{
    return value > 0;
}

std::string lower_ascii(std::string text)
{
    for (char& c : text) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return text;
}

bool parse_osd(const Json::Value& object, const char* where,
               TimeOsdConfig& osd, std::string& error);

bool parse_encoded_stream(const Json::Value& object, const char* where,
                          const EncodedStreamConfig& defaults,
                          EncodedStreamConfig& stream, std::string& error)
{
    if (!object.isObject()) {
        error = std::string(where) + " must be an object";
        return false;
    }
    if (!optional_bool(object, where, "enable", defaults.enable,
                       stream.enable, error) ||
        !parse_start(object, where, defaults.start, stream.start, error)) {
        return false;
    }
    const Json::Value& encoder =
        object.isMember("encoder") ? object["encoder"] : object;
    const char* encoder_where =
        object.isMember("encoder") ? "encoder" : where;
    std::string encoder_where_buf;
    if (object.isMember("encoder")) {
        encoder_where_buf = std::string(where) + ".encoder";
        encoder_where = encoder_where_buf.c_str();
    }
    if (!optional_string(encoder, encoder_where, "mode", defaults.mode,
                         stream.mode, error) ||
        !optional_int(encoder, encoder_where, "width", defaults.width,
                      stream.width, error) ||
        !optional_int(encoder, encoder_where, "height", defaults.height,
                      stream.height, error) ||
        !optional_int(encoder, encoder_where, "fps", defaults.fps,
                      stream.fps, error) ||
        !optional_int(encoder, encoder_where, "bitrate_kbps",
                      defaults.bitrate_kbps, stream.bitrate_kbps, error) ||
        !optional_bool(encoder, encoder_where, "svc", defaults.svc,
                       stream.svc, error)) {
        return false;
    }
    stream.osd = defaults.osd;
    if (object.isMember("osd")) {
        const std::string osd_where = std::string(where) + ".osd";
        if (!parse_osd(object["osd"], osd_where.c_str(), stream.osd, error)) {
            return false;
        }
    }
    return true;
}

bool parse_osd(const Json::Value& object, const char* where,
               TimeOsdConfig& osd, std::string& error)
{
    if (!object.isObject()) {
        error = std::string(where) + " must be an object";
        return false;
    }
    return optional_bool(object, where, "enable", true, osd.enable, error) &&
        optional_int(object, where, "x", 32, osd.x, error) &&
        optional_int(object, where, "y", 32, osd.y, error) &&
        optional_int(object, where, "font_size", 32, osd.font_size, error);
}

bool parse_ai_stream(const Json::Value& object, const char* where,
                     AiStreamConfig& ai, std::string& error)
{
    if (!object.isObject()) {
        error = std::string(where) + " must be an object";
        return false;
    }
    if (!optional_bool(object, where, "enable", false, ai.enable, error) ||
        !parse_start(object, where, StreamStart::OnDemand, ai.start, error) ||
        !optional_string(object, where, "engine", "yolov8", ai.engine,
                         error) ||
        !optional_string(object, where, "model", "", ai.model, error) ||
        !optional_string(object, where, "acl", "", ai.acl, error) ||
        !optional_int(object, where, "width", 640, ai.width, error) ||
        !optional_int(object, where, "height", 640, ai.height, error) ||
        !optional_int(object, where, "fps", 1, ai.fps, error) ||
        !optional_int(object, where, "idle_stop_sec", 5, ai.idle_stop_sec,
                      error)) {
        return false;
    }
    return true;
}

bool parse_ice_servers(const Json::Value& ice, const char* where,
                       std::vector<WebRtcIceServerConfig>& servers,
                       std::string& error)
{
    servers.clear();
    if (ice.isNull()) {
        return true;
    }
    if (!ice.isArray()) {
        error = std::string(where) + " must be an array";
        return false;
    }
    for (const auto& item : ice) {
        if (!item.isObject() || !item.isMember("urls") ||
            !item["urls"].isString()) {
            error = std::string(where) + "[].urls must be a string";
            return false;
        }
        WebRtcIceServerConfig server;
        server.urls = item["urls"].asString();
        if (item.isMember("username") && !item["username"].isString()) {
            error = std::string(where) + "[].username must be a string";
            return false;
        }
        if (item.isMember("credential") && !item["credential"].isString()) {
            error = std::string(where) + "[].credential must be a string";
            return false;
        }
        server.username = item.get("username", "").asString();
        server.credential = item.get("credential", "").asString();
        if (!server.urls.empty() && server.urls.size() <= 1024) {
            servers.push_back(std::move(server));
        }
    }
    return true;
}

bool parse_webrtc(const Json::Value& object, const char* where,
                  WebRtcConfig& webrtc, std::string& error)
{
    if (!object.isObject()) {
        error = std::string(where) + " must be an object";
        return false;
    }
    if (!optional_bool(object, where, "enable", true, webrtc.enable, error) ||
        !optional_string(object, where, "signaling_url",
                         "ws://127.0.0.1:8089/ws", webrtc.signaling_url,
                         error) ||
        !optional_string(object, where, "signaling_token", "",
                         webrtc.signaling_token, error) ||
        !optional_string(object, where, "room", "door-1", webrtc.room,
                         error) ||
        !optional_string(object, where, "preview", "sub", webrtc.preview,
                         error) ||
        !optional_bool(object, where, "send_detections", true,
                       webrtc.send_detections, error) ||
        !optional_bool(object, where, "disable_twcc", true,
                       webrtc.disable_twcc, error) ||
        !optional_int(object, where, "rolling_buffer_sec", 1,
                      webrtc.rolling_buffer_sec, error) ||
        !optional_int(object, where, "expected_bitrate_kbps", 1000,
                      webrtc.expected_bitrate_kbps, error) ||
        !optional_int(object, where, "max_viewers", 3, webrtc.max_viewers,
                      error) ||
        !parse_ice_servers(object["ice_servers"],
                           (std::string(where) + ".ice_servers").c_str(),
                           webrtc.ice_servers, error)) {
        return false;
    }
    if (object.isMember("detections_enable") &&
        !object.isMember("send_detections") &&
        !optional_bool(object, where, "detections_enable", true,
                       webrtc.send_detections, error)) {
        return false;
    }
    if (object.isMember("preview_stream_id") &&
        webrtc.preview == "sub") {
        int preview_id = 1;
        if (!optional_int(object, where, "preview_stream_id", 1, preview_id,
                          error)) {
            return false;
        }
        if (preview_id == 0) {
            webrtc.preview = "main";
        } else if (preview_id == 2) {
            webrtc.preview = "ai";
        } else {
            webrtc.preview = "sub";
        }
    }
    webrtc.preview_stream_id = stream_id_from_name(webrtc.preview);
    if (webrtc.preview_stream_id < 0) {
        error = std::string(where) + ".preview must be main, sub, or ai";
        return false;
    }
    return true;
}

bool parse_string_list(const Json::Value& object, const char* where, const char* field,
                       const std::vector<std::string>& defaults,
                       std::vector<std::string>& out, std::string& error)
{
    out = defaults;
    if (!object.isObject() || !object.isMember(field)) {
        return true;
    }
    const Json::Value& arr = object[field];
    if (!arr.isArray()) {
        error = std::string(where) + "." + field + " must be an array of strings";
        return false;
    }
    out.clear();
    for (const auto& item : arr) {
        if (!item.isString() || item.asString().empty()) {
            error = std::string(where) + "." + field + "[] must be a non-empty string";
            return false;
        }
        out.push_back(item.asString());
    }
    if (out.empty() || out.size() > 4) {
        error = std::string(where) + "." + field + " must contain 1..4 entries";
        return false;
    }
    return true;
}

bool parse_signaling_engine(const Json::Value& object, const char* where,
                            SignalingEngineConfig& engine, std::string& error)
{
    if (!object.isObject()) {
        error = std::string(where) + " must be an object";
        return false;
    }
    return optional_string(object, where, "url", "http://127.0.0.1:18090",
                           engine.url, error) &&
        optional_string(object, where, "secret", "", engine.secret, error) &&
        optional_string(object, where, "app", "live", engine.app, error) &&
        optional_string(object, where, "stream", "main", engine.stream, error) &&
        optional_int(object, where, "rtp_port", 18554, engine.rtp_port, error) &&
        optional_int(object, where, "pt", 96, engine.payload_type, error);
}

bool parse_signaling(const Json::Value& object, const char* where,
                     SignalingConfig& sig, std::string& error)
{
    if (!object.isObject()) {
        error = std::string(where) + " must be an object";
        return false;
    }
    if (!optional_bool(object, where, "enable", false, sig.enable, error) ||
        !optional_string(object, where, "url", "", sig.url, error) ||
        !optional_string(object, where, "token", "", sig.token, error) ||
        !optional_string(object, where, "device_id", "door-1", sig.device_id, error) ||
        !optional_string(object, where, "app", "live", sig.app, error) ||
        !parse_string_list(object, where, "streams", {"main"}, sig.streams, error) ||
        !optional_string(object, where, "video_codec", "h264", sig.video_codec, error) ||
        !optional_string(object, where, "audio_codec", "opus", sig.audio_codec, error) ||
        !optional_string(object, where, "caps_json", "", sig.caps_json, error) ||
        !optional_bool(object, where, "ai_detect", true, sig.ai_detect, error) ||
        !optional_int(object, where, "heartbeat_sec", 0, sig.heartbeat_sec, error) ||
        !optional_bool(object, where, "tls_verify", false, sig.tls_verify, error) ||
        !optional_string(object, where, "ca_file", "", sig.ca_file, error)) {
        return false;
    }
    if (object.isMember("engine")) {
        const std::string ew = std::string(where) + ".engine";
        if (!parse_signaling_engine(object["engine"], ew.c_str(), sig.engine, error)) {
            return false;
        }
    }
    return true;
}

bool parse_push(const Json::Value& object, const char* where,
                PushConfig& push, std::string& error)
{
    if (!object.isObject()) {
        error = std::string(where) + " must be an object";
        return false;
    }
    if (!optional_string(object, where, "host", "127.0.0.1", push.host, error) ||
        !optional_int(object, where, "port", 0, push.port, error) ||
        !optional_string(object, where, "app", "live", push.app, error) ||
        !optional_string(object, where, "stream", "main", push.stream, error) ||
        !optional_string(object, where, "detect_host", "127.0.0.1",
                         push.detect_host, error) ||
        !optional_int(object, where, "detect_port", 0, push.detect_port,
                      error)) {
        return false;
    }
    if (object.isMember("ssrc")) {
        if (!object["ssrc"].isUInt() && !object["ssrc"].isInt()) {
            error = std::string(where) + ".ssrc must be a non-negative integer";
            return false;
        }
        push.ssrc = object["ssrc"].isUInt()
            ? object["ssrc"].asUInt()
            : static_cast<uint32_t>(object["ssrc"].asInt());
    }
    if (object.isMember("stream_id")) {
        if (!optional_int(object, where, "stream_id", 0, push.stream_id, error)) {
            return false;
        }
    } else {
        const int sid = stream_id_from_name(push.stream);
        push.stream_id = sid >= 0 ? sid : 0;
    }
    return true;
}

bool parse_web(const Json::Value& object, const char* where,
               WebConfig& web, std::string& error)
{
    if (!object.isObject()) {
        error = std::string(where) + " must be an object";
        return false;
    }
    return optional_bool(object, where, "enable", true, web.enable, error) &&
        optional_int(object, where, "port", 80, web.port, error) &&
        optional_string(object, where, "www", "www", web.www, error) &&
        optional_string(object, where, "user", "", web.user, error) &&
        optional_string(object, where, "password", "", web.password, error);
}

bool parse_events(const Json::Value& array, const char* where,
                  std::vector<zsmart::event::Rule>& rules,
                  std::vector<std::string>& warnings, std::string& error)
{
    if (!array.isArray()) {
        error = std::string(where) + " must be an array";
        return false;
    }
    int index = 0;
    for (const auto& e : array) {
        const std::string item = std::string(where) + "[" +
            std::to_string(index++) + "]";
        if (!e.isObject()) {
            warnings.push_back(item + " 不是对象，已忽略");
            continue;
        }
        zsmart::event::Rule r;
        if (e["name"].isString()) {
            r.name = e["name"].asString();
        }
        const std::string type =
            e["type"].isString() ? e["type"].asString() : "intrusion";
        r.type = (type == "line_cross") ? zsmart::event::RuleType::LineCross
                                        : zsmart::event::RuleType::Intrusion;
        if (r.type == zsmart::event::RuleType::Intrusion) {
            const Json::Value& poly = e["polygon"];
            if (poly.isArray()) {
                for (const auto& p : poly) {
                    if (p.isArray() && p.size() >= 2) {
                        r.polygon.push_back(
                            {static_cast<float>(p[static_cast<Json::Value::ArrayIndex>(0)].asDouble()),
                             static_cast<float>(p[static_cast<Json::Value::ArrayIndex>(1)].asDouble())});
                    }
                }
            }
            if (e["min_dwell_ms"].isInt()) {
                r.min_dwell_ms = e["min_dwell_ms"].asInt();
            }
        } else {
            const Json::Value& a = e["line_a"];
            const Json::Value& b = e["line_b"];
            if (a.isArray() && a.size() >= 2) {
                r.line_a = {static_cast<float>(a[static_cast<Json::Value::ArrayIndex>(0)].asDouble()),
                            static_cast<float>(a[static_cast<Json::Value::ArrayIndex>(1)].asDouble())};
            }
            if (b.isArray() && b.size() >= 2) {
                r.line_b = {static_cast<float>(b[static_cast<Json::Value::ArrayIndex>(0)].asDouble()),
                            static_cast<float>(b[static_cast<Json::Value::ArrayIndex>(1)].asDouble())};
            }
            if (e["direction"].isInt()) {
                r.direction = e["direction"].asInt();
            }
        }
        const Json::Value& cls = e["classes"];
        if (cls.isArray()) {
            for (const auto& c : cls) {
                if (c.isInt()) {
                    r.classes.push_back(c.asInt());
                }
            }
        }
        const bool valid_intrusion =
            r.type == zsmart::event::RuleType::Intrusion && r.polygon.size() >= 3;
        if (valid_intrusion || r.type == zsmart::event::RuleType::LineCross) {
            rules.push_back(std::move(r));
        } else {
            warnings.push_back(item + " 规则无效（intrusion 需 polygon 至少 3 个点），已忽略");
        }
    }
    return true;
}

/* ── 分层合并 ──────────────────────────────────────────────────────────── */

void note_source(std::map<std::string, std::string>& sources,
                 const std::string& path, const std::string& layer)
{
    sources[path] = layer;
    const auto dot = path.find('.');
    const std::string top = dot == std::string::npos ? path : path.substr(0, dot);
    auto it = sources.find(top);
    if (it == sources.end() || it->second.empty()) {
        sources[top] = layer;
    } else if (it->second.find(layer) == std::string::npos) {
        it->second += "+" + layer;
    }
}

/** 深合并：对象逐键递归，其它类型整体替换；记录每个叶子键的来源层。 */
void merge_json(Json::Value& base, const Json::Value& overlay,
                const std::string& prefix, const std::string& layer,
                std::map<std::string, std::string>& sources)
{
    if (!overlay.isObject() || !base.isObject()) {
        if (!prefix.empty()) {
            note_source(sources, prefix, layer);
        }
        base = overlay;
        return;
    }
    for (auto it = overlay.begin(); it != overlay.end(); ++it) {
        const std::string name = it.memberName();
        const std::string path = prefix.empty() ? name : prefix + "." + name;
        if ((*it).isObject() && base.isMember(name) && base[name].isObject()) {
            merge_json(base[name], *it, path, layer, sources);
        } else {
            base[name] = *it;
            note_source(sources, path, layer);
        }
    }
}

/* ── 顶层归一化：device_id / video_codec / audio_codec 单一真源 ──────────── */

/** 仅当成员不存在时创建对象并返回；已存在但不是对象则返回 nullptr（留给解析报错）。 */
Json::Value* find_or_create_object(Json::Value& parent, const char* key)
{
    if (!parent.isObject()) {
        return nullptr;
    }
    if (!parent.isMember(key)) {
        parent[key] = Json::Value(Json::objectValue);
        return &parent[key];
    }
    if (parent[key].isObject()) {
        return &parent[key];
    }
    return nullptr;
}

bool has_flat_encoder_keys(const Json::Value& stream)
{
    for (const char* k : {"mode", "width", "height", "fps", "bitrate_kbps", "svc"}) {
        if (stream.isMember(k)) {
            return true;
        }
    }
    return false;
}

/** 读取码流显式配置的 encoder.mode（嵌套 encoder.mode 或扁平 mode）。 */
std::string stream_mode_of(const Json::Value& stream, bool& present)
{
    present = false;
    if (!stream.isObject()) {
        return std::string();
    }
    const Json::Value* enc = &stream;
    if (stream.isMember("encoder")) {
        if (!stream["encoder"].isObject()) {
            return std::string();
        }
        enc = &stream["encoder"];
    }
    if (enc->isMember("mode") && (*enc)["mode"].isString()) {
        const std::string mode = (*enc)["mode"].asString();
        if (!mode.empty()) {
            present = true;
            return mode;
        }
    }
    return std::string();
}

void set_stream_mode(Json::Value& stream, const std::string& mode)
{
    if (stream.isMember("encoder") && stream["encoder"].isObject()) {
        stream["encoder"]["mode"] = mode;
    } else if (has_flat_encoder_keys(stream)) {
        stream["mode"] = mode;
    } else {
        stream["encoder"]["mode"] = mode;
    }
}

std::string codec_family_of_mode(const std::string& mode)
{
    if (mode.rfind("H265_", 0) == 0) {
        return "h265";
    }
    if (mode.rfind("H264_", 0) == 0) {
        return "h264";
    }
    return std::string();
}

bool canonical_audio_codec(const std::string& raw, std::string& out)
{
    const std::string v = lower_ascii(raw);
    if (v == "aac") {
        out = "AAC";
        return true;
    }
    if (v == "g711u") {
        out = "G711U";
        return true;
    }
    return false;
}

/**
 * 归一化：
 *   - 顶层 device_id 填充 signaling.device_id / webrtc.room（未显式指定时）
 *   - 视频编码以更具体的 streams.main.encoder.mode 为准，缺省取顶层 video_codec；
 *     各码流 encoder.mode 缺省时按 video_codec 填充；signaling.video_codec 跟随设备编码
 *   - 音频编码以 audio.codec 为准，缺省取顶层 audio_codec；signaling.audio_codec 缺省时派生
 * 冲突只告警不报错（以更具体的编码器字段为准），保证管理台改单字段也能保存生效。
 */
bool normalize_config(Json::Value& root, std::vector<std::string>& warnings,
                      std::string& error)
{
    /* device_id → signaling.device_id / webrtc.room */
    if (root.isMember("device_id")) {
        if (!root["device_id"].isString() ||
            root["device_id"].asString().empty()) {
            error = "device_id must be a non-empty string";
            return false;
        }
        const std::string id = root["device_id"].asString();
        if (Json::Value* sig = find_or_create_object(root, "signaling");
            sig && !sig->isMember("device_id")) {
            (*sig)["device_id"] = id;
        }
        if (Json::Value* wr = find_or_create_object(root, "webrtc");
            wr && !wr->isMember("room")) {
            (*wr)["room"] = id;
        }
    }

    /* push.stream_id 未显式指定时由 push.stream 名推导（main=0 sub=1 ai=2） */
    if (root.isMember("push") && root["push"].isObject()) {
        Json::Value& push = root["push"];
        if (!push.isMember("stream_id")) {
            std::string stream = "main";
            if (push.isMember("stream") && push["stream"].isString()) {
                stream = push["stream"].asString();
            }
            const int sid = stream_id_from_name(stream);
            push["stream_id"] = sid >= 0 ? sid : 0;
        }
    }

    /* 视频编码 */
    bool main_mode_present = false;
    std::string main_mode;
    Json::Value* streams =
        root.isMember("streams") && root["streams"].isObject() ? &root["streams"]
                                                               : nullptr;
    if (streams && streams->isMember("main")) {
        main_mode = stream_mode_of((*streams)["main"], main_mode_present);
        if (main_mode_present && main_mode == "inherit") {
            main_mode_present = false;
        }
    }
    const std::string main_family =
        main_mode_present ? codec_family_of_mode(main_mode) : std::string();

    bool top_video_present = false;
    std::string top_video;
    if (root.isMember("video_codec")) {
        if (!root["video_codec"].isString()) {
            error = "video_codec must be \"h264\" or \"h265\"";
            return false;
        }
        top_video = lower_ascii(root["video_codec"].asString());
        if (top_video != "h264" && top_video != "h265") {
            error = "video_codec must be \"h264\" or \"h265\"";
            return false;
        }
        top_video_present = true;
    }

    std::string video = main_family;
    if (video.empty()) {
        video = top_video_present ? top_video : "h264";
    }
    if (!main_family.empty() && top_video_present && top_video != main_family) {
        warnings.push_back("video_codec=\"" + top_video +
                           "\" 与 streams.main.encoder.mode=\"" + main_mode +
                           "\" 不一致，以 encoder.mode 为准");
    }
    root["video_codec"] = video;

    const std::string default_mode = (video == "h265") ? "H265_CBR" : "H264_CBR";
    if (streams) {
        for (const char* name : {"main", "sub"}) {
            if (!streams->isMember(name) || !(*streams)[name].isObject()) {
                continue;
            }
            Json::Value& st = (*streams)[name];
            bool present = false;
            const std::string mode = stream_mode_of(st, present);
            if (present && mode != "inherit") {
                if (std::strcmp(name, "sub") == 0) {
                    const std::string fam = codec_family_of_mode(mode);
                    if (!fam.empty() && fam != video) {
                        warnings.push_back(
                            "streams.sub.encoder.mode=\"" + mode +
                            "\" 与主码流编码 \"" + video + "\" 不一致");
                    }
                }
                continue;
            }
            set_stream_mode(st, default_mode);
        }
    }
    if (Json::Value* sig = find_or_create_object(root, "signaling")) {
        if (!sig->isMember("video_codec")) {
            (*sig)["video_codec"] = video;
        } else if (!(*sig)["video_codec"].isString()) {
            error = "signaling.video_codec must be a string";
            return false;
        } else {
            const std::string sv = lower_ascii((*sig)["video_codec"].asString());
            if (sv != video) {
                warnings.push_back("signaling.video_codec=\"" + sv +
                                   "\" 与设备编码 \"" + video +
                                   "\" 不一致，已按设备编码覆盖");
                (*sig)["video_codec"] = video;
            }
        }
    }

    /* 音频编码 */
    Json::Value* audio_obj = nullptr;
    bool audio_present = false;
    std::string audio_codec_value;
    if (root.isMember("audio")) {
        if (!root["audio"].isObject()) {
            error = "audio must be an object";
            return false;
        }
        audio_obj = &root["audio"];
        if (audio_obj->isMember("codec")) {
            if (!(*audio_obj)["codec"].isString() ||
                !canonical_audio_codec((*audio_obj)["codec"].asString(),
                                       audio_codec_value)) {
                error = "audio.codec must be AAC or G711U";
                return false;
            }
            audio_present = true;
        }
    }
    bool top_audio_present = false;
    std::string top_audio;
    if (root.isMember("audio_codec")) {
        if (!root["audio_codec"].isString() ||
            !canonical_audio_codec(root["audio_codec"].asString(), top_audio)) {
            error = "audio_codec must be \"aac\" or \"g711u\"";
            return false;
        }
        top_audio_present = true;
    }
    if (audio_present && top_audio_present && audio_codec_value != top_audio) {
        warnings.push_back("audio_codec=\"" + lower_ascii(top_audio) +
                           "\" 与 audio.codec=\"" + audio_codec_value +
                           "\" 不一致，以 audio.codec 为准");
    }
    const std::string audio_codec = audio_present
        ? audio_codec_value
        : (top_audio_present ? top_audio : "G711U");
    if (audio_obj) {
        (*audio_obj)["codec"] = audio_codec;
    }
    root["audio_codec"] = lower_ascii(audio_codec);
    if (Json::Value* sig = find_or_create_object(root, "signaling")) {
        if (!sig->isMember("audio_codec")) {
            (*sig)["audio_codec"] = lower_ascii(audio_codec);
        } else if ((*sig)["audio_codec"].isString()) {
            const std::string sa = lower_ascii((*sig)["audio_codec"].asString());
            const std::string derived = lower_ascii(audio_codec);
            if (sa != derived && sa != "opus") {
                warnings.push_back("signaling.audio_codec=\"" + sa +
                                   "\" 与设备音频编码 \"" + derived + "\" 不一致");
            }
        } else {
            error = "signaling.audio_codec must be a string";
            return false;
        }
    }
    return true;
}

/* ── 未知键 / 占位值告警 ───────────────────────────────────────────────── */

const std::set<std::string>& allowed_top_keys()
{
    static const std::set<std::string> keys = {
        "profile", "device_id", "video_codec", "audio_codec",
        "sensor", "audio", "streams", "record", "webrtc",
        "signaling", "push", "web", "events",
    };
    return keys;
}

const std::set<std::string>* allowed_children(const std::string& path)
{
    static const std::set<std::string> sensor = {
        "name", "lane_mode", "width", "height", "fps", "wdr",
    };
    static const std::set<std::string> audio = {
        "enable", "microphone", "codec",
    };
    static const std::set<std::string> streams = {"main", "sub", "ai"};
    static const std::set<std::string> encoded_stream = {
        "enable", "start", "encoder", "osd",
        /* 旧版扁平写法（无 encoder 子对象） */
        "mode", "width", "height", "fps", "bitrate_kbps", "svc",
    };
    static const std::set<std::string> encoder = {
        "mode", "width", "height", "fps", "bitrate_kbps", "svc",
    };
    static const std::set<std::string> osd = {
        "enable", "x", "y", "font_size",
    };
    static const std::set<std::string> ai = {
        "enable", "start", "engine", "model", "acl",
        "width", "height", "fps", "idle_stop_sec",
    };
    static const std::set<std::string> record = {
        "enable", "stream", "format", "audio", "segment_sec", "retain_sec",
        "max_bytes_mb", "directory", "upload_url", "upload_token",
        "file", "dir", /* 旧版别名 */
    };
    static const std::set<std::string> webrtc = {
        "enable", "signaling_url", "signaling_token", "room", "preview",
        "send_detections", "detections_enable", "disable_twcc",
        "rolling_buffer_sec", "expected_bitrate_kbps", "max_viewers",
        "ice_servers", "preview_stream_id",
    };
    static const std::set<std::string> ice_server = {
        "urls", "username", "credential",
    };
    static const std::set<std::string> signaling = {
        "enable", "url", "token", "device_id", "app", "streams",
        "video_codec", "audio_codec", "caps_json", "ai_detect",
        "heartbeat_sec", "tls_verify", "ca_file", "engine",
    };
    static const std::set<std::string> signaling_engine = {
        "url", "secret", "app", "stream", "rtp_port", "pt",
    };
    static const std::set<std::string> push = {
        "host", "port", "app", "stream", "stream_id", "ssrc",
        "detect_host", "detect_port",
    };
    static const std::set<std::string> web = {
        "enable", "port", "www", "user", "password",
    };
    static const std::set<std::string> event_item = {
        "name", "type", "polygon", "min_dwell_ms",
        "line_a", "line_b", "direction", "classes",
    };
    static const std::set<std::string> empty = {};

    if (path.empty()) {
        return &allowed_top_keys();
    }
    if (path == "sensor") return &sensor;
    if (path == "audio") return &audio;
    if (path == "streams") return &streams;
    if (path == "streams.main" || path == "streams.sub") return &encoded_stream;
    if (path == "streams.main.encoder" || path == "streams.sub.encoder") return &encoder;
    if (path == "streams.main.osd" || path == "streams.sub.osd") return &osd;
    if (path == "streams.ai") return &ai;
    if (path == "record") return &record;
    if (path == "webrtc") return &webrtc;
    if (path == "webrtc.ice_servers[]") return &ice_server;
    if (path == "signaling") return &signaling;
    if (path == "signaling.engine") return &signaling_engine;
    if (path == "push") return &push;
    if (path == "web") return &web;
    if (path == "events") return &event_item;
    if (path == "events[]") return &event_item;
    return &empty;
}

void collect_unknown_keys(const Json::Value& node, const std::string& path,
                          const std::map<std::string, std::string>& sources,
                          std::vector<std::string>& warnings)
{
    if (node.isObject()) {
        const std::set<std::string>* allowed = allowed_children(path);
        for (auto it = node.begin(); it != node.end(); ++it) {
            const std::string name = it.memberName();
            if (!name.empty() && name[0] == '_') {
                continue; /* _comment 等说明键 */
            }
            const std::string child = path.empty() ? name : path + "." + name;
            if (allowed && allowed->find(name) == allowed->end()) {
                std::string layer;
                const auto s = sources.find(child);
                if (s != sources.end()) {
                    layer = s->second;
                }
                warnings.push_back("未知键 \"" + child + "\"" +
                                   (layer.empty() ? "" : "（来自 " + layer + "）") +
                                   "，已忽略");
                continue;
            }
            collect_unknown_keys(*it, child, sources, warnings);
        }
    } else if (node.isArray() && (path == "events" || path == "webrtc.ice_servers")) {
        for (const auto& item : node) {
            collect_unknown_keys(item, path + "[]", sources, warnings);
        }
    }
}

void collect_placeholder_warnings(const Json::Value& node, const std::string& path,
                                  std::vector<std::string>& warnings)
{
    if (node.isObject()) {
        for (auto it = node.begin(); it != node.end(); ++it) {
            const std::string name = it.memberName();
            if (!name.empty() && name[0] == '_') {
                continue;
            }
            const std::string child = path.empty() ? name : path + "." + name;
            collect_placeholder_warnings(*it, child, warnings);
        }
    } else if (node.isArray()) {
        for (const auto& item : node) {
            collect_placeholder_warnings(item, path + "[]", warnings);
        }
    } else if (node.isString() &&
               node.asString().find("CHANGE_ME") != std::string::npos) {
        warnings.push_back("\"" + path + "\" 仍为占位值 CHANGE_ME，部署前请替换");
    }
}

/* ── 校验 ──────────────────────────────────────────────────────────────── */

bool validate_config(const RuntimeConfig& config, std::string& error)
{
    const auto& sensor = config.sensor;
    if (sensor.name.empty()) {
        error = "sensor.name 不能为空";
        return false;
    }
    if (!positive(sensor.width) || !positive(sensor.height) ||
        !positive(sensor.fps)) {
        error = "sensor.width/height/fps 必须为正整数";
        return false;
    }

    const auto& main = config.streams.main;
    const auto& sub = config.streams.sub;
    const auto& ai = config.streams.ai;
    if (!main.enable) {
        error = "streams.main.enable 必须为 true（主码流是必选流）";
        return false;
    }
    if (!supported_encoder_mode(main.mode)) {
        error = "streams.main.encoder.mode=\"" + main.mode +
                "\" 不支持，可选：H264_CBR / H264_AVBR / H265_CBR / H265_AVBR";
        return false;
    }
    if (!positive(main.width) || !positive(main.height) ||
        !positive(main.fps) || !positive(main.bitrate_kbps)) {
        error = "streams.main.encoder 的 width/height/fps/bitrate_kbps 必须为正整数";
        return false;
    }
    if (main.width > sensor.width || main.height > sensor.height) {
        error = "streams.main.encoder 分辨率 " + std::to_string(main.width) +
                "x" + std::to_string(main.height) + " 超过 sensor 采集能力 " +
                std::to_string(sensor.width) + "x" + std::to_string(sensor.height);
        return false;
    }
    if (main.fps > sensor.fps) {
        error = "streams.main.encoder.fps=" + std::to_string(main.fps) +
                " 超过 sensor.fps=" + std::to_string(sensor.fps);
        return false;
    }
    if (sub.enable) {
        if (!supported_encoder_mode(sub.mode)) {
            error = "streams.sub.encoder.mode=\"" + sub.mode +
                    "\" 不支持，可选：inherit / H264_CBR / H264_AVBR / H265_CBR / H265_AVBR";
            return false;
        }
        if (!positive(sub.width) || !positive(sub.height) ||
            !positive(sub.fps) || !positive(sub.bitrate_kbps)) {
            error = "streams.sub.encoder 的 width/height/fps/bitrate_kbps 必须为正整数";
            return false;
        }
        if (sub.width > sensor.width || sub.height > sensor.height) {
            error = "streams.sub.encoder 分辨率 " + std::to_string(sub.width) +
                    "x" + std::to_string(sub.height) + " 超过 sensor 采集能力 " +
                    std::to_string(sensor.width) + "x" + std::to_string(sensor.height);
            return false;
        }
        if (sub.fps > sensor.fps) {
            error = "streams.sub.encoder.fps=" + std::to_string(sub.fps) +
                    " 超过 sensor.fps=" + std::to_string(sensor.fps);
            return false;
        }
    }
    if (ai.enable) {
        if (ai.engine != "yolov8") {
            error = "streams.ai.engine 仅支持 \"yolov8\"";
            return false;
        }
        if (ai.model.empty()) {
            error = "streams.ai.model 不能为空（如 yolov8/yolov8_new_rpn.om）";
            return false;
        }
        if (ai.acl.empty()) {
            error = "streams.ai.acl 不能为空（如 yolov8/acl.json）";
            return false;
        }
        if (!positive(ai.width) || !positive(ai.height) || !positive(ai.fps)) {
            error = "streams.ai 的 width/height/fps 必须为正整数";
            return false;
        }
        if (ai.idle_stop_sec < 1 || ai.idle_stop_sec > 60) {
            error = "streams.ai.idle_stop_sec 必须在 1..60";
            return false;
        }
    }

    const auto& webrtc = config.webrtc;
    if (webrtc.signaling_url.empty() || webrtc.signaling_url.size() > 2048 ||
        (webrtc.signaling_url.rfind("ws://", 0) != 0 &&
         webrtc.signaling_url.rfind("wss://", 0) != 0)) {
        error = "webrtc.signaling_url 必须是 ws:// 或 wss:// 地址（≤2048 字节）";
        return false;
    }
    if (webrtc.room.empty() || webrtc.room.size() > 128) {
        error = "webrtc.room 不能为空且 ≤128 字节（可由顶层 device_id 设置）";
        return false;
    }
    if (webrtc.preview_stream_id < 0 || webrtc.preview_stream_id > 2) {
        error = "webrtc.preview 必须是 main / sub / ai";
        return false;
    }
    if (webrtc.rolling_buffer_sec < 0 || webrtc.rolling_buffer_sec > 30) {
        error = "webrtc.rolling_buffer_sec 必须在 0..30";
        return false;
    }
    if (!positive(webrtc.expected_bitrate_kbps)) {
        error = "webrtc.expected_bitrate_kbps 必须为正整数";
        return false;
    }
    if (webrtc.max_viewers < 1 || webrtc.max_viewers > 3) {
        error = "webrtc.max_viewers 必须在 1..3";
        return false;
    }
    if (main.osd.enable &&
        (main.osd.x < 0 || main.osd.y < 0 || !positive(main.osd.font_size))) {
        error = "streams.main.osd 的 x/y 不能为负、font_size 必须为正整数";
        return false;
    }
    if (sub.osd.enable &&
        (sub.osd.x < 0 || sub.osd.y < 0 || !positive(sub.osd.font_size))) {
        error = "streams.sub.osd 的 x/y 不能为负、font_size 必须为正整数";
        return false;
    }

    const auto& record = config.record;
    if (record.enable) {
        if (record.directory.empty()) {
            error = "record.directory 不能为空（如 /mnt/sdcard/record）";
            return false;
        }
        if (record.stream_id < 0 || record.stream_id > 1) {
            error = "record.stream 只能是 main 或 sub";
            return false;
        }
        if (record.format != "ps" && record.format != "mp4" &&
            record.format != "fmp4") {
            error = "record.format 只能是 ps / mp4 / fmp4";
            return false;
        }
        if (record.segment_sec < 5 || record.segment_sec > 3600) {
            error = "record.segment_sec 必须在 5..3600";
            return false;
        }
        if (record.retain_sec < 0 || record.retain_sec > 7 * 24 * 3600) {
            error = "record.retain_sec 必须在 0..604800";
            return false;
        }
        if (record.max_bytes_mb < 0 || record.max_bytes_mb > 8192) {
            error = "record.max_bytes_mb 必须在 0..8192";
            return false;
        }
        if (!record.upload_url.empty() &&
            record.upload_url.rfind("http://", 0) != 0) {
            error = "record.upload_url 必须以 http:// 开头（或留空）";
            return false;
        }
    }

    const auto& sig = config.signaling;
    if (sig.enable) {
        if (sig.url.empty() || sig.url.size() > 2048 ||
            (sig.url.rfind("ws://", 0) != 0 &&
             sig.url.rfind("wss://", 0) != 0)) {
            error = "signaling.url 必须是 ws:// 或 wss:// 地址（≤2048 字节）";
            return false;
        }
        if (sig.device_id.empty() || sig.device_id.size() > 128) {
            error = "signaling.device_id 不能为空且 ≤128 字节（可由顶层 device_id 设置）";
            return false;
        }
        if (sig.app.empty()) {
            error = "signaling.app 不能为空";
            return false;
        }
        if (sig.streams.empty() || sig.streams.size() > 4) {
            error = "signaling.streams 需要 1..4 个流名";
            return false;
        }
        if (sig.engine.url.rfind("http://", 0) != 0 ||
            sig.engine.url.size() > 512) {
            error = "signaling.engine.url 必须是 http:// 地址（≤512 字节）";
            return false;
        }
        if (sig.engine.app.empty()) {
            error = "signaling.engine.app 不能为空";
            return false;
        }
        if (sig.engine.stream.empty()) {
            error = "signaling.engine.stream 不能为空";
            return false;
        }
        if (sig.engine.rtp_port < 1 || sig.engine.rtp_port > 65535) {
            error = "signaling.engine.rtp_port 必须在 1..65535";
            return false;
        }
    }
    if (sig.heartbeat_sec < 0 || sig.heartbeat_sec > 3600) {
        error = "signaling.heartbeat_sec 必须在 0..3600";
        return false;
    }
    if (config.audio.enable &&
        config.audio.codec != "AAC" &&
        config.audio.codec != "G711U") {
        error = "audio.codec must be AAC or G711U";
        return false;
    }

    const auto& push = config.push;
    if (push.port < 0 || push.port > 65535) {
        error = "push.port 必须在 0..65535（0=仅打日志）";
        return false;
    }
    if (push.detect_port < 0 || push.detect_port > 65535) {
        error = "push.detect_port 必须在 0..65535（0=关闭）";
        return false;
    }
    if (push.stream_id < 0 || push.stream_id > 2) {
        error = "push.stream_id 必须在 0..2";
        return false;
    }

    const auto& web = config.web;
    if (web.enable && (web.port < 1 || web.port > 65535)) {
        error = "web.port 必须在 1..65535";
        return false;
    }

    for (std::size_t i = 0; i < config.events.size(); ++i) {
        const auto& rule = config.events[i];
        if (rule.type == zsmart::event::RuleType::Intrusion &&
            rule.polygon.size() < 3) {
            error = "events[" + std::to_string(i) + "].polygon 至少需要 3 个点";
            return false;
        }
    }
    return true;
}

void apply_inherit_modes(StreamsConfig& streams)
{
    if (streams.sub.mode == "inherit" || streams.sub.mode.empty()) {
        streams.sub.mode = streams.main.mode;
    }
}

/* ── 合并后 JSON → RuntimeConfig ───────────────────────────────────────── */

bool parse_merged_config(const Json::Value& root, RuntimeConfig& config,
                         std::vector<std::string>& warnings, std::string& error)
{
    if (root.isMember("profile") && root["profile"].isString()) {
        config.profile = root["profile"].asString();
    }
    if (root.isMember("device_id") && root["device_id"].isString()) {
        config.device_id = root["device_id"].asString();
    }
    if (root.isMember("video_codec") && root["video_codec"].isString()) {
        config.video_codec = root["video_codec"].asString();
    }
    if (root.isMember("audio_codec") && root["audio_codec"].isString()) {
        config.audio_codec = root["audio_codec"].asString();
    }

    const Json::Value& sensor = root["sensor"];
    if (!sensor.isObject()) {
        error = "缺少 sensor 段（由 profiles/<profile>.json 或 config.json 提供）";
        return false;
    }
    if (!required_string(sensor, "sensor", "name", config.sensor.name, error) ||
        !optional_int(sensor, "sensor", "lane_mode", 0,
                      config.sensor.lane_mode, error) ||
        !required_int(sensor, "sensor", "width", config.sensor.width, error) ||
        !required_int(sensor, "sensor", "height", config.sensor.height,
                      error) ||
        !required_int(sensor, "sensor", "fps", config.sensor.fps, error) ||
        !optional_int(sensor, "sensor", "wdr", 0, config.sensor.wdr, error)) {
        return false;
    }

    if (root.isMember("audio")) {
        const Json::Value& audio = root["audio"];
        if (!audio.isObject()) {
            error = "audio must be an object";
            return false;
        }
        if (!optional_bool(audio, "audio", "enable", false,
                           config.audio.enable, error) ||
            !optional_bool(audio, "audio", "microphone", false,
                           config.audio.microphone, error) ||
            !optional_string(audio, "audio", "codec", "G711U",
                             config.audio.codec, error)) {
            return false;
        }
    }

    const Json::Value& streams = root["streams"];
    if (!streams.isObject()) {
        error = "缺少 streams 段（由 profiles/<profile>.json 或 config.json 提供）";
        return false;
    }
    EncodedStreamConfig main_defaults;
    EncodedStreamConfig sub_defaults;
    sub_defaults.start = StreamStart::OnDemand;
    sub_defaults.mode = "inherit";
    sub_defaults.width = 720;
    sub_defaults.height = 480;
    sub_defaults.bitrate_kbps = 1000;
    if (!parse_encoded_stream(streams["main"], "streams.main", main_defaults,
                              config.streams.main, error) ||
        !parse_encoded_stream(streams["sub"], "streams.sub", sub_defaults,
                              config.streams.sub, error) ||
        !parse_ai_stream(streams["ai"], "streams.ai", config.streams.ai,
                         error)) {
        return false;
    }
    if (!streams["sub"].isObject() || !streams["sub"].isMember("osd")) {
        if (root.isMember("osd") &&
            !parse_osd(root["osd"], "osd", config.streams.sub.osd, error)) {
            return false;
        }
    }
    apply_inherit_modes(config.streams);

    if (root.isMember("record")) {
        const Json::Value& record = root["record"];
        if (!record.isObject()) {
            error = "record must be an object";
            return false;
        }
        if (!optional_bool(record, "record", "enable", false,
                           config.record.enable, error) ||
            !optional_string(record, "record", "stream", "main",
                             config.record.stream, error) ||
            !optional_string(record, "record", "format", "ps",
                             config.record.format, error) ||
            !optional_bool(record, "record", "audio", true,
                           config.record.audio, error) ||
            !optional_int(record, "record", "segment_sec", 300,
                          config.record.segment_sec, error) ||
            !optional_int(record, "record", "retain_sec", 3600,
                          config.record.retain_sec, error) ||
            !optional_int(record, "record", "max_bytes_mb", 200,
                          config.record.max_bytes_mb, error) ||
            !optional_string(record, "record", "directory", "/mnt/record",
                             config.record.directory, error) ||
            !optional_string(record, "record", "upload_url", "",
                             config.record.upload_url, error) ||
            !optional_string(record, "record", "upload_token", "",
                             config.record.upload_token, error)) {
            return false;
        }
        if (record.isMember("file") && !record.isMember("directory") &&
            record["file"].isString()) {
            const std::string file = record["file"].asString();
            const auto slash = file.find_last_of('/');
            if (slash != std::string::npos && slash > 0) {
                config.record.directory = file.substr(0, slash);
            }
        }
        if (record.isMember("dir") && record["dir"].isString() &&
            !record["dir"].asString().empty()) {
            config.record.directory = record["dir"].asString();
        }
        config.record.stream_id = stream_id_from_name(config.record.stream);
        if (config.record.enable && config.record.stream_id < 0) {
            error = "record.stream 只能是 main 或 sub";
            return false;
        }
    }

    /* webrtc 段可省略（全部走结构体默认值，advanced.json 提供产品默认值） */
    if (root.isMember("webrtc") &&
        !parse_webrtc(root["webrtc"], "webrtc", config.webrtc, error)) {
        return false;
    }
    if (root.isMember("signaling") &&
        !parse_signaling(root["signaling"], "signaling", config.signaling, error)) {
        return false;
    }
    if (root.isMember("push") &&
        !parse_push(root["push"], "push", config.push, error)) {
        return false;
    }
    if (root.isMember("web") &&
        !parse_web(root["web"], "web", config.web, error)) {
        return false;
    }
    if (root.isMember("events") &&
        !parse_events(root["events"], "events", config.events, warnings, error)) {
        return false;
    }
    return validate_config(config, error);
}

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

bool load_legacy_files(const std::string& directory, RuntimeConfig& config,
                       std::string& error)
{
    Json::Value root;
    if (!read_json(path_join(directory, "vi.json"), root, error)) {
        return false;
    }
    const Json::Value& sensor = root["sensor1"];
    if (!sensor.isObject()) {
        error = "vi.json: missing sensor1";
        return false;
    }
    if (!required_string(sensor, "vi.json:sensor1", "name",
                         config.sensor.name, error) ||
        !required_int(sensor, "vi.json:sensor1", "lane_mode",
                      config.sensor.lane_mode, error) ||
        !required_int(sensor, "vi.json:sensor1", "max_w",
                      config.sensor.width, error) ||
        !required_int(sensor, "vi.json:sensor1", "max_h",
                      config.sensor.height, error) ||
        !required_int(sensor, "vi.json:sensor1", "vi_fr",
                      config.sensor.fps, error) ||
        !required_int(sensor, "vi.json:sensor1", "wdr_mode",
                      config.sensor.wdr, error)) {
        return false;
    }

    root.clear();
    if (!read_json(path_join(directory, "venc.json"), root, error)) {
        return false;
    }
    const Json::Value& encoder = root["venc1"];
    if (!encoder.isObject()) {
        error = "venc.json: missing venc1";
        return false;
    }
    int svc = 0;
    if (!required_string(encoder, "venc.json:venc1", "name",
                         config.streams.main.mode, error) ||
        !required_int(encoder, "venc.json:venc1", "w",
                      config.streams.main.width, error) ||
        !required_int(encoder, "venc.json:venc1", "h",
                      config.streams.main.height, error) ||
        !required_int(encoder, "venc.json:venc1", "fr",
                      config.streams.main.fps, error) ||
        !required_int(encoder, "venc.json:venc1", "bitrate",
                      config.streams.main.bitrate_kbps, error) ||
        !required_int(encoder, "venc.json:venc1", "svc_enable", svc, error)) {
        return false;
    }
    config.streams.main.enable = true;
    config.streams.main.start = StreamStart::Boot;
    config.streams.main.svc = svc != 0;
    config.streams.sub.enable = true;
    config.streams.sub.start = StreamStart::OnDemand;
    config.streams.sub.mode = config.streams.main.mode;
    config.streams.sub.width = 720;
    config.streams.sub.height = 480;
    config.streams.sub.fps = config.streams.main.fps;
    config.streams.sub.bitrate_kbps = 1000;

    root.clear();
    if (!read_json(path_join(directory, "aenc.json"), root, error)) {
        return false;
    }
    const Json::Value& audio = root["aenc1"];
    if (!audio.isObject()) {
        error = "aenc.json: missing aenc1";
        return false;
    }
    if (!required_bool(audio, "aenc.json:aenc1", "enable",
                       config.audio.enable, error) ||
        !required_bool(audio, "aenc.json:aenc1", "is_mic",
                       config.audio.microphone, error) ||
        !required_string(audio, "aenc.json:aenc1", "name",
                         config.audio.codec, error)) {
        return false;
    }

    root.clear();
    if (!read_json(path_join(directory, "net_service.json"), root, error)) {
        return false;
    }
    const Json::Value& services = root["net_service"];
    const Json::Value& webrtc = services["webrtc"];
    if (!services.isObject() || !webrtc.isObject()) {
        error = "net_service.json: missing webrtc";
        return false;
    }
    if (!parse_webrtc(webrtc, "net_service.json:webrtc", config.webrtc,
                      error)) {
        return false;
    }

    root.clear();
    if (!read_json(path_join(directory, "osd.json"), root, error)) {
        return false;
    }
    if (!parse_osd(root["time_osd"], "osd.json:time_osd",
                   config.streams.sub.osd, error)) {
        return false;
    }

    root.clear();
    if (!read_json(path_join(directory, "../yolov8/yolov8.json"), root,
                   error)) {
        return false;
    }
    const Json::Value& yolov8 = root["yolov8"];
    if (!yolov8.isObject()) {
        error = "yolov8.json: missing yolov8";
        return false;
    }
    if (!required_bool(yolov8, "yolov8.json:yolov8", "enable",
                       config.streams.ai.enable, error) ||
        !required_string(yolov8, "yolov8.json:yolov8", "cfg_file",
                         config.streams.ai.acl, error) ||
        !required_string(yolov8, "yolov8.json:yolov8", "model_file",
                         config.streams.ai.model, error)) {
        return false;
    }
    config.streams.ai.start = StreamStart::OnDemand;
    config.streams.ai.engine = "yolov8";
    config.streams.ai.width = 640;
    config.streams.ai.height = 640;
    config.streams.ai.fps = 1;

    const std::string record_path = path_join(directory, "mp4_save_info.json");
    if (file_is_regular(record_path)) {
        root.clear();
        if (!read_json(record_path, root, error)) {
            return false;
        }
        const Json::Value& record = root["mp4_save"];
        if (!record.isObject()) {
            error = "mp4_save_info.json: missing mp4_save";
            return false;
        }
        if (!optional_bool(record, "mp4_save_info.json:mp4_save", "enable",
                           false, config.record.enable, error) ||
            !optional_string(record, "mp4_save_info.json:mp4_save", "stream",
                             "main", config.record.stream, error) ||
            !optional_bool(record, "mp4_save_info.json:mp4_save", "audio",
                           true, config.record.audio, error) ||
            !optional_int(record, "mp4_save_info.json:mp4_save", "segment_sec",
                          300, config.record.segment_sec, error) ||
            !optional_int(record, "mp4_save_info.json:mp4_save", "retain_sec",
                          3600, config.record.retain_sec, error) ||
            !optional_int(record, "mp4_save_info.json:mp4_save",
                          "max_bytes_mb", 200, config.record.max_bytes_mb,
                          error) ||
            !optional_string(record, "mp4_save_info.json:mp4_save", "dir",
                             "/mnt/record", config.record.directory, error) ||
            !optional_string(record, "mp4_save_info.json:mp4_save",
                             "upload_url", "", config.record.upload_url,
                             error)) {
            return false;
        }
        if (record.isMember("file") && record["file"].isString() &&
            !record.isMember("dir")) {
            const std::string file = record["file"].asString();
            const auto slash = file.find_last_of('/');
            if (slash != std::string::npos && slash > 0) {
                config.record.directory = file.substr(0, slash);
            }
        }
        config.record.stream_id = stream_id_from_name(config.record.stream);
    }

    return validate_config(config, error);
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
