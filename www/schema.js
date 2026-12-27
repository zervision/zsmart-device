'use strict';

/*
 * 管理台页面结构 + 字段定义（与 etc/ 配置一一对应）
 *
 * 结构：模块（预览 / 配置 / 维护）→ 页面 → 页内 tab → 分组 → 字段。
 * 字段类型：
 *   text / number / bool / select / segment   基础控件
 *   flags    多选开关（绑定数组或一组布尔路径）
 *   resolution 分辨率下拉（width/height 两个数值字段的组合控件）
 *   osdflags OSD 显示内容多选（绑定 streams.X.osd.show_* 四个布尔）
 *   osdpos   OSD 位置拖拽（画面上拖拽，写回 x/y）
 *   events   事件规则列表编辑器（读写 config.events）
 *   clock    只读实时时钟；timeset 手动校时控件；note 提示条
 *
 * 路径中的 {s} 占位符在渲染/校验时替换为当前码流（main / sub）。
 * 其它字段：
 *   dep    依赖的布尔字段路径；为 false 时该项置灰不可编辑
 *   when   (cfg, stream) => bool；为 false 时整行隐藏
 *   adv    归入「高级设置」折叠区
 *   hint   字段说明（用 ⓘ 提示，不占纵向空间）
 *   check  (n, cfg) => 错误文案（空串表示通过）
 *   wide   占满整行
 */

const START_OPTS = [['boot', '开机即出流'], ['on_demand', '按需启动']];
const RC_OPTS = [['cbr', '定码率'], ['avbr', '变码率']];
const CODEC_OPTS = [['h264', 'H.264'], ['h265', 'H.265']];
const OSD_COLOR_OPTS = [['white', '白色'], ['black', '黑色']];
const TZ_OPTS = [
  ['CST-8', '北京时间 (UTC+8)'],
  ['UTC0', 'UTC (UTC+0)'],
  ['JST-9', '东京 (UTC+9)'],
  ['CET-1CEST,M3.5.0,M10.5.0/3', '中欧时间'],
  ['EST5EDT,M3.2.0,M11.1.0', '美东时间'],
  ['PST8PDT,M3.2.0,M11.1.0', '美西时间'],
];
const DETECT_TARGET_OPTS = [[0, '人体'], [2, '车辆'], [15, '宠物']];
const STREAM_ID_OPTS = [[0, '主码流'], [1, '子码流'], [2, 'AI']];

/** 编码输出不能超过传感器采集能力。 */
function sensorLimit(dim, name) {
  return (n, cfg) => {
    const s = cfg.sensor || {};
    const lim = Number(dim === 'fps' ? s.fps : s[dim]) || 0;
    if (lim > 0 && n > lim) {
      return `不能超过采集${name} ${lim}`;
    }
    return '';
  };
}

