#ifndef ZERO_IPC_HISI_3516CV610_DEV_LOG_H
#define ZERO_IPC_HISI_3516CV610_DEV_LOG_H

/* zsmart-device: 日志后端由 ztk 迁移到 znet（libs/znet，zn_* 同名宏）。 */
#include <zn/util/log.h>

#define DEV_WRITE_LOG_ERROR(info, ...) zn_error("[hisi-device] " info, ##__VA_ARGS__)
#define DEV_WRITE_LOG_DEBUG(info, ...) zn_debug("[hisi-device] " info, ##__VA_ARGS__)
#define DEV_WRITE_LOG_INFO(info, ...)  zn_info("[hisi-device] " info, ##__VA_ARGS__)
#define DEV_WRITE_LOG_WARN(info, ...)  zn_warn("[hisi-device] " info, ##__VA_ARGS__)
#define DEV_WRITE_LOG_FATAL(info, ...) zn_error("[hisi-device] FATAL: " info, ##__VA_ARGS__)

#endif
