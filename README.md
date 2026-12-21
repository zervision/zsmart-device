# zeroo-smart-device

**智能物联（AIoT）基于华为海思 SoC 的智能设备开发工具箱**

设计文档：[zdevice 文档](../zdesign/zdevice/README.md)；代码仓不含设计文档。

让嵌入式智能设备集成开发变得简单，SoC 流水线统一抽象，媒体能力统一到 zeroo-media-fusion，图像智能配套自动训练与优化。

![zeroo-smart-device 在整体架构中的位置（设备层）](assets/zeroo-smart-device.jpeg)

---

## zeroo-smart-device 有什么

设备端固件与开发工具箱，当前适配 Hi3516CV610。把海思的采集/ISP/编码/YOLO 管线封成一套抽象接口，编码流以 RTP-PS 推给 zeroo-media-fusion，由它承担 WebRTC/分发/录像/云端中转；设备端不再自带传输栈。

- 核心抽象：`device_pipeline` / `protocol_plugin` / `resource_profile`，HAL 在 `devices/hisi_3516cv610/`
- 采集编码：VI/ISP、H.264/H.265、G.711 音频，OSD 叠加
- 智能：YOLOv8 跑 SVP NPU，检测框坐标走 `detection_report` 上报，不二次编码视频
- 传输：`rtp_push_plugin` 推流（P1 启用），与上报一样是插件，新增协议不改主程序
- 配置：分层 JSONC —— `etc/config.json`（薄入口：`profile` + 必改项）+ `etc/profiles/<profile>.json`（场景推荐标准）+ `etc/advanced.json`（高级项，日常不动）；完整字段说明见 zdesign 文档仓库 [zdevice/01-配置体系.md](../zdesign/zdevice/01-配置体系.md)
- 内嵌 Web 管理台：轻量 HTTP 服务 + 配置 REST API + 离线 SPA（`www/`，无构建、无 CDN）

## 编译和构建

在 HiSilicon 构建机上交叉编译。需要海思 SDK；zmedia-fusion 与本仓同级（提供 zbase/znet，默认 `../zmedia-fusion/libs`，可用 `-DZSMART_LIBS_ROOT=` 覆盖）。

```bash
export HISI_SDK_SOURCE=/path/to/Hi3516CV610_SDK/smp/a7_linux/source
./build.sh
```

`build.sh` 用 `cmake/hisilicon-musl.cmake` 工具链做 Release 构建到 `build/`，产物 `build/zsmart-device`（arm musl）。

## 运行（板端）

```bash
/opt/zsmart/zsmart-device --config-dir /opt/zsmart/etc
```

排查配置（只加载校验、打印生效配置与来源，不启动设备）：

```bash
/opt/zsmart/zsmart-device --config-dir /opt/zsmart/etc --check-config
```

标准场景只需改 `etc/config.json` 三处：`profile`（security 安防 / smart_home 智能家居）、`device_id`、`signaling.url`。

`push` 段指定 zmedia-fusion 的收流目标；`web` 段开管理台，`www/` 拷到 `/opt/zsmart/www`，浏览器访问 `http://<设备IP>/`。`web.user/password` 非空时 REST API 要求 HTTP Basic 鉴权；管理台保存的修改写入 `etc/runtime_overrides.json`，不改写模板文件。

## 部署（板端）

板端需要 `zsmart-device` 与 media-fusion 的 `lib/*.so`、`modules/*.so` 来自**同一次构建**（配置结构体/ABI 必须一致），不要逐文件手工拷贝。用整包脚本一步到位：

```bash
# 先构建两仓（zeroo-smart-device ./build.sh；zeroo-media-fusion arm32）
bash scripts/deploy_nfs.sh deploy /home/youyan/nfs/zsd   # 成包并整体替换
bash scripts/deploy_nfs.sh verify /home/youyan/nfs/zsd   # 按 manifest 校验 sha256
```

脚本在 `dist/zsd-bundle-<version>/` 生成整包：`zsmart-device`（strip 后）、`lib/`、`modules/` 与 `manifest.json`（版本、两仓 git 提交、每个文件的 sha256）；替换时把目标目录里被覆盖的文件备份到同级 `zsd-bak-<时间>/`。板端重启后日志里会出现：

- `[zsmart] bundle: version=<v> device=<rev> media=<rev>`：确认实际运行的是哪一份构建；
- `[hisi-device] selfcheck: vi_isp=ok venc=ok vui=ok scene_iq=ok audio=ok capture=ok`：启动自检摘要（关键项失败为 `FAILED`/`DEGRADED`）。