/** 导航 / 空态用图标（24x24 线性图标，innerHTML 片段）。 */
export const ICONS = {
  video: '<rect x="3.5" y="6" width="13" height="12" rx="2.5"/><path d="m16.5 10 4-2v8l-4-2z"/>',
  sliders: '<path d="M5 7h9M18 7h1M5 12h2M11 12h8M5 17h8M17 17h2"/><circle cx="16" cy="7" r="2"/><circle cx="9" cy="12" r="2"/><circle cx="15" cy="17" r="2"/>',
  wrench: '<path d="M14.5 6.5a4 4 0 0 0-5 5L4 17l3 3 5.5-5.5a4 4 0 0 0 5-5l-2.5 2.5-2.5-2.5z"/>',
  chip: '<rect x="7" y="7" width="10" height="10" rx="2"/><path d="M9 3v4M15 3v4M9 17v4M15 17v4M3 9h4M3 15h4M17 9h4M17 15h4"/>',
  monitor: '<rect x="3" y="4.5" width="18" height="12" rx="2"/><path d="M8 20h8M12 16.5V20"/>',
  pip: '<rect x="3" y="4.5" width="18" height="12" rx="2"/><rect x="11.5" y="9.5" width="6.5" height="4.5" rx="1"/>',
  mic: '<rect x="9" y="3.5" width="6" height="10" rx="3"/><path d="M5.5 11a6.5 6.5 0 0 0 13 0M12 17.5V21M8.5 21h7"/>',
  text: '<path d="M4 7V5h16v2M12 5v14M9 19h6"/>',
  ai: '<path d="M12 3.5 14 9l5.5 2-5.5 2-2 5.5-2-5.5L4.5 11 10 9z"/>',
  list: '<path d="M8 6h12M8 12h12M8 18h12"/><circle cx="4.5" cy="6" r="1"/><circle cx="4.5" cy="12" r="1"/><circle cx="4.5" cy="18" r="1"/>',
  bell: '<path d="M6 16V11a6 6 0 0 1 12 0v5l1.5 2h-15z"/><path d="M10 20a2 2 0 0 0 4 0"/>',
  disc: '<circle cx="12" cy="12" r="8.5"/><circle cx="12" cy="12" r="3"/>',
  broadcast: '<circle cx="12" cy="12" r="2"/><path d="M7.5 7.5a6.5 6.5 0 0 0 0 9M16.5 7.5a6.5 6.5 0 0 1 0 9M4.5 4.5a10.5 10.5 0 0 0 0 15M19.5 4.5a10.5 10.5 0 0 1 0 15"/>',
  globe: '<circle cx="12" cy="12" r="8.5"/><path d="M3.5 12h17M12 3.5c2.5 2.4 3.8 5.3 3.8 8.5s-1.3 6.1-3.8 8.5c-2.5-2.4-3.8-5.3-3.8-8.5S9.5 5.9 12 3.5z"/>',
  network: '<circle cx="6" cy="12" r="2.5"/><circle cx="18" cy="6" r="2.5"/><circle cx="18" cy="18" r="2.5"/><path d="m8.2 10.8 7.6-3.6M8.2 13.2l7.6 3.6"/>',
  info: '<circle cx="12" cy="12" r="8.5"/><path d="M12 11v5.5M12 7.8v.2"/>',
  chevron: '<path d="m6 9 6 6 6-6"/>',
  chevrons: '<path d="M13 5l7 7-7 7M5 5l7 7-7 7"/>',
  refresh: '<path d="M19.5 12a7.5 7.5 0 1 1-2.2-5.3M19.5 4.5v4h-4"/>',
  volume: '<path d="M4 9.5v5h3.5L12 18V6L7.5 9.5z"/><path d="M15.5 9a4.2 4.2 0 0 1 0 6M18 6.5a7.8 7.8 0 0 1 0 11"/>',
  mute: '<path d="M4 9.5v5h3.5L12 18V6L7.5 9.5z"/><path d="m16 9.5 5 5M21 9.5l-5 5"/>',
  expand: '<path d="M9 4H4v5M15 4h5v5M9 20H4v-5M15 20h5v-5"/>',
  camera: '<rect x="3" y="6.5" width="13.5" height="11" rx="2.5"/><path d="m16.5 10.5 4.5-2.5v8l-4.5-2.5z"/><circle cx="7.5" cy="9.5" r="1"/>',
  clock: '<circle cx="12" cy="12" r="8.5"/><path d="M12 7v5l3.5 2"/>',
  image: '<rect x="3.5" y="5" width="17" height="14" rx="2"/><circle cx="8.5" cy="9.5" r="1.5"/><path d="m4 17 5-4.5 3.5 3 3-2.5L20 17"/>',
  power: '<path d="M12 3.5v8"/><path d="M6.8 6.8a7.5 7.5 0 1 0 10.4 0"/>',
  roi: '<path d="M4 8V5a1 1 0 0 1 1-1h3M16 4h3a1 1 0 0 1 1 1v3M20 16v3a1 1 0 0 1-1 1h-3M8 20H5a1 1 0 0 1-1-1v-3"/><rect x="8.5" y="8.5" width="7" height="7" rx="1"/>',
};

/* ── 页面定义 ─────────────────────────────────────────────────────────── */

