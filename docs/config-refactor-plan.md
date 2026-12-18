# zeroo-smart-device 配置体系改造计划

> 状态：**P1–P4 已实施（2026-12-18）**，P5（删除旧多文件回退）待后续版本。实施结果见文末“8. 实施记录”。
> 字段参考已落地为 [config.md](config.md)。
> 参照物：[zeroo-media-fusion `conf/`](../zeroo-media-fusion/conf/) 的配置组织方式。
> 目标一句话：**标准场景改三处就能跑；高级场景才动高级配置；每个键都能在文档里查到含义、默认值、范围和坑。**

---

## 1. 为什么要改（现状问题）

当前配置实体只有 `etc/ipc_mini.json`（155 行）、`yolov8/acl.json`（空壳），README 只有一句段清单，而**配置的解析分散在 4 处代码里**：

| # | 问题 | 位置 |
|---|------|------|
| 1 | `ipc_mini.json` 被整体校验解析一次后，`push` / `events` / `web` 又在 `main.cpp` 各自 `ifstream + Json::Reader` 重读，静默回退默认 —— 字段没有单一 schema，拼错键名无告警 | `src/config/runtime_config.cpp`、`src/app/main.cpp` `load_push_target` / `load_rules` / `load_web_config` |
| 2 | **新旧双轨**：找不到 `ipc_mini.json` 会回退读 `vi.json / venc.json / aenc.json / net_service.json / osd.json / ../yolov8/yolov8.json / mp4_save_info.json` 7 个文件，这些文件仓库里一个都没有，只活在代码中 | `src/config/runtime_config.cpp` `load_legacy_files` |
| 3 | 隐形配置散在代码里：`zms.ini`（`etc/` 下不存在）、`/opt/zero_mini` `/opt/ipc_mini` 路径改写、`yolov8/` `fonts/` `www/` `modules/` 隐式约定 | `src/app/main.cpp`、`src/config/runtime_config.cpp` |
| 4 | 路径规则不统一：`record.directory` 绝对路径、`ai.model/acl` 相对路径、`web.www` 相对路径，只有 ai 两项做路径解析 | `resolve_runtime_paths` |
| 5 | JSON 原生不能写注释，155 行仅 3 个 `_comment`；枚举取值（`H264_CBR`、`inherit`、`boot/on_demand`、`preview`）、`webrtc` 旧通道 vs `signaling` 新通道的启用关系，只能翻 C++ 才发现 | `etc/ipc_mini.json`、`include/config/*.h` |
| 6 | README 段清单与实际不符：写了 5 段，实际顶层 9 段（含 `audio / record / webrtc / signaling / events`） | `README.md` |
| 7 | Web API 保存用 `Json::StyledWriter` 整文件重写，注释/键序/格式全被抹掉 —— 注释文档化之路被堵死 | `src/web/config_api.cpp` |
| 8 | **推荐标准没有落地**：“主码流 1920×1080 / 子码流 1280×720”、“安防 H264+AAC / 智能家居 H265+G711” 只存在于口头；固件默认值和现有 `etc` 都与推荐不一致 | `etc/ipc_mini.json`、`include/config/stream_config.h` |
| 9 | **编码 4 个键各说各话**：`audio.codec`、`streams.*.encoder.mode`、`signaling.video_codec`、`signaling.audio_codec`，可配出彼此矛盾的组合且不报错 | `include/config/runtime_config.h` |
| 10 | **流两套身份**：流名 `main/sub/ai` 与流号 `0/1/2` 在 `push.stream_id`、`webrtc.preview`、`signaling.streams[]`、`signaling.engine.stream`、`record.stream` 五处各自推导 | `include/config/runtime_config.h` |
| 11 | **推流路径四组键并存**：`webrtc` / `signaling` / `signaling.engine` / `push`，靠 `signaling.enable` 分支决定生效，注释只写“方案B”“旧通道” | `src/app/main.cpp` |
| 12 | **场景差异全靠手改**：安防 vs 智能家居要人工改十几项，没有 profile/场景概念，极易漏改 | `etc/ipc_mini.json` |
| 13 | 校验薄弱、错误无定位：未知键静默忽略；`configuration contains unsupported mode, URL, stream, or numeric value` 不指明键；分辨率/fps 超 sensor、preview 指向未启用流、模型文件缺失、`CHANGE_ME` 未替换都不查 | `src/config/runtime_config.cpp` `validate_config` |
| 14 | 没有“生效配置”视图，合并/默认后的最终结果只能靠启动日志那一行 summary | `format_streams_summary` |

