#pragma once

#include "config/stream_config.h"
#include "dev_osd.h"

namespace ipc_mini::device_adapter {

/** config::TimeOsdConfig → 设备层 time_osd_options（唯一映射点）。 */
inline hisilicon::dev::time_osd_options make_time_osd(
    const config::TimeOsdConfig& osd)
{
    hisilicon::dev::time_osd_options opt;
    opt.enable = osd.enable;
    opt.x = osd.x;
    opt.y = osd.y;
    opt.name_x = osd.name_x;
    opt.name_y = osd.name_y;
    opt.font_size = osd.font_size;
    opt.show_name = osd.show_name;
    opt.name = osd.name;
    opt.show_date = osd.show_date;
    opt.show_week = osd.show_week;
    opt.show_time = osd.show_time;
    opt.color = osd.color;
    return opt;
}

/** 在线 OSD 是否需要重建（决定热应用走 applied 还是忽略）。 */
inline bool time_osd_equal(const config::TimeOsdConfig& a,
                           const config::TimeOsdConfig& b)
{
    return a.enable == b.enable && a.x == b.x && a.y == b.y &&
        a.name_x == b.name_x && a.name_y == b.name_y &&
        a.font_size == b.font_size && a.show_name == b.show_name &&
        a.name == b.name && a.show_date == b.show_date &&
        a.show_week == b.show_week && a.show_time == b.show_time &&
        a.color == b.color;
}

} // namespace ipc_mini::device_adapter
