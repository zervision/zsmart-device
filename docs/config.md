# zsmart-device 配置参考

> 配套设计文档：[config-refactor-plan.md](config-refactor-plan.md)
> 排查配置：`zsmart-device --check-config --config-dir <etc 目录>`（只加载校验，不启动设备）

---

## 1. 文件分层与加载顺序

```
etc/
├── config.json          ★ 唯一入口（薄）：profile + 必改项 + 部署差异
├── profiles/
│   ├── security.json      场景：安防推荐（H264/AAC/录像开）
│   └── smart_home.json    场景：智能家居推荐（H265/G711/录像关）
├── advanced.json          高级项：WebRTC / 信令 / 推流 / Web / 事件规则（日常不动）
├── runtime_overrides.json 管理台 / REST API 写回（自动生成，优先级最高）
└── iq/<SENSOR>/           厂商 IQ 画质参数（如 iq/SC4336P/，非 JSON，缺失则回退 ISP 默认参数）
```

> **ISP 画质（IQ）**：VI/ISP 初始化完成后，设备按 `etc/iq/<sensor.name>/` 目录加载海思 SDK
> scene_auto 参数（`config_cfgaccess_hd.ini` + `config_scenemode.ini` +
> `config_product_scene_4m15_linear.ini` / `_ir.ini`），一次性下发 sharpen / demosaic /
> nr / 3dnr / gamma / ldci / drc / ccm / saturation / csc / dehaze / ae route 等静态参数，
> 并启动 scene_auto 动态线程按 ISO/曝光切换（暗光降噪、gamma、3dnr…）。
> 目录一般直接拷贝 SDK `sample/zero_ipc/rootfs/opt/zero_ipc/scene/param/sensor_<name>/`；
> 注意其中 `bDynamicFps` 需保持 `"0"`（否则 scene_auto 会把帧率/GOP 改成参数文件里的 15fps/60，覆盖配置的 fps）。

加载顺序（**后者覆盖同名键**，未出现的键取上层默认，最终每个键都有值）：

```
advanced.json → profiles/<profile>.json → config.json → runtime_overrides.json
```

- 配置文件支持 **JSONC 注释**：`//` 行注释与 `/* */` 块注释，加载前剥离；字符串里的 `//`（如 `ws://`）不受影响。`_comment` 等 `_` 开头的键会被忽略。
- `--check-config` 会逐段标出每个顶层段的来源层（`advanced` / `profile:xxx` / `ipc_mini` / `runtime_overrides`）。

## 2. 快速开始：标准场景只改三处

`etc/config.json`：

```jsonc
{
  "profile": "security",                  // ① 场景：security | smart_home
  "device_id": "door-1",                  // ② 设备唯一标识
  "signaling": { "url": "ws://<云端IP>:18090/ws" },  // ③ 云端信令地址
  "record": { "directory": "/mnt/sdcard/record" }    //    security 场景录像目录
}
```

- 其余键全部有默认值，不写也能跑。
- 部署前必须替换的占位值用 `CHANGE_ME` 标记，`--check-config` 与启动日志会告警提示。
- 高端场景（改 WebRTC/TURN/事件规则/引擎端口等）才需要改 `etc/advanced.json`。

## 3. 场景标准

| 项 | 安防 `security` | 智能家居 `smart_home` |
|----|----------------|----------------------|
| 主码流 | 1920×1080@25 **H264_CBR** 2048 kbps | 1920×1080@15 **H265_CBR** 1200 kbps |
| 子码流 | 1280×720@15 **H264** 800 kbps | 1280×720@15 **H265** 512 kbps |
| 音频 | **AAC**（回放/平台兼容性最稳） | **G711U**（带宽最省） |
| 录像 | 默认 on（主码流，180s 分片） | 默认 off（按需开启） |
| AI | YOLOv8 on_demand，640×640@1 | 同左 |

**编码单一真源**：场景文件只写顶层 `video_codec`（h264｜h265）与 `audio_codec`（aac｜g711u）各一次；各码流 `encoder.mode`、`audio.codec`、`signaling.video_codec`、`signaling.audio_codec` 由加载器自动派生，不需要也不应该重复写。

优先级（出现冲突时只告警、以更具体的编码器字段为准）：

1. 视频：`streams.main.encoder.mode` > 顶层 `video_codec`（默认 h264）；`signaling.video_codec` 始终跟随设备编码。
2. 音频：`audio.codec` > 顶层 `audio_codec`（默认 G711U）；`signaling.audio_codec` 缺省时派生，显式写 `opus` 等可保留（用于云端协商）。