/** 常用配置：OSD / 时间 / 图像（遥测） */
const COMMON = {
  id: 'common', module: 'config', title: '常用配置', icon: 'sliders',
  tabs: [
    {
      id: 'osd', title: 'OSD 配置', streamSwitch: true, side: 'osdpos',
      groups: [{
        title: '显示内容',
        fields: [
          { p: 'streams.{s}.osd.enable', l: '启用 OSD', t: 'bool' },
          { t: 'osdflags', l: '叠加内容', dep: 'streams.{s}.osd.enable' },
          { p: 'streams.{s}.osd.name', l: '通道名称', t: 'text', wide: true,
            dep: 'streams.{s}.osd.enable', when: (c, s) => !!(c.streams?.[s]?.osd?.show_name),
            hint: '叠加在画面上的通道名（建议英文/数字）' },
        ],
      }, {
        title: '格式与样式',
        fields: [
          { p: 'streams.{s}.osd.font_size', l: '字号', t: 'number', unit: 'px', min: 12, max: 128,
            dep: 'streams.{s}.osd.enable' },
          { p: 'streams.{s}.osd.color', l: '文字颜色', t: 'select', opts: OSD_COLOR_OPTS,
            dep: 'streams.{s}.osd.enable' },
        ],
      }],
    },
    {
      id: 'time', title: '时间配置',
      groups: [
        {
          title: '设备时间',
          fields: [
            { t: 'clock', l: '当前时间' },
            { p: 'time.timezone', l: '时区', t: 'select', opts: TZ_OPTS },
            { p: 'time.ntp_enable', l: '自动校时', t: 'bool', hint: '按 NTP 协议定时与时间服务器同步' },
            { p: 'time.ntp_server', l: 'NTP 服务器', t: 'text', dep: 'time.ntp_enable',
              hint: '如 ntp.aliyun.com、pool.ntp.org' },
            { p: 'time.sync_interval_sec', l: '同步间隔', t: 'number', unit: 's', min: 60, max: 86400,
              dep: 'time.ntp_enable' },
            { t: 'timeset', l: '手动校时', wide: true, when: (c) => !c.time?.ntp_enable },
          ],
        },
      ],
    },
    {
      id: 'image', title: '图像参数',
      groups: [
        {
          title: '画面调节',
          fields: [
            { p: 'image.brightness', l: '亮度', t: 'range', min: 0, max: 100, d: 50 },
            { p: 'image.contrast', l: '对比度', t: 'range', min: 0, max: 100, d: 50 },
            { p: 'image.saturation', l: '饱和度', t: 'range', min: 0, max: 100, d: 50 },
            { p: 'image.sharpness', l: '锐度', t: 'range', min: 0, max: 100, d: 50 },
            { t: 'reset', l: '', text: '恢复默认画面参数',
              values: { 'image.brightness': 50, 'image.contrast': 50,
                        'image.saturation': 50, 'image.sharpness': 50 } },
          ],
        },
        {
          title: '曝光设置',
          fields: [
            { p: 'image.exposure_mode', l: '曝光模式', t: 'segment',
              opts: [['auto', '自动'], ['manual', '手动']] },
            { p: 'image.anti_flicker', l: '防闪烁', t: 'segment',
              opts: [['50hz', '50Hz'], ['60hz', '60Hz'], ['off', '关闭']] },
            { p: 'image.exposure_ms', l: '曝光时间', t: 'number', unit: 'ms', min: 1, max: 1000,
              when: (c) => (c.image || {}).exposure_mode === 'manual' },
            { p: 'image.gain_db', l: '增益', t: 'number', unit: 'dB', min: 0, max: 48,
              when: (c) => (c.image || {}).exposure_mode === 'manual' },
          ],
        },
      ],
    },
  ],
};

