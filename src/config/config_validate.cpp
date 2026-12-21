/**
 * @file config_validate.cpp
 * @brief 生效配置的语义校验：字段范围、码流能力边界、录像/信令/推流/Web 约束。
 */
#include "config/config_internal.h"

#include <string>

namespace ipc_mini::config {
namespace detail {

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

} // namespace detail
} // namespace ipc_mini::config
