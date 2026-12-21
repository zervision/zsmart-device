/**
 * @file config_legacy.cpp
 * @brief 旧版多文件配置（vi.json / venc.json / aenc.json / net_service.json / ...）加载。
 *        已废弃，仅在缺少 config.json 时作为回退。
 */
#include "config/config_internal.h"

#include <string>

namespace ipc_mini::config {
namespace detail {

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

} // namespace detail
} // namespace ipc_mini::config