---

## 2. 参照规范（从 media-fusion `conf/` 提炼）

| 规范 | media-fusion 做法 | 本仓如何落地 |
|------|------------------|-------------|
| **薄入口** | 每种部署形态一份 ~20 行入口文件，文件头写明“通常只需要改三处”，其余键都有默认 | `etc/ipc_mini.json` 只写 `profile` + 必改三处 + 部署差异 |
| **分层 include** | 高级项集中 `adv_config.ini`，入口 `[include]` 引入，先加载高级、入口覆盖同名键 | `advanced.json → profiles/<profile>.json → ipc_mini.json → runtime_overrides.json` 四层合并 |
| **分块注释** | 文件头横幅；段前 `# ── 主题 ──` 分隔线；每键一行写含义/范围/默认/坑 | 配置文件支持 JSONC 注释，按同一规范书写 |
| **必改项标 ★** | 一眼看出部署必改项；占位值统一示例，真实凭据不入库 | ★ 标在 `profile / device_id / signaling.url` 等项上 |
| **联动关系写明** | 写清哪两处必须同步（如 `[auth] enable` 与平台 `url_sign_enable`） | 写清 `video_codec/audio_codec` 单一真源派生、`signaling.enable` 切换路径等 |

---

## 3. 目标形态

### 3.1 文件分层

```
etc/
├── config.json          # ★ 唯一入口（薄）：profile + 必改三处 + 覆盖项，20~30 行
├── profiles/
│   ├── security.json      # 安防推荐：1920×1080 H264 + 1280×720 H264，AAC，录制 on
│   └── smart_home.json    # 智能家居：1920×1080 H265 + 1280×720 H265，G711U，录制 off
├── advanced.json          # 高级项：webrtc/turn/signaling 调优、网络、events 模板（对应 adv_config.ini）
└── runtime_overrides.json # 管理台 / REST API 写回的唯一目标；模板文件永远不被改写
```

### 3.2 加载与覆盖规则

```
advanced.json（全局默认）
  → profiles/<profile>.json（场景推荐值）
    → config.json（部署差异，覆盖同名键）
      → runtime_overrides.json（运行期 Web 修改，最高优先级）
```

- 每层**只写与本层关注点不同的键**，未出现的键取上层默认，最终任何键都有值。
- 同名键**后者覆盖前者**（对齐 media-fusion 的加载顺序）。
- 生效值需能追溯来源（advanced / profile / ipc_mini / runtime_overrides）。

### 3.3 入口文件示意

```jsonc
// ═══════════════════════════════════════════════════════════════
// zsmart-device · 设备配置入口
// 通常只需改三处：profile / device_id / signaling.url
// 其余键全部有默认，不写也能跑；高级项在 etc/advanced.json
// 加载：advanced → profiles/<profile> → 本文件 → runtime_overrides
// ═══════════════════════════════════════════════════════════════
{
  "profile": "security",          // security=安防(264/AAC/录制) | smart_home=智能家居(265/G711)
  "device_id": "door-1",          // ★ 设备唯一标识（云端房间/流 ID）
  "signaling": {
    "url": "ws://CHANGE_ME:18090/ws"   // ★ 云端信令地址
  },
  "record": {
    "directory": "/mnt/sdcard/record"  // ★ 仅 profile=security 需要
  }
}
```

