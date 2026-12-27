#pragma once

#include "config/stream_config.h"
#include "device/capabilities.h"
#include "event/rules.h"

#include <cstdint>
#include <map>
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

/** 设备信息（管理台展示用，不影响媒体管线）。 */
struct DeviceInfoConfig {
    std::string name;
    std::string number;
};

/** 系统时间（时区 + NTP 自动校时）。 */
struct TimeConfig {
    /** POSIX TZ 字符串（如 CST-8、UTC0）。 */
    std::string timezone{"CST-8"};
    bool ntp_enable{true};
    std::string ntp_server{"ntp.aliyun.com"};
    /** 自动校时周期（秒）。 */
    int sync_interval_sec{3600};
};

/** 图像调节与曝光（用户面向的 ISP 参数，在线生效）。 */
struct ImageConfig {
    /** 亮度/对比度/饱和度/锐度：0..100，50 为中性默认。 */
    int brightness{50};
    int contrast{50};
    int saturation{50};
    int sharpness{50};
    /** 曝光模式：auto（自动）| manual（手动，曝光时间 + 增益固定）。 */
    std::string exposure_mode{"auto"};
    /** 防闪烁：50hz | 60hz | off。 */
    std::string anti_flicker{"50hz"};
    /** 手动曝光时间（毫秒，1..1000；最终受帧间隔上限约束）。 */
    int exposure_ms{20};
    /** 手动增益（dB，0..48）。 */
    int gain_db{0};
};

/** 报警联动。 */
struct AlarmConfig {
    /** 事件触发本地声音报警（经板载扬声器播放提示音）。 */
    bool sound_enable{false};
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
    /** 录像封装格式：ps | mp4 | fmp4。 */
    std::string format{"ps"};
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
    std::string room{"ZV-SN16854232"};
    std::string preview{"sub"};
    int preview_stream_id{1};
    bool send_detections{true};
    int rolling_buffer_sec{1};
    int expected_bitrate_kbps{1000};
    int max_viewers{3};
    std::vector<WebRtcIceServerConfig> ice_servers;
};

