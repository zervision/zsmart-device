#pragma once

#include <string>

namespace ipc_mini::config {

enum class StreamStart { Boot, OnDemand };

inline const char* stream_start_name(StreamStart start)
{
    return start == StreamStart::Boot ? "boot" : "on_demand";
}

inline int stream_id_from_name(const std::string& name)
{
    if (name == "main") {
        return 0;
    }
    if (name == "sub") {
        return 1;
    }
    if (name == "ai") {
        return 2;
    }
    return -1;
}

/**
 * OSD 叠加：时间（日期/时间，左上角）与通道名称（右下角）两块独立定位的叠加层。
 * 位置以像素计；名称位置 name_x/name_y 为负表示自动贴右下角。
 * 字体只有 DejaVuSans（无中文字形），通道名与星期请用 ASCII。
 */
struct TimeOsdConfig {
    bool enable{false};
    int x{32};
    int y{32};
    /** 通道名称位置；默认 -1 = 自动右下角。 */
    int name_x{-1};
    int name_y{-1};
    int font_size{32};
    bool show_name{false};
    std::string name;
    bool show_date{true};
    bool show_week{false};
    bool show_time{true};
    /** 文字颜色：white（白字黑描边）| black（黑字白描边）。 */
    std::string color{"white"};
};

struct EncodedStreamConfig {
    bool enable{true};
    StreamStart start{StreamStart::Boot};
    /**
     * 中性码率控制模式：cbr | avbr（设备能力见 DeviceCapabilities::rc_modes）。
     * 这是配置的单一真源；mode 为兼容旧写法保留的派生值（编码族 + _RC，如 H264_AVBR）。
     */
    std::string rc_mode{"cbr"};
    /** 派生兼容字段：<h264|h265>_<CBR|AVBR>，由归一化按 video_codec + rc_mode 生成。 */
    std::string mode{"H264_CBR"};
    int width{1280};
    int height{720};
    int fps{15};
    int bitrate_kbps{800};
    bool svc{false};
    TimeOsdConfig osd;
};

struct AiStreamConfig {
    bool enable{false};
    StreamStart start{StreamStart::OnDemand};
    std::string engine{"yolov8"};
    std::string model;
    std::string acl;
    int width{640};
    int height{640};
    int fps{1};
    int idle_stop_sec{5};
};

struct StreamsConfig {
    EncodedStreamConfig main;
    EncodedStreamConfig sub;
    AiStreamConfig ai;
};

} // namespace ipc_mini::config
