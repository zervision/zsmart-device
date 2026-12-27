/**
 * @file config_parse.cpp
 * @brief 各配置段解析（streams/record/webrtc/signaling/push/web/events）、
 *        分层深合并，以及合并后的 JSON → RuntimeConfig。
 */
#include "config/config_internal.h"

#include "event/rules.h"

#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace ipc_mini::config {
namespace detail {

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
        !optional_string(encoder, encoder_where, "rc_mode", defaults.rc_mode,
                         stream.rc_mode, error) ||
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
        optional_int(object, where, "name_x", -1, osd.name_x, error) &&
        optional_int(object, where, "name_y", -1, osd.name_y, error) &&
        optional_int(object, where, "font_size", 32, osd.font_size, error) &&
        optional_bool(object, where, "show_name", false, osd.show_name, error) &&
        optional_string(object, where, "name", "", osd.name, error) &&
        optional_bool(object, where, "show_date", true, osd.show_date, error) &&
        optional_bool(object, where, "show_week", false, osd.show_week, error) &&
        optional_bool(object, where, "show_time", true, osd.show_time, error) &&
        optional_string(object, where, "color", "white", osd.color, error);
}

bool parse_device_info(const Json::Value& object, const char* where,
                       DeviceInfoConfig& dev, std::string& error)
{
    if (!object.isObject()) {
        error = std::string(where) + " must be an object";
        return false;
    }
    return optional_string(object, where, "name", "", dev.name, error) &&
        optional_string(object, where, "number", "", dev.number, error);
}

bool parse_time_config(const Json::Value& object, const char* where,
                       TimeConfig& time, std::string& error)
{
    if (!object.isObject()) {
        error = std::string(where) + " must be an object";
        return false;
    }
    return optional_string(object, where, "timezone", "CST-8", time.timezone, error) &&
        optional_bool(object, where, "ntp_enable", true, time.ntp_enable, error) &&
        optional_string(object, where, "ntp_server", "ntp.aliyun.com",
                        time.ntp_server, error) &&
        optional_int(object, where, "sync_interval_sec", 3600,
                     time.sync_interval_sec, error);
}

bool parse_alarm_config(const Json::Value& object, const char* where,
                        AlarmConfig& alarm, std::string& error)
{
    if (!object.isObject()) {
        error = std::string(where) + " must be an object";
        return false;
    }
    return optional_bool(object, where, "sound_enable", false,
                         alarm.sound_enable, error);
}