### 3.4 场景标准表（写入 profile 头顶注释 + 文档）

| 项 | 安防 `security` | 智能家居 `smart_home` |
|----|----------------|----------------------|
| 主码流 | 1920×1080@25 **H264_CBR** 2~4 Mbps | 1920×1080@15 **H265_CBR** 800k~1.5M |
| 子码流 | 1280×720@15 **H264** 512~800 kbps | 1280×720@15 **H265** 256~512 kbps |
| 音频 | **AAC**（回放/兼容性最稳） | **G711U**（带宽最省） |
| 录制 | 默认 on，录主码流 | 默认 off（按需） |
| AI | YOLOv8 on_demand | YOLOv8 on_demand |
| 硬约束 | 主/子码流分辨率、fps 必须 ≤ sensor 能力 | 同左 |

**编码单一真源**：profile 内只写 `video_codec` / `audio_codec` 各一次，`streams.*.encoder.mode`、`signaling.video_codec`、`signaling.audio_codec` 由加载器派生，不再允许用户在多处重复且矛盾地写。

### 3.5 配置书写规范（所有 `etc/*.json` 与模板遵守）

1. 文件头：一条横幅注释 + 三行说明 —— 本文件是什么层、通常改哪些、加载顺序/覆盖关系。
2. 分块：`// ── 段名 ─────────` 分隔线对齐；段内键顺序按 `enable → 路径/地址 → 数值`。
3. 每个键上一行注释：`含义 · 取值/单位 · 默认 · 坑/联动`。
4. 部署必改项行尾标 `// ★`，并在文件头汇总“通常只需改 N 处”。
5. 占位值统一 `CHANGE_ME`（地址/凭据不入库），前导注释说明哪些 ★ 项必须替换。
6. 跨字段联动写在对内侧（如“点数 ≤ sensor 能力”“与平台 `auth` 同开同关”）。

### 3.6 字段参考文档 + schema

- `docs/config.md`：每个键一行 —— `键路径 | 类型/枚举 | 默认 | 范围 | 说明 | 联动/坑`，标注所属层（入口 / profile / advanced）与 ★。
- `etc/config.schema.json`：同一份元信息的机器可读版，加载器据此：
  - 未知键 → 报错/告警并带 `文件:键路径`；
  - 枚举非法、数值越界 → 指明具体键和允许值；
  - 跨字段校验：分辨率/fps ≤ sensor、`preview` 指向已启用流、模型/acl 文件存在、`CHANGE_ME` 未替换提醒、编码组合一致性；
  - 后续 Web 管理台表单可按 schema 渲染。

### 3.7 诊断能力

- `zsmart-device --check-config`：只跑加载 + 校验，打印**合并后的生效配置**，逐键标出来源层与 ★ 项是否仍为占位值；退出码非 0 表示有问题。
- 启动日志保留 `format_streams_summary` 一行。

### 3.8 历史双轨的收尾

- 旧 7 文件 loader 标 deprecated：启动打 deprecation warning；文档给 `旧文件 → 新键` 迁移对照表与迁移脚本；下一大版本删除。
- `zms.ini`、`/opt/zero_mini` 等隐式约定全部在 `docs/config.md` 写明，或收口为显式字段。

---

## 4. 分阶段实施计划