/** 本地流媒体引擎（zmedia-fusion）控制参数：按需推流时开启/关闭 WHIP 客户端。 */
struct SignalingEngineConfig {
    std::string url{"http://127.0.0.1:8080"};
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
    std::string device_id{"ZV-SN16854232"};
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

/** 推流目标（旧 RTP-PS 通道）+ 检测坐标上报端点（push 段）。port=0 时只打日志。 */
struct PushConfig {
    std::string host{"127.0.0.1"};
    int port{0};
    std::string app{"live"};
    std::string stream{"main"};
    int stream_id{0};
    uint32_t ssrc{0x5A4D0001u};
    std::string detect_host{"127.0.0.1"};
    int detect_port{0};
};

/** 内嵌 Web 管理台（web 段）。 */
struct WebConfig {
    bool enable{true};
    int port{80};
    std::string www{"www"};
    /** 管理台登录账号：默认 admin/admin（写在配置里，页面不可改）。 */
    std::string user{"admin"};
    std::string password{"admin"};
};

/** ONVIF 设备端（写入 zms ini 的 [onvif] 段）。 */
struct OnvifConfig {
    bool enable{true};
    std::string user{"admin"};
    std::string password{"admin123"};
    std::string manufacturer{"zeroo"};
    std::string model{"ZV-SC4336P"};
    std::string firmware_version{"1.0.0"};
    std::string serial_number;
    std::string hardware_id{"zsmart"};
    std::string hostname;
    std::string scopes;
    std::string streams{"main,sub"};
    int default_width{1920};
    int default_height{1080};
    int default_fps{25};
    int default_bitrate_kbps{4096};
    bool discovery{true};
};

/** GB28181 设备端（写入 zms ini 的 [gb28181] 段）。 */
struct Gb28181Config {
    bool enable{false};
    std::string device_id{"34020000001320000001"};
    std::string channel_id{"34020000001320000001"};
    std::string server_id{"34020000002000000001"};
    std::string server_addr{"127.0.0.1"};
    int server_port{5060};
    int local_port{5060};
    std::string domain{"3402000000"};
    std::string user{"34020000001320000001"};
    std::string password{"change-me"};
    std::string device_name{"ZV-SC4336P"};
    std::string manufacturer{"zeroo"};
    std::string model{"ZV-SC4336P"};
    std::string app{"live"};
    std::string stream{"main"};
    int keepalive_sec{60};
    int expires{3600};
    int rtp_port_min{40000};
    int rtp_port_max{40099};
};

struct RuntimeConfig {
    /** 场景名（profiles/<profile>.json）；空=未使用场景层。 */
    std::string profile;
    /** 设备唯一标识：未单独配置时填充 signaling.device_id / webrtc.room。 */
    std::string device_id{"ZV-SN16854232"};
    /** 生效的视频编码（h264 | h265），由各码流编码模式与顶层 video_codec 归一化得到。 */
    std::string video_codec{"h264"};
    /** 生效的音频编码（aac | g711u），由 audio.codec 与顶层 audio_codec 归一化得到。 */
    std::string audio_codec{"g711u"};
    SensorConfig sensor;
    DeviceInfoConfig device_info;
    TimeConfig time;
    AlarmConfig alarm;
    ImageConfig image;
    AudioConfig audio;
    StreamsConfig streams;
    RecordConfig record;
    WebRtcConfig webrtc;
    SignalingConfig signaling;
    PushConfig push;
    WebConfig web;
    OnvifConfig onvif;
    Gb28181Config gb28181;
    std::vector<zsmart::event::Rule> events;
};

/** 配置加载诊断：用于 --check-config 与告警输出。 */
struct ConfigDiagnostics {
    /** 按加载顺序记录的实际读取文件。 */
    std::vector<std::string> files;
    /** 未知键、占位值、废弃回退等告警（不阻止启动）。 */
    std::vector<std::string> warnings;
    /** 点分键路径 -> 来源层（advanced / profile:<name> / config / runtime_overrides）。 */
    std::map<std::string, std::string> sources;
    /** 合并归一化后的生效 JSON（Web GET /api/config 与 --check-config 使用）。 */
    std::string effective_json;
};

/**
 * 加载配置。分层顺序（后者覆盖同名键）：
 *   advanced.json → profiles/<profile>.json → config.json → runtime_overrides.json
 * 未找到 config.json 时回退旧版多文件配置（已废弃，会写入告警）。
 */
bool load_runtime_config(const std::string& config_directory,
                         RuntimeConfig& config,
                         std::string& error,
                         ConfigDiagnostics* diagnostics = nullptr);

/**
 * 读取分层合并（advanced → profile → config → runtime_overrides）后的生效 JSON。
 * runtime_overrides.json 只是相对基线的最小 diff，不能直接当完整配置返回；
 * Web GET /api/config 等展示场景应使用本函数。
 */
bool load_effective_json(const std::string& config_directory,
                         std::string& effective_json,
                         std::string& error);

/**
 * 按设备能力重新校验配置（启动拿到 pipeline 能力后调用）。
 * load_runtime_config 内部按通用能力校验；设备能力可能更严（分辨率/帧率/编码模式）。
 */
bool validate_for_device(const RuntimeConfig& config,
                         const device::DeviceCapabilities& caps,
                         std::string& error);

/** 把 ai.model / ai.acl / record.directory / web.www 的相对路径解析到安装根目录。 */
void resolve_runtime_paths(RuntimeConfig& config,
                           const std::string& install_root);

std::string format_streams_summary(const RuntimeConfig& config);

/**
 * 计算 runtime_overrides.json 的最小 diff：effective_json 相对
 * 「不含 overrides 的分层基线（advanced → profile → config）」的叶子差异。
 * 派生字段（video_codec/audio_codec/…/encoder.mode）不写入 diff，下次加载会重新派生。
 * 基线无法读取时返回 false（调用方应回退为写整份配置）。
 */
bool compute_overrides_diff(const std::string& config_directory,
                            const std::string& effective_json,
                            std::string& overrides_json, std::string& error);

/** --check-config 输出：加载顺序、段来源、告警与生效配置。 */
std::string format_config_diagnostics(const ConfigDiagnostics& diagnostics);

} // namespace ipc_mini::config
