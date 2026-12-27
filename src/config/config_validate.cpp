/**
 * @file config_validate.cpp
 * @brief 生效配置的语义校验：字段范围、码流能力边界、录像/信令/推流/Web 约束。
 */
#include "config/config_internal.h"

#include "device/capabilities.h"

#include <string>

namespace ipc_mini::config {
namespace detail {
namespace {

bool in_list(const std::vector<std::string>& list, const std::string& v)
{
    for (const auto& item : list) {
        if (item == v) {
            return true;
        }
    }
    return false;
}

std::string join_list(const std::vector<std::string>& items)
{
    std::string out;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i > 0) {
            out += " / ";
        }
        out += items[i];
    }
    return out;
}

bool check_stream_caps(const device::DeviceCapabilities& caps,
                       const char* stream_name,
                       const EncodedStreamConfig& st, std::string& error)
{
    const std::string prefix = std::string("streams.") + stream_name + ".encoder";
    const std::string family =
        st.mode.rfind("H265_", 0) == 0 ? "h265" :
        st.mode.rfind("H264_", 0) == 0 ? "h264" : std::string();
    if (family.empty() || !in_list(caps.video_codecs, family)) {
        error = prefix + " 视频编码 \"" + (family.empty() ? st.mode : family) +
                "\" 不支持（设备能力），可选：" + join_list(caps.video_codecs);
        return false;
    }
    if (!in_list(caps.rc_modes, st.rc_mode)) {
        error = prefix + ".rc_mode=\"" + st.rc_mode +
                "\" 不支持（设备能力），可选：" + join_list(caps.rc_modes);
        return false;
    }
    if (st.width > caps.max_width || st.height > caps.max_height) {
        error = std::string("streams.") + stream_name + ".encoder 分辨率 " +
                std::to_string(st.width) + "x" + std::to_string(st.height) +
                " 超过设备能力 " + std::to_string(caps.max_width) + "x" +
                std::to_string(caps.max_height);
        return false;
    }
    if (st.fps > caps.max_fps) {
        error = std::string("streams.") + stream_name + ".encoder.fps=" +
                std::to_string(st.fps) + " 超过设备能力 " +
                std::to_string(caps.max_fps);
        return false;
    }
    return true;
}

} // namespace

/* ── 校验 ──────────────────────────────────────────────────────────────── */