## 4. 配置书写规范

1. **文件头**：横幅注释 + 三行说明（本文件是什么层 / 通常改哪些 / 加载顺序）。
2. **分块**：`// ── 段名 ────` 分隔线；段内顺序 `enable → 地址/路径 → 数值`。
3. **每键一行注释**：含义 · 取值/单位 · 默认 · 坑/联动。
4. **必改项标 ★**，文件头汇总“通常只需改 N 处”。
5. **占位值统一 `CHANGE_ME`**，真实地址与凭据不入库。
6. 跨字段联动写在内侧（如“分辨率 ≤ sensor 能力”“仅在 xx 场景需要”）。

## 5. 字段参考

`★` = 部署必改；`派生` = 通常不手写，由加载器归一化得到。

### 顶层

| 键 | 类型 / 取值 | 默认 | 说明 |
|----|------------|------|------|
| `profile` | `security` \| `smart_home` | 无（不使用场景层） | 选中 `profiles/<profile>.json`；名称只允许 `[a-z0-9_-]` |
| `device_id` | string | `door-1` | 设备唯一标识；未单独指定时填充 `signaling.device_id` / `webrtc.room` |
| `video_codec` | `h264` \| `h265` | 派生（默认 h264） | 视频编码真源，见 §3 优先级 |
| `audio_codec` | `aac` \| `g711u` | 派生（默认 g711u） | 音频编码真源，见 §3 优先级 |

### `sensor`（必填，profile 提供）

| 键 | 类型 | 默认 | 说明 |
|----|------|------|------|
| `name` | string，必填 | SC4336P | 传感器型号（决定加载的 sensor 驱动） |
| `lane_mode` | int | 0 | MIPI lane 模式 |
| `width` / `height` | int，必填 | 2560 / 1440 | 采集分辨率上限，各码流分辨率不得超过 |
| `fps` | int，必填 | 30 | 采集帧率上限，各码流 fps 不得超过 |
| `wdr` | int | 0 | WDR 模式 |

### `audio`

| 键 | 类型 | 默认 | 说明 |
|----|------|------|------|
| `enable` | bool | false | 启用音频采集/编码 |
| `microphone` | bool | false | 麦克风输入（false=线路输入） |
| `codec` | `AAC` \| `G711U` | G711U | 音频编码；顶层 `audio_codec` 存在且未写本键时派生 |

### `streams.main` / `streams.sub`

| 键 | 类型 | 默认（main / sub） | 说明 |
|----|------|-------------------|------|
| `enable` | bool | true / true | 主码流必须为 true |
| `start` | `boot` \| `on_demand` | boot / on_demand | 开机即出流 / 有订阅才启动 |
| `encoder.mode` | `H264_CBR` \| `H264_AVBR` \| `H265_CBR` \| `H265_AVBR`（sub 另可 `inherit`） | 派生 / inherit | `inherit`=继承主码流编码 |
| `encoder.width` / `height` | int | 1280×720 / 720×480 | 编码分辨率，≤ sensor 能力 |
| `encoder.fps` | int | 15 / 15 | ≤ sensor.fps |
| `encoder.bitrate_kbps` | int | 800 / 1000 | 码率 |
| `encoder.svc` | bool | false | SVC 分层编码 |
| `osd.enable` | bool | true | 时间 OSD 叠加 |
| `osd.x` / `osd.y` | int ≥ 0 | 32 / 32 | OSD 左上角坐标 |
| `osd.font_size` | int > 0 | 32 | OSD 字号 |

> 旧版扁平写法（`streams.main.mode/width/...` 不套 `encoder`）仍兼容。

### `streams.ai`

| 键 | 类型 | 默认 | 说明 |
|----|------|------|------|
| `enable` | bool | false | 启用 AI 识别流 |
| `start` | `boot` \| `on_demand` | on_demand | 按需启动（推荐） |
| `engine` | string | yolov8 | 目前仅支持 `yolov8` |
| `model` | string | — | 模型路径（相对安装根目录），如 `yolov8/yolov8_new_rpn.om` |
| `acl` | string | — | ACL 配置路径，如 `yolov8/acl.json` |
| `width` / `height` | int | 640 / 640 | 推理输入尺寸 |
| `fps` | int | 1 | 推理帧率 |
| `idle_stop_sec` | int 1..60 | 5 | 空闲多少秒后停止推理 |

### `record`

