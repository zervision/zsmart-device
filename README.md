# zsmart-device

zeroo vision 的设备端固件，基于海思 Hi3516CV610。采集、ISP、编码、YOLO 检测和推流封成一套接口，编码流以 RTP-PS 推给 zmedia-fusion，由它承担分发、WebRTC、录像和云端中转。

## 做什么的

让一块 Hi3516CV610 板子变成一台能预览、能检测、能被平台接入的摄像机。设备端只负责采集、编码和推流，传输协议栈复用 zmedia-fusion，不用在板子上再写一遍 GB28181 / ONVIF。

当前适配 Hi3516CV610（arm32 musl）。

## 有什么

- 采集编码：VI / ISP、H.264 / H.265、G.711 音频、OSD 叠加
- 智能检测：YOLOv8 跑 SVP NPU，检测框坐标经 `detection_report` 上报，不二次编码视频
- 传输：`rtp_push_plugin` 推流到 zmedia-fusion；协议是插件，新增协议不改主程序
- 核心抽象：`device_pipeline` / `protocol_plugin` / `resource_profile`，HAL 在 `devices/hisi_3516cv610/`
- 配置：分层 JSONC —— `etc/config.json`（薄入口：`profile` + 必改项）、`etc/profiles/<profile>.json`（场景推荐标准，如 security / smart_home）、`etc/advanced.json`（高级项，日常不动）
- 内嵌 Web 管理台：轻量 HTTP 服务 + 配置 REST API + 离线 SPA（`www/`，无构建、无 CDN）

## 优势

- 采集、编码、AI 检测、推流一个进程，设备端不带传输栈
- 同一份 zmedia-fusion 引擎在云端和板端共用，GB28181 / ONVIF 注册、目录、预览、回放整条链路是通的
- YOLOv8 跑 SVP NPU，检测框坐标单独上报，不二次编码视频
- 协议是插件，加新协议不改主程序
- 配置分层，换场景只改 `profile` 等三行；整包部署带 manifest 校验，避免混装不同次构建的库
- 内嵌离线 Web 管理台，不连外网也能配设备

## 怎么编译

支持三种环境：

| 目标 | 入口 | 说明 |
|---|---|---|
| ARM（Hi3516CV610 生产固件） | Linux 构建机 `./build.sh` | 需要海思 SDK + musl 交叉工具链 |
| Linux x64（单元测试） | `cd tests && cmake --preset linux-x64 && cmake --build --preset linux-x64 && ctest --preset linux-x64` | 只测配置等纯逻辑，不依赖海思 SDK |
| Windows | 在 WSL2 中按 Linux 命令执行 | 不支持原生 MSVC 构建 |

ARM（生产固件）依赖：

- 海思 SDK：`Hi3516CV610_SDK_V1.0.2.0/smp/a7_linux/source`，用 `HISI_SDK_SOURCE` 指定
- 媒体引擎 arm32 产物：同机源码构建 `../zmedia-fusion` 的 `build/arm32`，或用 [zmedia-fusion-pub](https://github.com/zervision/zmedia-fusion-pub) 提供的 SDK（`sdk/<版本>/linux-arm32-hisi/`，含 include / lib / modules）

```bash
# 1) 准备媒体引擎 arm32（源码模式；首次或媒体引擎有改动时）
cd ../zmedia-fusion
cmake --preset linux-arm32-hisi
cmake --build --preset linux-arm32-hisi

# 2) 编译设备端
cd ../zsmart-device
export HISI_SDK_SOURCE=/path/to/Hi3516CV610_SDK_V1.0.2.0/smp/a7_linux/source
./build.sh
# 等价于：cmake --preset linux-arm32-hisi && cmake --build --preset linux-arm32-hisi
```

产物：`build/arm32/zsmart-device`（arm32 musl）。交叉工具链默认在 `/opt/linux/x86-arm/arm-v01c02-linux-musleabi-gcc`，路径不同就改 `build.sh` 里的 `PATH`。

## 怎么用

板端运行：

```bash
/opt/zsmart/zsmart-device --config-dir /opt/zsmart/etc
```

只检查配置、不启动设备：

```bash
/opt/zsmart/zsmart-device --config-dir /opt/zsmart/etc --check-config
```

标准场景只需改 `etc/config.json` 三处：`profile`（`security` 安防 / `smart_home` 智能家居）、`device_id`、`signaling.url`。`push` 段指定 zmedia-fusion 的收流目标。`web` 段开管理台，把 `www/` 拷到 `/opt/zsmart/www`，浏览器访问 `http://<设备IP>/`；`web.user` / `web.password` 非空时 REST API 要求 Basic 鉴权，管理台保存的修改写入 `etc/runtime_overrides.json`，不改模板文件。

部署：板端运行的 `zsmart-device` 和 media-fusion 的 `lib/*.so`、`modules/*.so` 必须来自同一次构建（结构体布局和 ABI 必须一致），不要逐文件手工拷。用整包脚本：

```bash
bash scripts/deploy_nfs.sh deploy /path/to/nfs/zsd   # 成包并整体替换到目标目录
bash scripts/deploy_nfs.sh verify /path/to/nfs/zsd   # 按 manifest 校验 sha256
```

脚本在 `dist/zsd-bundle-<version>/` 生成整包：`zsmart-device`（strip 后）、`lib/`、`modules/`、`manifest.json`（版本、两仓 git 提交、每个文件 sha256）。替换时被覆盖的旧文件备份到同级 `zsd-bak-<时间>/`。媒体产物目录默认 `../zmedia-fusion/build/arm32/bin`，可以用 `--media-bin` 或环境变量 `MEDIA_ROOT` 指定。

板端重启后看日志确认：

- `[zsmart] bundle: version=<v> device=<rev> media=<rev>`：实际运行的是哪一份构建
- `[hisi-device] selfcheck: vi_isp=ok venc=ok vui=ok scene_iq=ok audio=ok capture=ok`：启动自检摘要，关键项失败会显示 `FAILED` / `DEGRADED`

## 目录

- `src/`、`include/` 主程序与公共头文件
- `device_adapter/`、`devices/hisi_3516cv610/` 设备抽象与海思 HAL
- `etc/` 配置（`config.json`、`profiles/`、`advanced.json`）；`www/` 管理台页面
- `tests/` 单元测试；`3rdpart/`、`yolov8/` 第三方与模型文件
- `scripts/deploy_nfs.sh` 整包部署；`build.sh`、`CMakePresets.json` 构建入口

## 许可

MIT，见 [LICENSE](LICENSE)。Copyright (c) 2026 chenqianwu (Zeroo Vision)。