bool validate_config(const RuntimeConfig& config, std::string& error,
                     const device::DeviceCapabilities* device_caps)
{
    /* 无能力声明时按通用保守能力校验（host 单测/未声明适配器保持旧行为） */
    const device::DeviceCapabilities caps =
        device_caps ? *device_caps : device::generic_capabilities();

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
    if (!positive(main.width) || !positive(main.height) ||
        !positive(main.fps) || !positive(main.bitrate_kbps)) {
        error = "streams.main.encoder 的 width/height/fps/bitrate_kbps 必须为正整数";
        return false;
    }
    if (!check_stream_caps(caps, "main", main, error)) {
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
        if (sub.mode == "inherit" || sub.rc_mode == "inherit") {
            error = "streams.sub.encoder 的 inherit 应在归一化阶段解析，不应到达校验";
            return false;
        }
        if (!positive(sub.width) || !positive(sub.height) ||
            !positive(sub.fps) || !positive(sub.bitrate_kbps)) {
            error = "streams.sub.encoder 的 width/height/fps/bitrate_kbps 必须为正整数";
            return false;
        }
        if (!check_stream_caps(caps, "sub", sub, error)) {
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
        if (ai.engine != "yolov8" && ai.engine != "aidetect") {
            error = "streams.ai.engine 仅支持 \"yolov8\" / \"aidetect\"";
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
    if (!webrtc.signaling_url.empty() &&
        (webrtc.signaling_url.size() > 2048 ||
         (webrtc.signaling_url.rfind("ws://", 0) != 0 &&
          webrtc.signaling_url.rfind("wss://", 0) != 0))) {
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
    const auto check_osd = [](const TimeOsdConfig& osd, const char* where,
                              std::string& out) {
        if (!osd.enable) {
            return true;
        }
        if (osd.color != "white" && osd.color != "black") {
            out = std::string(where) + ".color 只能是 white 或 black";
            return false;
        }
        if (osd.name.size() > 64) {
            out = std::string(where) + ".name 不能超过 64 字节";
            return false;
        }
        if (osd.x < 0 || osd.y < 0 || osd.x > 8192 || osd.y > 8192) {
            out = std::string(where) + " 坐标超出范围";
            return false;
        }
        if ((osd.name_x < -1 || osd.name_y < -1 || osd.name_x > 8192 ||
             osd.name_y > 8192)) {
            out = std::string(where) + " 名称坐标超出范围";
            return false;
        }
        if (!osd.show_date && !osd.show_time &&
            !(osd.show_name && !osd.name.empty())) {
            out = std::string(where) + " 至少需要选择一项显示内容";
            return false;
        }
        return true;
    };
    if (!check_osd(main.osd, "streams.main.osd", error) ||
        !check_osd(sub.osd, "streams.sub.osd", error)) {
        return false;
    }

    const auto& time = config.time;
    if (time.timezone.empty() || time.timezone.size() > 64) {
        error = "time.timezone 不能为空且 ≤64 字节（如 CST-8）";
        return false;
    }
    if (time.ntp_enable &&
        (time.ntp_server.empty() || time.ntp_server.size() > 255)) {
        error = "time.ntp_server 不能为空且 ≤255 字节";
        return false;
    }
    if (time.sync_interval_sec < 60 || time.sync_interval_sec > 86400) {
        error = "time.sync_interval_sec 必须在 60..86400";
        return false;
    }
    if (config.device_info.name.size() > 64) {
        error = "device.name 不能超过 64 字节";
        return false;
    }
    if (config.device_info.number.size() > 64) {
        error = "device.number 不能超过 64 字节";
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

    const auto& onvif = config.onvif;
    if (onvif.default_width < 1 || onvif.default_width > 8192 ||
        onvif.default_height < 1 || onvif.default_height > 8192 ||
        onvif.default_fps < 1 || onvif.default_fps > 120 ||
        onvif.default_bitrate_kbps < 1) {
        error = "onvif 默认码流参数非法（宽/高 1..8192，fps 1..120，码率 >=1）";
        return false;
    }

    const auto& gb = config.gb28181;
    if (gb.enable || gb.server_port != 0) {
        if (gb.server_port < 1 || gb.server_port > 65535 ||
            gb.local_port < 1 || gb.local_port > 65535) {
            error = "gb28181.server_port/local_port 必须在 1..65535";
            return false;
        }
    }
    if (gb.rtp_port_min < 1 || gb.rtp_port_max > 65535 ||
        gb.rtp_port_min > gb.rtp_port_max) {
        error = "gb28181.rtp_port_min/max 范围非法";
        return false;
    }
    if (gb.keepalive_sec < 1 || gb.expires < 1) {
        error = "gb28181.keepalive_sec/expires 必须为正";
        return false;
    }

    const auto& img = config.image;
    auto pct_ok = [](int v) { return v >= 0 && v <= 100; };
    if (!pct_ok(img.brightness) || !pct_ok(img.contrast) ||
        !pct_ok(img.saturation) || !pct_ok(img.sharpness)) {
        error = "image 亮度/对比度/饱和度/锐度必须在 0..100";
        return false;
    }
    if (img.exposure_mode != "auto" && img.exposure_mode != "manual") {
        error = "image.exposure_mode 只能是 auto 或 manual";
        return false;
    }
    if (img.anti_flicker != "50hz" && img.anti_flicker != "60hz" &&
        img.anti_flicker != "off") {
        error = "image.anti_flicker 只能是 50hz / 60hz / off";
        return false;
    }
    if (img.exposure_ms < 1 || img.exposure_ms > 1000) {
        error = "image.exposure_ms 必须在 1..1000";
        return false;
    }
    if (img.gain_db < 0 || img.gain_db > 48) {
        error = "image.gain_db 必须在 0..48";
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
    if (streams.sub.rc_mode == "inherit" || streams.sub.rc_mode.empty()) {
        streams.sub.rc_mode = streams.main.rc_mode;
    }
}

} // namespace detail

bool validate_for_device(const RuntimeConfig& config,
                         const device::DeviceCapabilities& caps,
                         std::string& error)
{
    return detail::validate_config(config, error, &caps);
}

} // namespace ipc_mini::config
