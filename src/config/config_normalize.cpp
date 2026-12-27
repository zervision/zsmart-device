/**
 * @file config_normalize.cpp
 * @brief 归一化（device_id / video_codec / audio_codec 单一真源）与未知键/占位值告警。
 */
#include "config/config_internal.h"

#include <cstring>
#include <set>
#include <string>
#include <vector>

namespace ipc_mini::config {
namespace detail {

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
    for (const char* k : {"mode", "rc_mode", "width", "height", "fps", "bitrate_kbps", "svc"}) {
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

/** 从派生 mode 串取 RC 后缀：H264_AVBR → avbr（无后缀返回空）。 */
std::string rc_mode_of_mode(const std::string& mode)
{
    const auto pos = mode.find('_');
    if (pos == std::string::npos) {
        return std::string();
    }
    return lower_ascii(mode.substr(pos + 1));
}

/** 读取码流显式配置的中性 encoder.rc_mode（嵌套 encoder.rc_mode 或扁平 rc_mode）。 */
std::string stream_rc_mode_of(const Json::Value& stream, bool& present)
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
    if (enc->isMember("rc_mode") && (*enc)["rc_mode"].isString()) {
        const std::string rc = (*enc)["rc_mode"].asString();
        if (!rc.empty()) {
            present = true;
            return rc;
        }
    }
    return std::string();
}

void set_stream_rc_mode(Json::Value& stream, const std::string& rc)
{
    if (stream.isMember("encoder") && stream["encoder"].isObject()) {
        stream["encoder"]["rc_mode"] = rc;
    } else if (has_flat_encoder_keys(stream)) {
        stream["rc_mode"] = rc;
    } else {
        stream["encoder"]["rc_mode"] = rc;
    }
}

std::string upper_ascii(std::string text)
{
    for (char& c : text) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    return text;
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

    /* 图像参数：缺省写入默认值，让页面始终能拿到完整字段。 */
    if (Json::Value* img = find_or_create_object(root, "image")) {
        if (!img->isMember("brightness")) (*img)["brightness"] = 50;
        if (!img->isMember("contrast")) (*img)["contrast"] = 50;
        if (!img->isMember("saturation")) (*img)["saturation"] = 50;
        if (!img->isMember("sharpness")) (*img)["sharpness"] = 50;
        if (!img->isMember("exposure_mode")) (*img)["exposure_mode"] = "auto";
        if (!img->isMember("anti_flicker")) (*img)["anti_flicker"] = "50hz";
        if (!img->isMember("exposure_ms")) (*img)["exposure_ms"] = 20;
        if (!img->isMember("gain_db")) (*img)["gain_db"] = 0;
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

    /* 中性码率控制词表：rc_mode = cbr | avbr（设备能力另校验）。
     * 兼容旧写法 mode=H264_AVBR：从后缀取 RC；两者都给时以 rc_mode 为准并告警。
     * 归一化后同时写出 rc_mode 与派生 mode（<h264|h265>_<CBR|AVBR>），
     * 下游（适配器）仍可读 mode，但配置真源是 rc_mode。 */
    if (streams) {
        for (const char* name : {"main", "sub"}) {
            if (!streams->isMember(name) || !(*streams)[name].isObject()) {
                continue;
            }
            Json::Value& st = (*streams)[name];
            bool mode_present = false;
            const std::string mode = stream_mode_of(st, mode_present);
            if (mode_present && mode == "inherit") {
                mode_present = false;
            }
            bool rc_present = false;
            const std::string rc_raw = stream_rc_mode_of(st, rc_present);

            std::string family =
                mode_present ? codec_family_of_mode(mode) : std::string();
            if (family.empty()) {
                family = video;
            }
            if (std::strcmp(name, "sub") == 0 && mode_present && family != video) {
                warnings.push_back(
                    "streams.sub.encoder.mode=\"" + mode +
                    "\" 与主码流编码 \"" + video + "\" 不一致");
            }
            std::string rc;
            if (rc_present) {
                rc = lower_ascii(rc_raw);
                /* rc_mode 是单一真源：与旧 mode 后缀不一致时静默以 rc_mode 为准
                 * （分层合并时 mode 常来自低优先级层，告警会误报）。 */
            } else if (mode_present) {
                rc = rc_mode_of_mode(mode);
                if (rc.empty()) {
                    rc = "cbr";
                }
            } else {
                rc = "cbr";
            }
            const std::string prefix = (family == "h265") ? "H265_" : "H264_";
            set_stream_mode(st, prefix + upper_ascii(rc));
            set_stream_rc_mode(st, rc);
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
        "signaling", "push", "web", "onvif", "gb28181", "events",
        "device", "time", "alarm", "image",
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
        "mode", "rc_mode", "width", "height", "fps", "bitrate_kbps", "svc",
    };
    static const std::set<std::string> encoder = {
        "mode", "rc_mode", "width", "height", "fps", "bitrate_kbps", "svc",
    };
    static const std::set<std::string> osd = {
        "enable", "x", "y", "font_size",
        "name_x", "name_y",
        "show_name", "name", "show_date", "show_week", "show_time", "color",
    };
    static const std::set<std::string> device_info = {"name", "number"};
    static const std::set<std::string> time = {
        "timezone", "ntp_enable", "ntp_server", "sync_interval_sec",
    };
    static const std::set<std::string> alarm = {"sound_enable"};
    static const std::set<std::string> image = {
        "brightness", "contrast", "saturation", "sharpness",
        "exposure_mode", "anti_flicker", "exposure_ms", "gain_db",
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
        "send_detections", "detections_enable",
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
    static const std::set<std::string> onvif = {
        "enable", "user", "password", "manufacturer", "model",
        "firmware_version", "serial_number", "hardware_id", "hostname",
        "scopes", "streams", "default_width", "default_height",
        "default_fps", "default_bitrate_kbps", "discovery",
    };
    static const std::set<std::string> gb28181 = {
        "enable", "device_id", "channel_id", "server_id", "server_addr",
        "server_port", "local_port", "domain", "user", "password",
        "device_name", "manufacturer", "model", "app", "stream",
        "keepalive_sec", "expires", "rtp_port_min", "rtp_port_max",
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
    if (path == "device") return &device_info;
    if (path == "time") return &time;
    if (path == "alarm") return &alarm;
    if (path == "image") return &image;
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
    if (path == "onvif") return &onvif;
    if (path == "gb28181") return &gb28181;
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

} // namespace detail
} // namespace ipc_mini::config
