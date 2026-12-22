#pragma once

#include <string>

namespace ipc_mini::device {

/**
 * 编码参数（读写共用，供设备命令通道 / 协议模块使用）。
 * 写入时：字符串为空、整数为 0 表示该项不改；读取时全部尽可能填满。
 */
struct EncoderParams {
    std::string codec;   /**< "H264" / "H265" */
    int width{0};
    int height{0};
    int fps{0};
    int bitrate_kbps{0};
    int gov_length{0};   /**< GOP 长度（帧）；0 = 未上报 */
    std::string rc_mode; /**< "cbr" / "avbr" */
};

} // namespace ipc_mini::device
