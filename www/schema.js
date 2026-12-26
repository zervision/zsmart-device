'use strict';

/*
 * 管理台页面结构 + 字段定义（与 etc/ 配置一一对应）
 *
 * 字段类型：
 *   text    文本输入（secret: true 时按密码框渲染）
 *   number  数值输入（min / max / unit / check）
 *   bool    开关
 *   select  下拉选择（opts: [[value, label], ...]）
 *   segment 分段选择（opts 同上）
 *   events  事件规则 JSON 数组（特殊编辑器）
 * 其它字段：
 *   dep     依赖的布尔字段路径；为 false 时该项置灰不可编辑
 *   adv     归入卡片内「高级设置」折叠区
 *   check   (n, cfg) => 错误文案（空串表示通过），用于跨字段校验
 *   hint    字段下方说明（只在有必要消除歧义时使用）
 *   wide    占满整行
 */

const START_OPTS = [['boot', '开机'], ['on_demand', '按需']];
const ENC_OPTS = [
  ['H264_CBR', 'H264 CBR'],
  ['H264_VBR', 'H264 VBR'],
  ['H265_CBR', 'H265 CBR'],
  ['H265_VBR', 'H265 VBR'],
];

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
  chip: '<rect x="7" y="7" width="10" height="10" rx="2"/><path d="M9 3v4M15 3v4M9 17v4M15 17v4M3 9h4M3 15h4M17 9h4M17 15h4"/>',
  monitor: '<rect x="3" y="4.5" width="18" height="12" rx="2"/><path d="M8 20h8M12 16.5V20"/>',
  pip: '<rect x="3" y="4.5" width="18" height="12" rx="2"/><rect x="11.5" y="9.5" width="6.5" height="4.5" rx="1"/>',
  mic: '<rect x="9" y="3.5" width="6" height="10" rx="3"/><path d="M5.5 11a6.5 6.5 0 0 0 13 0M12 17.5V21M8.5 21h7"/>',
  text: '<path d="M4 7V5h16v2M12 5v14M9 19h6"/>',
  ai: '<path d="M12 3.5 14 9l5.5 2-5.5 2-2 5.5-2-5.5L4.5 11 10 9z"/>',
  list: '<path d="M8 6h12M8 12h12M8 18h12"/><circle cx="4.5" cy="6" r="1"/><circle cx="4.5" cy="12" r="1"/><circle cx="4.5" cy="18" r="1"/>',
  disc: '<circle cx="12" cy="12" r="8.5"/><circle cx="12" cy="12" r="3"/>',
  broadcast: '<circle cx="12" cy="12" r="2"/><path d="M7.5 7.5a6.5 6.5 0 0 0 0 9M16.5 7.5a6.5 6.5 0 0 1 0 9M4.5 4.5a10.5 10.5 0 0 0 0 15M19.5 4.5a10.5 10.5 0 0 1 0 15"/>',
  upload: '<path d="M12 16V5M7.5 9.5 12 5l4.5 4.5M5 19h14"/>',
  globe: '<circle cx="12" cy="12" r="8.5"/><path d="M3.5 12h17M12 3.5c2.5 2.4 3.8 5.3 3.8 8.5s-1.3 6.1-3.8 8.5c-2.5-2.4-3.8-5.3-3.8-8.5S9.5 5.9 12 3.5z"/>',
  network: '<circle cx="6" cy="12" r="2.5"/><circle cx="18" cy="6" r="2.5"/><circle cx="18" cy="18" r="2.5"/><path d="m8.2 10.8 7.6-3.6M8.2 13.2l7.6 3.6"/>',
  info: '<circle cx="12" cy="12" r="8.5"/><path d="M12 11v5.5M12 7.8v.2"/>',
  chevron: '<path d="m6 9 6 6 6-6"/>',
  refresh: '<path d="M19.5 12a7.5 7.5 0 1 1-2.2-5.3M19.5 4.5v4h-4"/>',
  volume: '<path d="M4 9.5v5h3.5L12 18V6L7.5 9.5z"/><path d="M15.5 9a4.2 4.2 0 0 1 0 6M18 6.5a7.8 7.8 0 0 1 0 11"/>',
  mute: '<path d="M4 9.5v5h3.5L12 18V6L7.5 9.5z"/><path d="m16 9.5 5 5M21 9.5l-5 5"/>',
  expand: '<path d="M9 4H4v5M15 4h5v5M9 20H4v-5M15 20h5v-5"/>',
  play: '<path d="M7 5.5v13l11-6.5z"/>',
  camera: '<rect x="3" y="6.5" width="13.5" height="11" rx="2.5"/><path d="m16.5 10.5 4.5-2.5v8l-4.5-2.5z"/><circle cx="7.5" cy="9.5" r="1"/>',
  wrench: '<path d="M14.5 6.5a4 4 0 0 0-5 5L4 17l3 3 5.5-5.5a4 4 0 0 0 5-5l-2.5 2.5-2.5-2.5z"/>',
};