/** 视音频：视频（主/子码流）/ 音频 */
const MEDIA = {
  id: 'media', module: 'config', title: '视音频', icon: 'video',
  tabs: [
    {
      id: 'video', title: '视频', streamSwitch: true,
      groups: [
        {
          title: '编码参数',
          fields: [
            { p: 'video_codec', l: '视频编码', t: 'select', opts: CODEC_OPTS,
              hint: '主码流与子码流共用编码格式' },
            { p: 'streams.{s}.enable', l: '启用子码流', t: 'bool', when: (c, s) => s === 'sub' },
            { p: 'streams.{s}.start', l: '启动时机', t: 'segment', opts: START_OPTS,
              dep: 'streams.{s}.enable' },
            { p: 'streams.{s}.encoder.rc_mode', l: '码率类型', t: 'segment', opts: RC_OPTS,
              dep: 'streams.{s}.enable' },
            { t: 'resolution', l: '分辨率', dep: 'streams.{s}.enable',
              pW: 'streams.{s}.encoder.width', pH: 'streams.{s}.encoder.height' },
            { p: 'streams.{s}.encoder.fps', l: '视频帧率', t: 'number', unit: 'fps', min: 1, max: 120,
              dep: 'streams.{s}.enable', check: sensorLimit('fps', '帧率') },
            { p: 'streams.{s}.encoder.bitrate_kbps', l: '码率上限', t: 'number', unit: 'Kbps', min: 1,
              dep: 'streams.{s}.enable' },
          ],
        },
        {
          title: '高级设置', advOnly: true,
          fields: [
            { p: 'streams.{s}.encoder.svc', l: 'SVC 分层编码', t: 'bool', adv: true,
              dep: 'streams.{s}.enable' },
          ],
        },
      ],
    },
    {
      id: 'audio', title: '音频',
      groups: [{
        title: '音频采集',
        fields: [
          { p: 'audio.enable', l: '启用音频', t: 'bool' },
          { p: 'audio.microphone', l: '麦克风输入', t: 'bool', dep: 'audio.enable' },
          { p: 'audio.codec', l: '音频编码', t: 'select',
            opts: [['G711U', 'G.711U'], ['AAC', 'AAC']], dep: 'audio.enable' },
        ],
      }],
    },
  ],
};

/** 事件：事件检测 / 报警联动 */
const EVENTS = {
  id: 'events', module: 'config', title: '事件', icon: 'ai',
  tabs: [
    {
      id: 'detect', title: '事件检测',
      groups: [
        {
          title: '智能分析',
          fields: [
            { p: 'streams.ai.enable', l: '启用智能分析', t: 'bool' },
            { p: 'streams.ai.fps', l: '推理帧率', t: 'number', unit: 'fps', min: 1, max: 30,
              dep: 'streams.ai.enable' },
            { p: 'streams.ai.engine', l: '推理引擎', t: 'select', adv: true,
              opts: [['aidetect', 'HiSilicon AI 检测（推荐）'], ['yolov8', 'YOLOv8']],
              dep: 'streams.ai.enable' },
            { p: 'streams.ai.model', l: '模型文件', t: 'text', adv: true, dep: 'streams.ai.enable' },
            { p: 'streams.ai.acl', l: 'ACL 配置', t: 'text', adv: true, dep: 'streams.ai.enable' },
            { p: 'streams.ai.width', l: '输入宽', t: 'number', unit: 'px', min: 1, adv: true,
              dep: 'streams.ai.enable' },
            { p: 'streams.ai.height', l: '输入高', t: 'number', unit: 'px', min: 1, adv: true,
              dep: 'streams.ai.enable' },
            { p: 'streams.ai.idle_stop_sec', l: '空闲自动停止', t: 'number', unit: 's', min: 1, max: 60,
              adv: true, dep: 'streams.ai.enable' },
          ],
        },
        {
          title: '检测规则',
          fields: [
            { p: 'events', l: '', t: 'events', wide: true },
          ],
        },
      ],
    },
    {
      id: 'alarm', title: '报警联动',
      groups: [
        {
          title: '事件触发时',
          fields: [
            { p: 'alarm.sound_enable', l: '声音报警', t: 'bool',
              hint: '经设备扬声器播放提示音' },
            { p: 'signaling.ai_detect', l: '云端转发检测结果', t: 'bool',
              hint: '把目标坐标事件实时转发到云端' },
            { p: 'push.detect_host', l: '检测上报地址', t: 'text',
              hint: '未接入云平台时的独立事件上报端点' },
            { p: 'push.detect_port', l: '检测上报端口', t: 'number', unit: 'port', min: 0, max: 65535,
              hint: '0 表示关闭上报' },
          ],
        },
      ],
    },
  ],
};

