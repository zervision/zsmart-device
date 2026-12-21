#ifndef ZERO_IPC_HISI_3516CV610_DEV_SCENE_IQ_H
#define ZERO_IPC_HISI_3516CV610_DEV_SCENE_IQ_H

#include <string>

#include "ot_common_vi.h"

namespace hisilicon{namespace dev{

/**
 * 厂商 IQ（画质）参数接入。
 *
 * 设备启动时此前只做了 ISP 最小初始化（AE/AWB 注册 + isp_init），
 * 没有任何 PQ 参数下发，图像跑在 libss_mpi_isp 的通用默认值上。
 * 这里接入海思 SDK 的 scene_auto（ot_scene）静态/动态 IQ：
 *   - 上电按 scene 参数文件一次性下发 sharpen / demosaic / nr / 3dnr /
 *     gamma / ldci / drc / ccm / saturation / csc / dehaze / ae route 等；
 *   - 起 ot_scene 的自动线程，按 ISO / 曝光动态切换（暗光降噪、gamma、3dnr…）。
 *
 * 参数文件目录结构（见 etc/iq/<SENSOR_NAME>/）：
 *   config_cfgaccess_hd.ini         模块清单（scene_mode / scene_param_0/1）
 *   config_scenemode.ini            场景模式（pipe / vpss / venc 句柄）
 *   config_product_scene_4m15_linear.ini   IQ 参数（linear 日间）
 *   config_product_scene_4m15_ir.ini       IQ 参数（IR 夜间）
 */
class scene_iq
{
public:
    /** 场景 IQ 当前状态（供启动自检汇总）。 */
    enum class state
    {
        not_started = 0, /**< 尚未调用 start / 已 stop */
        ok,              /**< 参数下发成功，动态调优已启动 */
        disabled,        /**< 无 IQ 目录/入口文件，按 ISP 默认参数运行 */
        failed,          /**< 加载或下发失败，见 last_error() */
    };

    /** 设置 IQ 参数目录（通常 <config_dir>/iq/<sensor_name>）；空则禁用 IQ。 */
    static void set_dir(const std::string& dir);

    /** ISP 初始化完成后调用：加载参数并启动 scene_auto 动态调优线程。 */
    static bool start(ot_vi_pipe pipe);

    /** 停止 ISP 前调用：停掉 scene_auto 动态调优线程并释放。 */
    static void stop();

    static state status();
    /** 最近一次失败的错误码（start 返回 TD_SUCCESS 时为 0）。 */
    static td_s32 last_error();
};

}}//namespace

#endif
