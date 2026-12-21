#ifndef dev_selfcheck_include_h
#define dev_selfcheck_include_h

#include <string>
#include "dev_std.h"

namespace hisilicon{namespace dev{

/**
 * 启动自检：管线启动完成后汇总各关键环节状态，输出单行摘要。
 *
 * 动机：启动期日志在引擎日志文件就绪前产生，部分失败（VUI / scene_iq）只降级
 * 不阻断，出问题时难定位。这里把关键子系统的最终状态汇总成一行：
 *   selfcheck: vi_isp=ok venc=ok vui=ok scene_iq=ok audio=ok capture=ok
 * 失配项以 fail(...) 呈现，并按严重程度打 INFO/WARN/ERROR。
 */
struct selfcheck_result
{
    bool ok{false};       /**< 关键环节（vi_isp/venc/vui/capture）全部就绪 */
    bool degraded{false}; /**< 关键环节就绪，但存在降级项（scene_iq/audio） */
    std::string summary;  /**< 单行 key=value 摘要 */
};

class selfcheck
{
public:
    /** 在 VI/ISP/VENC/sensor 均已启动后调用；audio_enabled 表示配置期望音频。 */
    static selfcheck_result run(int32_t chn_id,bool audio_enabled);
};

}}//namespace

#endif