/** 网络：设备接入（ONVIF / GB28181 / 云平台） */
const NETWORK = {
  id: 'network', module: 'config', title: '网络', icon: 'network',
  tabs: [
    {
      id: 'onvif', title: 'ONVIF',
      groups: [
        {
          title: 'ONVIF 服务',
          fields: [
            { p: 'onvif.enable', l: '启用 ONVIF', t: 'bool' },
            { p: 'onvif.discovery', l: '设备发现', t: 'bool', dep: 'onvif.enable',
              hint: '允许局域网内被搜索发现' },
            { p: 'onvif.user', l: '用户名', t: 'text', dep: 'onvif.enable' },
            { p: 'onvif.password', l: '密码', t: 'text', dep: 'onvif.enable', secret: true },
          ],
        },
      ],
    },
    {
      id: 'gb28181', title: 'GB28181',
      groups: [
        {
          title: '平台接入',
          fields: [
            { p: 'gb28181.enable', l: '启用 GB28181', t: 'bool' },
            { p: 'gb28181.device_id', l: '设备编码', t: 'text', dep: 'gb28181.enable',
              hint: '20 位国标编码' },
            { p: 'gb28181.channel_id', l: '通道编码', t: 'text', dep: 'gb28181.enable' },
            { p: 'gb28181.server_id', l: '平台编码', t: 'text', dep: 'gb28181.enable' },
            { p: 'gb28181.server_addr', l: '平台地址', t: 'text', dep: 'gb28181.enable' },
            { p: 'gb28181.server_port', l: '平台端口', t: 'number', unit: 'port', min: 1, max: 65535,
              dep: 'gb28181.enable' },
            { p: 'gb28181.local_port', l: '本地 SIP 端口', t: 'number', unit: 'port', min: 1, max: 65535,
              dep: 'gb28181.enable' },
            { p: 'gb28181.domain', l: '域', t: 'text', dep: 'gb28181.enable' },
            { p: 'gb28181.user', l: 'SIP 用户名', t: 'text', dep: 'gb28181.enable' },
            { p: 'gb28181.password', l: 'SIP 密码', t: 'text', dep: 'gb28181.enable', secret: true },
          ],
        },
        {
          title: '注册与码流',
          fields: [
            { p: 'gb28181.expires', l: '注册有效期', t: 'number', unit: 's', min: 60, max: 86400,
              dep: 'gb28181.enable' },
            { p: 'gb28181.keepalive_sec', l: '心跳周期', t: 'number', unit: 's', min: 5, max: 3600,
              dep: 'gb28181.enable' },
            { p: 'gb28181.stream', l: '默认码流', t: 'segment',
              opts: [['main', '主码流'], ['sub', '子码流']], dep: 'gb28181.enable' },
          ],
        },
        {
          title: '高级设置', advOnly: true,
          fields: [
            { p: 'gb28181.rtp_port_min', l: 'RTP 起始端口', t: 'number', min: 1024, max: 65535,
              dep: 'gb28181.enable', adv: true },
            { p: 'gb28181.rtp_port_max', l: 'RTP 结束端口', t: 'number', min: 1024, max: 65535,
              dep: 'gb28181.enable', adv: true },
          ],
        },
      ],
    },
    {
      id: 'cloud', title: '云平台接入',
      groups: [
        {
          title: '云平台接入',
          fields: [
            { p: 'signaling.enable', l: '启用云平台接入', t: 'bool' },
            { t: 'info', l: '接入协议', text: 'WebRTC（P2P 直连 / WHEP 转发）' },
            { t: 'info', l: '服务端口', get: (cfg) => {
              try {
                const u = new URL((cfg.signaling && cfg.signaling.url) || '');
                return u.port || (u.protocol === 'wss:' ? '443' : u.protocol === 'ws:' ? '80' : '—');
              } catch (_) { return '—'; }
            } },
            { t: 'info', l: '媒体编码', get: (cfg) =>
              `${String((cfg && cfg.video_codec) || 'h264').toUpperCase()} / ${String((cfg && cfg.audio_codec) || 'g711u').toUpperCase()}` },
            { p: 'signaling.url', l: '信令服务地址', t: 'text', wide: true, dep: 'signaling.enable' },
            { p: 'device_id', l: '设备 ID', t: 'text', wide: true },
            { p: 'signaling.token', l: '设备令牌', t: 'text', wide: true, secret: true,
              dep: 'signaling.enable' },
            { t: 'flags', l: '开放码流', p: 'signaling.streams', dep: 'signaling.enable',
              opts: [['main', '主码流'], ['sub', '子码流']] },
            { p: 'signaling.ai_detect', l: '事件通道', t: 'bool', dep: 'signaling.enable' },
          ],
        },
        {
          title: '预览管理',
          fields: [
            { p: 'webrtc.signaling_token', l: '观看令牌', t: 'text', wide: true, secret: true },
            { p: 'webrtc.max_viewers', l: '最大观看数', t: 'number', min: 1, max: 3 },
          ],
        },
      ],
    },
  ],
};

