#pragma once

#include "config/stream_config.h"

#include <cstdint>
#include <string>
#include <vector>

namespace ipc_mini::config {

struct SensorConfig {
    std::string name{"SC4336P"};
    int lane_mode{0};
    int width{2560};
    int height{1440};
    int fps{30};
    int wdr{0};
};

struct AudioConfig {
    bool enable{false};
    bool microphone{false};
    std::string codec{"G711U"};
};

struct RecordConfig {
    bool enable{false};
    std::string stream{"main"};
    int stream_id{0};
    bool audio{true};
    int segment_sec{300};
    int retain_sec{3600};
    int max_bytes_mb{200};
    std::string directory{"/mnt/record"};
    std::string upload_url;
    std::string upload_token;
};

struct WebRtcIceServerConfig {
    std::string urls;
    std::string username;
    std::string credential;
};

struct WebRtcConfig {
    bool enable{true};
    std::string signaling_url{"ws://127.0.0.1:8089/ws"};
    std::string signaling_token;
    std::string room{"door-1"};
    std::string preview{"sub"};
    int preview_stream_id{1};
    bool send_detections{true};
    bool disable_twcc{true};
    int rolling_buffer_sec{1};
    int expected_bitrate_kbps{1000};
    int max_viewers{3};
    std::vector<WebRtcIceServerConfig> ice_servers;
};

/** 本地流媒体引擎（zmedia-fusion）控制参数：按需推流时开启/关闭 WHIP 客户端。 */
struct SignalingEngineConfig {
    std::string url{"http://127.0.0.1:18090"};
    std::string secret;
    std::string app{"live"};
    std::string stream{"main"};
    int rtp_port{18554};
    int payload_type{96};
};

/** 云端 zsignal 信令客户端配置。 */
struct SignalingConfig {
    bool enable{false};
    std::string url;
    std::string token;
    std::string device_id{"door-1"};
    std::string app{"live"};
    std::vector<std::string> streams{"main"};
    std::string video_codec{"h264"};
    std::string audio_codec{"opus"};
    std::string caps_json;
    bool ai_detect{true};
    int heartbeat_sec{0};
    bool tls_verify{false};
    std::string ca_file;
    SignalingEngineConfig engine;
};

struct RuntimeConfig {
    SensorConfig sensor;
    AudioConfig audio;
    StreamsConfig streams;
    RecordConfig record;
    WebRtcConfig webrtc;
    SignalingConfig signaling;
};

bool load_runtime_config(const std::string& config_directory,
                         RuntimeConfig& config,
                         std::string& error);

void resolve_runtime_paths(RuntimeConfig& config,
                           const std::string& install_root);

std::string format_streams_summary(const RuntimeConfig& config);

} // namespace ipc_mini::config