| 阶段 | 内容 | 涉及文件 | 风险 | 验收 |
|------|------|---------|------|------|
| **P1 立标准（纯文档/模板）** | 写 `docs/config.md` 字段参考表 + 场景推荐值表；README 段清单与实现对齐；`config.json` 补关键说明（P3 前先用 `_comment`，P3 后换真注释） | `docs/config.md`、`README.md`、`etc/config.json`（仅注释性） | 低 | 新人只看文档能配出一套安防配置 |
| **P2 收口单点解析（行为不变）** | `push / events / web` 并入 `RuntimeConfig`，删 `main.cpp` 三份重复解析；未知键告警；错误信息带 `文件 + 键路径`；加 `--check-config` 打印生效配置与来源 | `include/config/*`、`src/config/runtime_config.cpp`、`src/app/main.cpp` | 中 | 现有 `etc/config.json` 解析结果与改前逐字段一致；拼错键有明确报错 |
| **P3 分层加载 + 注释能力** | 支持 JSONC 注释；实现四层合并与来源追踪；拆出 `profiles/security.json`、`profiles/smart_home.json`、`advanced.json`；Web API 写回改到 `runtime_overrides.json`；旧单文件布局兼容并告警迁移 | 配置加载器、`src/web/config_api.cpp`、`etc/*` | 中高（布局变化） | 旧布局仍可加载并告警；新入口 ≤ 30 行；Web 保存后模板注释不丢 |
| **P4 标准落地 + 跨字段校验** | 推荐分辨率/编码/录制/AI 写进 profile；`video_codec/audio_codec` 单一真源派生并禁止矛盾组合；跨字段校验；`config_api` capabilities 改读合并后配置 | `runtime_config.*`、`config_api.cpp`、`profiles/*` | 中 | 配错给出一句话定位；两套 profile 启动即符合标准 |
| **P5 清理历史双轨** | 旧 7 文件 loader deprecation + 迁移文档，若干版本后删除；收口路径改写等隐式约定 | `runtime_config.cpp`、`docs/` | 低 | 仓库内不再有“只活在代码里的配置” |

依赖：P1 可与 P2 并行；P3 在 P2 的 `--check-config` 能对比“改前 = 改后”之后再动，便于回滚。

---

## 5. 已定决策（2026-12-18 拍板）

1. **配置格式**：JSONC —— 保留 JSON/REST 生态，加载前剥离 `//` 与 `/* */` 后按 JSON 解析，获得行内注释能力。
2. **场景 profile**：独立文件 `etc/profiles/<name>.json`，便于扩展第三场景。
3. **Web 管理台写回**：只写 `etc/runtime_overrides.json`，模板文件保持纯净、注释不丢。
4. **推荐标准数值**：采用 3.4 表（安防 1920×1080@25 H264 2~4M / 1280×720@15 H264 512~800k / AAC；智能家居 1920×1080@15 H265 800k~1.5M / 1280×720@15 H265 256~512k / G711U）；AAC 采样率/码率明细在 P4 实施前最后确认。

---

## 6. 附录：现 `etc/config.json` 字段清单（P2 收口范围）

顶层 9 段，`*` 为必填（解析器强制）：

| 段 | 键（默认值） |
|----|-------------|
| `sensor` | `name*`(SC4336P)、`lane_mode`(0)、`width*`(2560)、`height*`(1440)、`fps*`(30)、`wdr`(0) |
| `audio` | `enable`(false)、`microphone`(false)、`codec`(G711U｜AAC) |
| `streams.main` | `enable`(true)、`start`(boot｜on_demand)、`encoder.{mode,width,height,fps,bitrate_kbps,svc}`、`osd.{enable,x,y,font_size}` |
| `streams.sub` | 同上；默认 `start=on_demand`、`mode=inherit`(继承 main)、720×480@15/1000k |
| `streams.ai` | `enable`(false)、`start`(on_demand)、`engine`(yolov8)、`model`、`acl`、`width`(640)、`height`(640)、`fps`(1)、`idle_stop_sec`(5) |
| `record` | `enable`(false)、`stream`(main)、`audio`(true)、`segment_sec`(300)、`retain_sec`(3600)、`max_bytes_mb`(200)、`directory`(/mnt/record)、`upload_url`、`upload_token`；`stream_id` 由 `stream` 推导 |
| `webrtc` | `enable`(true)、`signaling_url`、`signaling_token`、`room`、`preview`(main｜sub｜ai，隐含 stream_id)、`send_detections`(true)、`disable_twcc`(true)、`rolling_buffer_sec`(1)、`expected_bitrate_kbps`(1000)、`max_viewers`(3)、`ice_servers[].{urls,username,credential}` |
| `signaling` | `enable`(false)、`url`、`token`、`device_id`、`app`(live)、`streams[]`、`video_codec`(h264)、`audio_codec`(opus)、`ai_detect`(true)、`heartbeat_sec`(0)、`tls_verify`(false)、`ca_file`、`engine.{url,secret,app,stream,rtp_port,pt}` |
| `push` | `host`、`port`(0=仅日志)、`app`、`stream`、`stream_id`、`ssrc`、`detect_host`、`detect_port` |
| `web` | `enable`(true)、`port`(80)、`www`(www)、`user`、`password` |
| `events[]` | `name`、`type`(intrusion｜line_cross)、`polygon[[x,y]…]`、`min_dwell_ms`、`classes[]`、`line_a`、`line_b`、`direction` |

