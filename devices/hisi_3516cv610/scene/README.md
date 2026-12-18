# scene_auto（厂商 IQ 画质参数下发 + 动态调优）

拷贝自海思 SDK：`Hi3516CV610_SDK_V1.0.2.0/smp/a7_linux/source/mpp/sample/`，
版权归原厂（各文件 license 头保留）。仅作最小集合存档，供 `dev_scene_iq.cpp`
在 ISP 初始化后加载 `etc/iq/<sensor>/` 的 PQ 参数并跑动态调优线程。

| 仓库路径 | SDK 原路径 |
|---|---|
| `include/ot_scene*.h` | `scene_auto/include/` |
| `core/ot_scene.c`, `core/ot_scene_setparam.c`, `core/scene_setparam_inner.{c,h}` | `scene_auto/src/core/` |
| `sample/scene_loadparam.{c,h}` | `scene_auto/src/sample/` |
| `common/ot_confaccess.{c,h}`, `common/ot_scenecomm.h`, `common/sample_comm.h` | `common/` |

改动说明（相对原厂）：

- `sample_comm.h` 原样保留；原厂 `sample_comm_vi_enable_fpn_correction_for_scene` /
  `sample_comm_vi_disable_fpn_correction` 由 `dev_scene_comm_stub.c` 提供空实现
  （FPN 未启用）。
- 其余文件未改动，升级 SDK 时可直接整体替换后 diff 对比。

参数文件（`config_cfgaccess_hd.ini` 等）见 `etc/iq/SC4336P/`。