| 键 | 类型 | 默认 | 说明 |
|----|------|------|------|
| `enable` | bool | false | 录像开关（security 场景 profile 默认开；**保存即热生效**） |
| `stream` | `main` \| `sub` | main | 录哪一路（热生效） |
| `format` | `ps` \| `mp4` \| `fmp4` | ps | 录像封装格式（热生效：切换会重启录制任务） |
| `audio` | bool | true | 录像含音频（跟随 `audio.enable`，不单独生效） |
| `segment_sec` | int 5..3600 | 300 | 分片时长 → storage `slot_max_second`（需重启） |
| `retain_sec` | int 0..604800 | 3600 | 保留时长（存储按天回收，向上取整到天）（需重启） |
| `max_bytes_mb` | int 0..8192 | 200 | 总量上限（向上取整到 GB）（需重启） |
| `directory` | string | /mnt/record | 录像目录 → storage `dir`（需重启） |
| `upload_url` | string | 空 | 上传地址（`http://` 开头，可留空） |
| `upload_token` | string | 空 | 上传鉴权 token |

### `webrtc`（advanced.json，旧直连通道）

| 键 | 类型 | 默认 | 说明 |
|----|------|------|------|
| `enable` | bool | true | 启用 WebRTC 预览 |
| `signaling_url` | `ws://`/`wss://` | ws://127.0.0.1:8089/ws | 直连信令地址；接 zsignal 时用 `signaling.url` |
| `signaling_token` | string | 空 | 直连信令 token |
| `room` | string ≤128 | door-1 | 房间名；未写时取顶层 `device_id` |
| `preview` | `main` \| `sub` \| `ai` | sub | 预览流 |
| `send_detections` | bool | true | 未启用统一信令时，检测坐标走 `push.detect_*` 上报 |
| `disable_twcc` | bool | true | 关闭 TWCC 拥塞控制 |
| `rolling_buffer_sec` | int 0..30 | 1 | 关键帧滚动缓存 |
| `expected_bitrate_kbps` | int > 0 | 1000 | 期望码率 |
| `max_viewers` | int 1..3 | 3 | 最大观看数 |
| `ice_servers[]` | `{urls, username?, credential?}` | 空 | STUN/TURN 列表 |

### `signaling`（advanced.json，统一 zsignal 信令）

| 键 | 类型 | 默认 | 说明 |
|----|------|------|------|
| `enable` | bool | false（advanced 中 true） | 启用统一信令按需推流 |
| `url` | `ws://`/`wss://` | 空（入口写） | ★ 云端信令地址 |
| `token` | string | 空 | 共享鉴权 token |
| `device_id` | string ≤128 | door-1 | 未写时取顶层 `device_id` |
| `app` | string | live | 应用名 |
| `streams` | string[] 1..4 | `["main"]` | 上报给云端的流列表 |
| `video_codec` | 派生 | h264 | 跟随设备编码，不允许矛盾 |
| `audio_codec` | 派生 | opus | 缺省由 `audio_codec` 派生；显式 `opus` 可保留 |
| `ai_detect` | bool | true | AI 检测框事件转发总开关 |
| `heartbeat_sec` | int 0..3600 | 0 | 应用层心跳（0=zsignal 默认） |
| `tls_verify` | bool | false | 校验服务端证书 |
| `ca_file` | string | 空 | CA 证书路径 |
| `engine.url` | `http://` ≤512 | http://127.0.0.1:18090 | 本地媒体引擎控制地址 |
| `engine.secret` | string | 空 | 本地引擎密钥 |
| `engine.app` / `engine.stream` | string | live / main | 本地引擎入流 app/stream |
| `engine.rtp_port` | int 1..65535 | 18554 | 本地 RTP-PS 收流端口（仅回环） |
| `engine.pt` | int | 96 | RTP payload type |

### `push`（advanced.json，旧 RTP-PS + 检测上报端点）

| 键 | 类型 | 默认 | 说明 |
|----|------|------|------|
| `host` / `port` | string / int 0..65535 | 127.0.0.1 / 0 | 收流目标；`port=0` 只打日志 |
| `app` / `stream` | string | live / main | 目标 app/stream |
| `stream_id` | int 0..2 | 由 `stream` 名推导 | main=0 sub=1 ai=2 |
| `ssrc` | uint | 1514995713 | RTP SSRC |
| `detect_host` / `detect_port` | string / int 0..65535 | 127.0.0.1 / 0 | 检测坐标上报端点；0=关闭 |

### `web`（advanced.json，内嵌管理台）

| 键 | 类型 | 默认 | 说明 |
|----|------|------|------|
| `enable` | bool | true | 启用管理台 |
| `port` | int 1..65535 | 80 | HTTP 端口 |
| `www` | string | www | 静态页目录（相对安装根目录） |
| `user` / `password` | string | 空 | 非空时 REST API 要求 HTTP Basic 鉴权 |