export const PREVIEW = { id: 'preview', title: '实时预览', kind: 'preview', icon: 'video' };

export const NAV_GROUPS = [
  {
    id: 'media', title: '视音频',
    items: [
      {
        id: 'device', title: '设备 / 传感器', icon: 'chip',
        groups: [{
          fields: [
            { p: 'sensor.name', l: '传感器型号', t: 'text' },
            { p: 'sensor.width', l: '采集宽', t: 'number', unit: 'px', min: 1 },
            { p: 'sensor.height', l: '采集高', t: 'number', unit: 'px', min: 1 },
            { p: 'sensor.fps', l: '采集帧率', t: 'number', unit: 'fps', min: 1, max: 120 },
            { p: 'sensor.wdr', l: 'WDR 模式', t: 'number', min: 0, adv: true },
            { p: 'sensor.lane_mode', l: 'Lane 模式', t: 'number', min: 0, adv: true },
          ],
        }],
      },
      {
        id: 'main', title: '主码流', icon: 'monitor',
        groups: [
          {
            title: '编码参数',
            fields: [
              { p: 'streams.main.enable', l: '启用', t: 'bool' },
              { p: 'streams.main.start', l: '启动时机', t: 'segment', opts: START_OPTS, dep: 'streams.main.enable' },
              { p: 'streams.main.encoder.mode', l: '编码模式', t: 'select', opts: ENC_OPTS, dep: 'streams.main.enable' },
              { p: 'streams.main.encoder.width', l: '宽', t: 'number', unit: 'px', min: 1, dep: 'streams.main.enable', check: sensorLimit('width', '宽') },
              { p: 'streams.main.encoder.height', l: '高', t: 'number', unit: 'px', min: 1, dep: 'streams.main.enable', check: sensorLimit('height', '高') },
              { p: 'streams.main.encoder.fps', l: '帧率', t: 'number', unit: 'fps', min: 1, max: 120, dep: 'streams.main.enable', check: sensorLimit('fps', '帧率') },
              { p: 'streams.main.encoder.bitrate_kbps', l: '码率', t: 'number', unit: 'kbps', min: 1, dep: 'streams.main.enable' },
              { p: 'streams.main.encoder.svc', l: 'SVC', t: 'bool', dep: 'streams.main.enable', adv: true },
            ],
          },
        ],
      },
      {
        id: 'sub', title: '子码流', icon: 'pip',
        groups: [{
          title: '编码参数',
          fields: [
            { p: 'streams.sub.enable', l: '启用', t: 'bool' },
            { p: 'streams.sub.start', l: '启动时机', t: 'segment', opts: START_OPTS, dep: 'streams.sub.enable' },
            { p: 'streams.sub.encoder.mode', l: '编码模式', t: 'select', opts: [['inherit', '继承主码流'], ...ENC_OPTS], dep: 'streams.sub.enable' },
            { p: 'streams.sub.encoder.width', l: '宽', t: 'number', unit: 'px', min: 1, dep: 'streams.sub.enable', check: sensorLimit('width', '宽') },
            { p: 'streams.sub.encoder.height', l: '高', t: 'number', unit: 'px', min: 1, dep: 'streams.sub.enable', check: sensorLimit('height', '高') },
            { p: 'streams.sub.encoder.fps', l: '帧率', t: 'number', unit: 'fps', min: 1, max: 120, dep: 'streams.sub.enable', check: sensorLimit('fps', '帧率') },
            { p: 'streams.sub.encoder.bitrate_kbps', l: '码率', t: 'number', unit: 'kbps', min: 1, dep: 'streams.sub.enable' },
          ],
        }],
      },
      {
        id: 'audio', title: '音频', icon: 'mic',
        groups: [{
          fields: [
            { p: 'audio.enable', l: '启用音频', t: 'bool' },
            { p: 'audio.microphone', l: '麦克风输入', t: 'bool', dep: 'audio.enable' },
            { p: 'audio.codec', l: '编码', t: 'select', opts: [['G711U', 'G711U'], ['AAC', 'AAC']], dep: 'audio.enable' },
          ],
        }],
      },
    ],
  },
  {
    id: 'image', title: '图像',
    items: [
      {
        id: 'osd', title: 'OSD 叠加', icon: 'text',
        groups: [{
          title: '时间叠加',
          fields: [
            { p: 'streams.main.osd.enable', l: 'OSD 时间', t: 'bool' },
            { p: 'streams.main.osd.x', l: 'X 坐标', t: 'number', unit: 'px', min: 0, dep: 'streams.main.osd.enable' },
            { p: 'streams.main.osd.y', l: 'Y 坐标', t: 'number', unit: 'px', min: 0, dep: 'streams.main.osd.enable' },
            { p: 'streams.main.osd.font_size', l: '字号', t: 'number', unit: 'px', min: 1, dep: 'streams.main.osd.enable' },
          ],
        }],
      },
    ],
  },
  {
    id: 'ai', title: '事件',
    items: [
      {
        id: 'ai', title: 'AI 智能分析', icon: 'ai', gate: (c) => !!c.aiEngine,
        groups: [{
          title: '推理参数',
          fields: [
            { p: 'streams.ai.enable', l: '启用 AI', t: 'bool' },
            { p: 'streams.ai.start', l: '启动时机', t: 'segment', opts: START_OPTS, dep: 'streams.ai.enable' },
            { p: 'streams.ai.fps', l: '推理帧率', t: 'number', unit: 'fps', min: 1, max: 120, dep: 'streams.ai.enable' },
            { p: 'streams.ai.engine', l: '推理引擎', t: 'text', dep: 'streams.ai.enable', adv: true },
            { p: 'streams.ai.model', l: '模型文件', t: 'text', dep: 'streams.ai.enable', adv: true },
            { p: 'streams.ai.acl', l: 'ACL 配置文件', t: 'text', dep: 'streams.ai.enable', adv: true },
            { p: 'streams.ai.width', l: '输入宽', t: 'number', unit: 'px', min: 1, dep: 'streams.ai.enable', adv: true },
            { p: 'streams.ai.height', l: '输入高', t: 'number', unit: 'px', min: 1, dep: 'streams.ai.enable', adv: true },
            { p: 'streams.ai.idle_stop_sec', l: '空闲自动停止', t: 'number', unit: 's', min: 0, dep: 'streams.ai.enable', adv: true },
          ],
        }],
      },
      {
        id: 'events', title: '事件规则', icon: 'list',
        groups: [{
          title: '区域入侵 / 越界规则',
          fields: [
            { p: 'events', l: '规则（JSON）', t: 'events', wide: true },
          ],
        }],
      },
    ],
  },
  {
    id: 'storage', title: '存储',
    items: [
      {
        id: 'record', title: '录像', icon: 'disc',
        groups: [{
          title: '录像与分片',
          fields: [
            { p: 'record.enable', l: '启用录像', t: 'bool' },
            { p: 'record.stream', l: '录像流', t: 'segment', opts: [['main', '主码流'], ['sub', '子码流']], dep: 'record.enable' },
            { p: 'record.format', l: '封装格式', t: 'segment', opts: [['ps', 'PS'], ['mp4', 'MP4'], ['fmp4', 'fMP4']], dep: 'record.enable' },
            { p: 'record.audio', l: '含音频', t: 'bool', dep: 'record.enable' },
            { p: 'record.segment_sec', l: '分片时长', t: 'number', unit: 's', min: 1, dep: 'record.enable' },
            { p: 'record.retain_sec', l: '保留时长', t: 'number', unit: 's', min: 0, dep: 'record.enable' },
            { p: 'record.max_bytes_mb', l: '总量上限', t: 'number', unit: 'MB', min: 0, dep: 'record.enable' },
            { p: 'record.directory', l: '录像目录', t: 'text', wide: true, dep: 'record.enable', adv: true },
            { p: 'record.upload_url', l: '上传地址', t: 'text', wide: true, dep: 'record.enable', adv: true },
          ],
        }],
      },
    ],
  },
  {
    id: 'network', title: '网络',
    items: [
      {
        id: 'webrtc', title: 'WebRTC 预览', icon: 'broadcast',
        groups: [{
          title: '信令与预览',
          fields: [
            { p: 'webrtc.enable', l: '启用', t: 'bool' },
            { p: 'webrtc.signaling_url', l: '信令地址', t: 'text', wide: true, dep: 'webrtc.enable', hint: 'ws:// 或 wss:// 地址' },
            { p: 'webrtc.signaling_token', l: '观看令牌', t: 'text', wide: true, dep: 'webrtc.enable', hint: '云端签发的观看令牌' },
            { p: 'webrtc.room', l: '房间', t: 'text', dep: 'webrtc.enable' },
            { p: 'webrtc.preview', l: '预览流', t: 'segment', opts: [['main', '主码流'], ['sub', '子码流'], ['ai', 'AI']], dep: 'webrtc.enable' },
            { p: 'webrtc.send_detections', l: '发送检测坐标', t: 'bool', dep: 'webrtc.enable' },
            { p: 'webrtc.max_viewers', l: '最大观看数', t: 'number', min: 0, dep: 'webrtc.enable' },
          ],
        }],
      },
      {
        id: 'push', title: '推流 / 检测上报', icon: 'upload',
        groups: [
          {
            title: '推流目标',
            fields: [
              { p: 'push.host', l: '媒体服务地址', t: 'text' },
              { p: 'push.port', l: 'RTP 端口', t: 'number', min: 0, max: 65535, hint: '0 表示关闭发送' },
              { p: 'push.app', l: '应用名', t: 'text' },
              { p: 'push.stream', l: '流名', t: 'text' },
              { p: 'push.stream_id', l: '推流路', t: 'number', min: 0 },
            ],
          },
          {
            title: '检测上报',
            fields: [
              { p: 'push.detect_host', l: '检测上报地址', t: 'text' },
              { p: 'push.detect_port', l: '检测上报端口', t: 'number', min: 0, max: 65535, hint: '0 表示关闭上报' },
            ],
          },
        ],
      },
      {
        id: 'onvif', title: 'ONVIF', icon: 'globe',
        groups: [
          {
            title: 'ONVIF 服务',
            fields: [
              { p: 'onvif.enable', l: '启用 ONVIF', t: 'bool' },
              { p: 'onvif.discovery', l: '设备发现', t: 'bool', dep: 'onvif.enable', hint: '允许局域网内被搜索发现' },
              { p: 'onvif.user', l: '用户名', t: 'text', dep: 'onvif.enable' },
              { p: 'onvif.password', l: '密码', t: 'text', dep: 'onvif.enable', secret: true },
            ],
          },
          {
            title: '设备信息',
            fields: [
              { p: 'onvif.manufacturer', l: '厂商', t: 'text', dep: 'onvif.enable' },
              { p: 'onvif.model', l: '型号', t: 'text', dep: 'onvif.enable' },
              { p: 'onvif.firmware_version', l: '固件版本', t: 'text', dep: 'onvif.enable' },
              { p: 'onvif.serial_number', l: '序列号', t: 'text', dep: 'onvif.enable' },
              { p: 'onvif.hardware_id', l: '硬件标识', t: 'text', dep: 'onvif.enable' },
              { p: 'onvif.hostname', l: '主机名', t: 'text', dep: 'onvif.enable' },
              { p: 'onvif.scopes', l: 'Scopes', t: 'text', wide: true, dep: 'onvif.enable', hint: '多个 scope 用空格分隔，留空使用默认' },
            ],
          },
          {
            title: '码流与默认参数',
            fields: [
              { p: 'onvif.streams', l: '可用码流', t: 'text', dep: 'onvif.enable', hint: '逗号分隔，例如 main,sub' },
              { p: 'onvif.default_width', l: '默认宽', t: 'number', unit: 'px', min: 1, max: 8192, dep: 'onvif.enable' },
              { p: 'onvif.default_height', l: '默认高', t: 'number', unit: 'px', min: 1, max: 8192, dep: 'onvif.enable' },
              { p: 'onvif.default_fps', l: '默认帧率', t: 'number', unit: 'fps', min: 1, max: 120, dep: 'onvif.enable' },
              { p: 'onvif.default_bitrate_kbps', l: '默认码率', t: 'number', unit: 'kbps', min: 1, dep: 'onvif.enable' },
            ],
          },
        ],
      },
      {
        id: 'gb28181', title: 'GB28181', icon: 'network',
        groups: [
          {
            title: '平台接入',
            fields: [
              { p: 'gb28181.enable', l: '启用 GB28181', t: 'bool' },
              { p: 'gb28181.device_id', l: '设备编码', t: 'text', dep: 'gb28181.enable', hint: '20 位国标编码' },
              { p: 'gb28181.channel_id', l: '通道编码', t: 'text', dep: 'gb28181.enable' },
              { p: 'gb28181.server_id', l: '平台编码', t: 'text', dep: 'gb28181.enable' },
              { p: 'gb28181.server_addr', l: '平台地址', t: 'text', dep: 'gb28181.enable' },
              { p: 'gb28181.server_port', l: '平台端口', t: 'number', unit: 'port', min: 1, max: 65535, dep: 'gb28181.enable' },
              { p: 'gb28181.local_port', l: '本地 SIP 端口', t: 'number', unit: 'port', min: 1, max: 65535, dep: 'gb28181.enable' },
              { p: 'gb28181.domain', l: '域', t: 'text', dep: 'gb28181.enable' },
              { p: 'gb28181.user', l: 'SIP 用户名', t: 'text', dep: 'gb28181.enable' },
              { p: 'gb28181.password', l: 'SIP 密码', t: 'text', dep: 'gb28181.enable', secret: true },
            ],
          },
          {
            title: '设备与媒体',
            fields: [
              { p: 'gb28181.device_name', l: '设备名称', t: 'text', dep: 'gb28181.enable' },
              { p: 'gb28181.manufacturer', l: '厂商', t: 'text', dep: 'gb28181.enable' },
              { p: 'gb28181.model', l: '型号', t: 'text', dep: 'gb28181.enable' },
              { p: 'gb28181.app', l: '媒体应用名', t: 'text', dep: 'gb28181.enable' },
              { p: 'gb28181.stream', l: '默认码流', t: 'segment', opts: [['main', '主码流'], ['sub', '子码流']], dep: 'gb28181.enable' },
              { p: 'gb28181.keepalive_sec', l: '心跳间隔', t: 'number', unit: 's', min: 5, max: 3600, dep: 'gb28181.enable' },
              { p: 'gb28181.expires', l: '注册有效期', t: 'number', unit: 's', min: 60, max: 86400, dep: 'gb28181.enable' },
              { p: 'gb28181.rtp_port_min', l: 'RTP 起始端口', t: 'number', min: 1024, max: 65535, dep: 'gb28181.enable' },
              { p: 'gb28181.rtp_port_max', l: 'RTP 结束端口', t: 'number', min: 1024, max: 65535, dep: 'gb28181.enable' },
            ],
          },
        ],
      },
    ],
  },
  {
    id: 'system', title: '系统',
    items: [
      { id: 'system', title: '设备信息', kind: 'system', icon: 'info' },
    ],
  },
];

/** 按 id 查找页面定义，返回 { section, group }。 */
export function findSection(id) {
  if (id === PREVIEW.id) {
    return { section: PREVIEW, group: null };
  }
  for (const g of NAV_GROUPS) {
    for (const it of g.items) {
      if (it.id === id) {
        return { section: it, group: g };
      }
    }
  }
  return { section: PREVIEW, group: null };
}

/** 所有配置型页面（用于保存前全量校验）。 */
export function configSections() {
  const out = [];
  for (const g of NAV_GROUPS) {
    for (const it of g.items) {
      if (it.groups) {
        out.push(it);
      }
    }
  }
  return out;
}