bool parse_image_config(const Json::Value& object, const char* where,
                        ImageConfig& img, std::string& error)
{
    if (!object.isObject()) {
        error = std::string(where) + " must be an object";
        return false;
    }
    return optional_int(object, where, "brightness", 50, img.brightness, error) &&
        optional_int(object, where, "contrast", 50, img.contrast, error) &&
        optional_int(object, where, "saturation", 50, img.saturation, error) &&
        optional_int(object, where, "sharpness", 50, img.sharpness, error) &&
        optional_string(object, where, "exposure_mode", "auto",
                        img.exposure_mode, error) &&
        optional_string(object, where, "anti_flicker", "50hz",
                        img.anti_flicker, error) &&
        optional_int(object, where, "exposure_ms", 20, img.exposure_ms, error) &&
        optional_int(object, where, "gain_db", 0, img.gain_db, error);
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
        if (item.isMember("username") && !item["username"].isString() &&
            !item["username"].isNull()) {
            error = std::string(where) + "[].username must be a string";
            return false;
        }
        if (item.isMember("credential") && !item["credential"].isString() &&
            !item["credential"].isNull()) {
            error = std::string(where) + "[].credential must be a string";
            return false;
        }
        server.username = item["username"].isString() ? item["username"].asString() : "";
        server.credential = item["credential"].isString() ? item["credential"].asString() : "";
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
        !optional_string(object, where, "signaling_url", "",
                         webrtc.signaling_url, error) ||
        !optional_string(object, where, "signaling_token", "",
                         webrtc.signaling_token, error) ||
        !optional_string(object, where, "room", "ZV-SN16854232", webrtc.room,
                         error) ||
        !optional_string(object, where, "preview", "sub", webrtc.preview,
                         error) ||
        !optional_bool(object, where, "send_detections", true,
                       webrtc.send_detections, error) ||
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
    return optional_string(object, where, "url", "http://127.0.0.1:8080",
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
        !optional_string(object, where, "device_id", "ZV-SN16854232", sig.device_id, error) ||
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
        optional_string(object, where, "user", "admin", web.user, error) &&
        optional_string(object, where, "password", "admin", web.password, error);
}

bool parse_onvif(const Json::Value& object, const char* where,
                 OnvifConfig& o, std::string& error)
{
    if (!object.isObject()) {
        error = std::string(where) + " must be an object";
        return false;
    }
    return optional_bool(object, where, "enable", true, o.enable, error) &&
        optional_string(object, where, "user", "admin", o.user, error) &&
        optional_string(object, where, "password", "admin123", o.password, error) &&
        optional_string(object, where, "manufacturer", "zeroo", o.manufacturer, error) &&
        optional_string(object, where, "model", "ZV-SC4336P", o.model, error) &&
        optional_string(object, where, "firmware_version", "1.0.0", o.firmware_version, error) &&
        optional_string(object, where, "serial_number", "", o.serial_number, error) &&
        optional_string(object, where, "hardware_id", "zsmart", o.hardware_id, error) &&
        optional_string(object, where, "hostname", "", o.hostname, error) &&
        optional_string(object, where, "scopes", "", o.scopes, error) &&
        optional_string(object, where, "streams", "main,sub", o.streams, error) &&
        optional_int(object, where, "default_width", 1920, o.default_width, error) &&
        optional_int(object, where, "default_height", 1080, o.default_height, error) &&
        optional_int(object, where, "default_fps", 25, o.default_fps, error) &&
        optional_int(object, where, "default_bitrate_kbps", 4096,
                     o.default_bitrate_kbps, error) &&
        optional_bool(object, where, "discovery", true, o.discovery, error);
}

bool parse_gb28181(const Json::Value& object, const char* where,
                   Gb28181Config& g, std::string& error)
{
    if (!object.isObject()) {
        error = std::string(where) + " must be an object";
        return false;
    }
    return optional_bool(object, where, "enable", false, g.enable, error) &&
        optional_string(object, where, "device_id", "34020000001320000001",
                        g.device_id, error) &&
        optional_string(object, where, "channel_id", "34020000001320000001",
                        g.channel_id, error) &&
        optional_string(object, where, "server_id", "34020000002000000001",
                        g.server_id, error) &&
        optional_string(object, where, "server_addr", "127.0.0.1", g.server_addr, error) &&
        optional_int(object, where, "server_port", 5060, g.server_port, error) &&
        optional_int(object, where, "local_port", 5060, g.local_port, error) &&
        optional_string(object, where, "domain", "3402000000", g.domain, error) &&
        optional_string(object, where, "user", "34020000001320000001", g.user, error) &&
        optional_string(object, where, "password", "change-me", g.password, error) &&
        optional_string(object, where, "device_name", "ZV-SC4336P", g.device_name, error) &&
        optional_string(object, where, "manufacturer", "zeroo", g.manufacturer, error) &&
        optional_string(object, where, "model", "ZV-SC4336P", g.model, error) &&
        optional_string(object, where, "app", "live", g.app, error) &&
        optional_string(object, where, "stream", "main", g.stream, error) &&
        optional_int(object, where, "keepalive_sec", 60, g.keepalive_sec, error) &&
        optional_int(object, where, "expires", 3600, g.expires, error) &&
        optional_int(object, where, "rtp_port_min", 40000, g.rtp_port_min, error) &&
        optional_int(object, where, "rtp_port_max", 40099, g.rtp_port_max, error);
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

    if (root.isMember("device") &&
        !parse_device_info(root["device"], "device", config.device_info, error)) {
        return false;
    }
    if (root.isMember("time") &&
        !parse_time_config(root["time"], "time", config.time, error)) {
        return false;
    }
    if (root.isMember("alarm") &&
        !parse_alarm_config(root["alarm"], "alarm", config.alarm, error)) {
        return false;
    }
    if (root.isMember("image") &&
        !parse_image_config(root["image"], "image", config.image, error)) {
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
    sub_defaults.rc_mode = "inherit";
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
    /* 管理台预览与云平台共用信令服务：webrtc.signaling_url 留空时沿用 signaling.url */
    if (config.webrtc.signaling_url.empty()) {
        config.webrtc.signaling_url = config.signaling.url;
    }
    if (root.isMember("push") &&
        !parse_push(root["push"], "push", config.push, error)) {
        return false;
    }
    if (root.isMember("web") &&
        !parse_web(root["web"], "web", config.web, error)) {
        return false;
    }
    if (root.isMember("onvif") &&
        !parse_onvif(root["onvif"], "onvif", config.onvif, error)) {
        return false;
    }
    if (root.isMember("gb28181") &&
        !parse_gb28181(root["gb28181"], "gb28181", config.gb28181, error)) {
        return false;
    }
    if (root.isMember("events") &&
        !parse_events(root["events"], "events", config.events, warnings, error)) {
        return false;
    }
    return validate_config(config, error);
}

} // namespace detail
} // namespace ipc_mini::config