### `events[]`（advanced.json，事件规则）

| 键 | 类型 | 默认 | 说明 |
|----|------|------|------|
| `name` | string | 空 | 规则名（进告警事件） |
| `type` | `intrusion` \| `line_cross` | intrusion | 区域入侵 / 越界 |
| `polygon` | `[[x,y],…]` 归一化 0..1 | — | 入侵区域，至少 3 个点 |
| `min_dwell_ms` | int | 2000 | 区域内驻留多久才触发 |
| `line_a` / `line_b` | `[x,y]` | — | 越界线两端点 |
| `direction` | 0 \| 1 \| 2 | 0 | 0=双向 1=a→b 2=b→a |
| `classes` | int[] | 空=全部 | YOLO 类别过滤，0=person |

## 6. 校验、告警与诊断

- 启动时加载并**严格校验**：未知键、非法枚举、越界、跨字段矛盾（分辨率/fps 超过 sensor、`record.stream` 非法、AI 文件不存在等）都会给出**带字段路径**的错误或告警。
- 告警不阻止启动（未知键忽略、占位值提醒、AI 文件缺失提醒）；错误直接退出并打印 `[zsmart] config error: <字段与原因>`。
- `--check-config` 输出：加载顺序 → 顶层段来源 → 告警 → 合并归一化后的生效配置。
- Web 管理台 `GET /api/config` 返回生效配置（`runtime_overrides.json` 存在时优先）；`POST /api/config` 只写入 `runtime_overrides.json`，不改写模板文件与注释；保存后自动重新加载配置并**热应用**，响应 `apply` 字段给出分类结果：
  - `applied`：在线生效（不断流）—— 主/子码流码率、帧率、OSD，音频开关/编码，事件规则 `events`；
  - `restarted`：进程内重建编码管线后生效（短暂断流，进程不退出）—— 分辨率、编码模式（H264/H265、CBR/AVBR）、SVC、子码流开关/启动时机、AI 流参数；
  - `need_restart`：必须重启进程才能生效 —— 传感器/VI 参数（`sensor.*`）、`streams.main.enable`、信令/WebRTC/推流/Web 监听等非设备字段、录像的 `directory/segment_sec/retain_sec/max_bytes_mb`。

录像配置与存储模块的对接：启动时设备进程把 `etc/zms.ini` + JSON `record.*` 合并生成 `etc/runtime_zms.ini`（复制 zms.ini 并重写 `[storage]` 的 `dir / default_format / slot_max_second / retention_days / capacity_gb`），引擎与 storage 模块都读这份文件；录制任务的启停由设备进程调本地引擎 HTTP 接口 `/index/api/storage/record/start|stop?channel=<stream>&format=<1|2|3>` 控制（`record.enable=true` 时还会让喂流插件常驻激活，保证没人看也能录）。

## 7. 旧配置迁移

旧版单文件布局（一个 JSON 含全部 9 段、不选 profile）仍可直接加载，无需修改即可启动。

旧版多文件（`vi.json` / `venc.json` / `aenc.json` / `net_service.json` / `osd.json` / `../yolov8/yolov8.json` / `mp4_save_info.json`）在找不到 `config.json` 时仍会回退读取，但已废弃并在启动时告警；请迁移到 `config.json` + `profiles/`，下个大版本将删除旧回退。

> 入口文件名统一为 `config.json`；旧名 `ipc_mini.json` 不再识别。

| 旧文件 / 旧键 | 新位置 |
|--------------|--------|
| `vi.json` → `sensor1.{name,lane_mode,max_w,max_h,vi_fr,wdr_mode}` | `sensor.{name,lane_mode,width,height,fps,wdr}` |
| `venc.json` → `venc1.*` | `streams.main.encoder.*` |
| `aenc.json` → `aenc1.{enable,is_mic,name}` | `audio.{enable,microphone,codec}` |
| `net_service.json` → `webrtc` | `webrtc` |
| `osd.json` → `time_osd` | `streams.sub.osd` |
| `yolov8/yolov8.json` → `yolov8.{enable,cfg_file,model_file}` | `streams.ai.{enable,acl,model}` |
| `mp4_save_info.json` → `mp4_save.*` | `record.*` |
| `record.file` / `record.dir` | `record.directory` |
| `webrtc.detections_enable` | `webrtc.send_detections` |
| `webrtc.preview_stream_id` | `webrtc.preview`（main/sub/ai） |