/** 存储：录像 */
const STORAGE = {
  id: 'storage', module: 'config', title: '录像', icon: 'disc',
  tabs: [{
    id: 'record', title: '录像',
    groups: [
      {
        title: '录像设置',
        fields: [
          { p: 'record.enable', l: '启用录像', t: 'bool' },
          { p: 'record.stream', l: '录像流', t: 'segment',
            opts: [['main', '主码流'], ['sub', '子码流']], dep: 'record.enable' },
          { p: 'record.format', l: '封装格式', t: 'segment',
            opts: [['ps', 'PS'], ['mp4', 'MP4'], ['fmp4', 'fMP4']], dep: 'record.enable' },
          { p: 'record.audio', l: '包含音频', t: 'bool', dep: 'record.enable' },
          { p: 'record.segment_sec', l: '分片时长', t: 'number', unit: 's', min: 5, max: 3600,
            dep: 'record.enable' },
          { p: 'record.retain_sec', l: '保留时长', t: 'number', unit: 's', min: 0, max: 604800,
            dep: 'record.enable', hint: '0 表示不按时间清理' },
          { p: 'record.max_bytes_mb', l: '总量上限', t: 'number', unit: 'MB', min: 0, max: 8192,
            dep: 'record.enable', hint: '0 表示不限制' },
        ],
      },
      {
        title: '高级设置', advOnly: true,
        fields: [
          { p: 'record.directory', l: '录像目录', t: 'text', wide: true, dep: 'record.enable', adv: true },
          { p: 'record.upload_url', l: '上传地址', t: 'text', wide: true, dep: 'record.enable', adv: true,
            hint: '留空不上传，需 http:// 开头' },
        ],
      },
    ],
  }],
};

/** 维护：系统维护 */
const SYSTEM = {
  id: 'system', module: 'maintenance', title: '系统维护', icon: 'wrench',
  tabs: [
    {
      id: 'info', title: '基本信息', kind: 'info',
      groups: [{
        title: '设备信息',
        fields: [
          { p: 'device.name', l: '设备名称', t: 'text', wide: true },
        ],
      }],
    },
    { id: 'diag', title: '运行诊断', kind: 'telemetry' },
    { id: 'ops', title: '维护操作', kind: 'reboot' },
  ],
};

export const PREVIEW = { id: 'preview', module: 'preview', title: '实时预览', kind: 'preview' };

export const MODULES = [
  { id: 'preview', title: '预览', icon: 'video' },
  { id: 'config', title: '配置', icon: 'sliders' },
  { id: 'maintenance', title: '维护', icon: 'wrench' },
];

export const PAGES = [PREVIEW, COMMON, MEDIA, EVENTS, NETWORK, STORAGE, SYSTEM];

/** 按 id 查找页面。 */
export function findPage(id) {
  return PAGES.find((p) => p.id === id) || PREVIEW;
}

/** 某模块下的页面列表。 */
export function pagesOfModule(moduleId) {
  return PAGES.filter((p) => p.module === moduleId);
}

/** 所有可配置 tab（保存前全量校验用）。 */
export function configTabs() {
  const out = [];
  for (const page of PAGES) {
    for (const tab of (page.tabs || [])) {
      if (tab.groups && tab.groups.length) {
        out.push({ page, tab });
      }
    }
  }
  return out;
}