---

## 8. 实施记录（2026-12-18，P1–P4）

| 项 | 落地内容 | 位置 |
|----|---------|------|
| 分层加载 | `advanced.json → profiles/<profile>.json → config.json → runtime_overrides.json` 深合并（后者覆盖同名键），逐键记录来源层 | `src/config/runtime_config.cpp` `load_layered_json` / `merge_json` |
| JSONC | 加载前剥离 `//` 与 `/* */` 注释（保留字符串内 `//`）与 BOM；`_` 开头键视为注释忽略 | `strip_jsonc_comments` |
| 单点解析 | `push` / `web` / `events` 并入 `RuntimeConfig`；删除 `main.cpp` 里 3 份重复的 `ifstream + Json::Reader` 解析 | `include/config/runtime_config.h`、`src/app/main.cpp` |
| 场景标准 | 新增 `etc/profiles/security.json`（1920×1080 H264 + 1280×720 H264 / AAC / 录像开）与 `smart_home.json`（1920×1080 H265 + 1280×720 H265 / G711U / 录像关）；`etc/config.json` 精简为入口（profile + device_id + signaling.url + record.directory） | `etc/` |
| 编码单一真源 | 顶层 `video_codec` / `audio_codec` 派生各码流 `encoder.mode`、`audio.codec`、`signaling.video_codec/audio_codec`；冲突只告警、以更具体编码器字段为准（保证管理台改单字段可保存） | `normalize_config` |
| device_id | 顶层 `device_id` 自动填充 `signaling.device_id` / `webrtc.room`（未显式指定时）；`push.stream_id` 缺省按流名推导 | `normalize_config` |
| 校验与告警 | 逐字段错误信息（含允许值/范围）；新增分辨率/fps ≤ sensor、web/push 端口、events 合法性等跨字段校验；未知键告警（带来源层）、`CHANGE_ME` 占位告警、AI 文件缺失告警 | `validate_config`、`collect_unknown_keys`、`collect_placeholder_warnings` |
| 诊断 | `--check-config`：加载顺序 + 顶层段来源 + 告警 + 合并归一化后的生效配置；启动日志输出告警 | `format_config_diagnostics`、`src/app/main.cpp` |
| 管理台写回 | `POST /api/config` 只写 `runtime_overrides.json`；`GET /api/config` 返回生效配置；模板文件与注释不被改写 | `src/web/config_api.*` |
| 路径统一 | `record.directory`、`web.www` 与 `ai.model`/`ai.acl` 一样按安装根目录解析相对路径 | `resolve_runtime_paths` |
| 文档 | 新增 `docs/config.md`（字段参考 + 场景标准 + 书写规范 + 旧配置迁移表）；README 配置段更新 | `docs/config.md`、`README.md` |

待办（P5）：旧版多文件回退（`vi.json/venc.json/...`）启动告警已加，迁移完成后删除。

补充（2026-12-18）：入口文件由 `ipc_mini.json` 更名为 `config.json`（`ipc_mini` 为弃用旧名，不再识别）；来源层名显示为 `config`。
