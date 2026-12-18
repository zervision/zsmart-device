/*
 * scene_auto（SDK sample）在 FPN 校正路径里引用 sample_comm_vi_* 两个函数。
 * zsmart-device 不使用 FPN（IQ 参数里 bDynamicFpn = 0），这里提供空实现，
 * 避免把整套 sample_comm_vi.c 拉进固件。
 */
#include "sample_comm.h"

#ifdef __cplusplus
extern "C" {
#endif

td_s32 sample_comm_vi_disable_fpn_correction(ot_vi_pipe vi_pipe,
    sample_vi_fpn_correction_cfg *correction_cfg)
{
    (void)vi_pipe;
    (void)correction_cfg;
    return TD_SUCCESS;
}

td_s32 sample_comm_vi_enable_fpn_correction_for_scene(ot_vi_pipe vi_pipe,
    sample_vi_fpn_correction_cfg *correction_cfg, td_u32 iso,
    sample_scene_fpn_offset_cfg *scene_fpn_offset_cfg, const td_char *dir_name)
{
    (void)vi_pipe;
    (void)correction_cfg;
    (void)iso;
    (void)scene_fpn_offset_cfg;
    (void)dir_name;
    return TD_SUCCESS;
}

#ifdef __cplusplus
}
#endif
