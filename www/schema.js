'use strict';

/*
 * 管理台页面结构 + 字段定义（与 etc/ 配置及 docs/config.md 一一对应）
 *
 * 字段类型：
 *   text    文本输入
 *   number  数值输入（min / max / unit / check）
 *   bool    开关
 *   select  下拉选择（opts: [[value, label], ...]）
 *   segment 分段选择（opts 同上）
 *   events  事件规则 JSON 数组（特殊编辑器）
 * 其它字段：
 *   dep     依赖的布尔字段路径；为 false 时该项置灰不可编辑
 *   check   (n, cfg) => 错误文案（空串表示通过），用于跨字段校验
 *   hint    字段下方说明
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

export const PREVIEW = { id: 'preview', title: '实时预览', kind: 'preview' };

export const NAV_GROUPS = [
  {
    id: 'media', title: '视音频',
    items: [
      {
        id: 'device', title: '设备 / 传感器',
        groups: [{
          fields: [
            { p: 'sensor.name', l: '传感器型号', t: 'text' },
            { p: 'sensor.width', l: '采集宽', t: 'number', unit: 'px', min: 1 },
            { p: 'sensor.height', l: '采集高', t: 'number', unit: 'px', min: 1 },
            { p: 'sensor.fps', l: '采集帧率', t: 'number', unit: 'fps', min: 1, max: 120 },
            { p: 'sensor.wdr', l: 'WDR 模式', t: 'number', min: 0 },
            { p: 'sensor.lane_mode', l: 'Lane 模式', t: 'number', min: 0 },
          ],
        }],
      },
      {
        id: 'main', title: '主码流',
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
              { p: 'streams.main.encoder.svc', l: 'SVC', t: 'bool', dep: 'streams.main.enable' },
            ],
          },
        ],
      },
      {
        id: 'sub', title: '子码流',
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
        id: 'audio', title: '音频',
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
        id: 'osd', title: 'OSD 叠加',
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
        id: 'ai', title: 'AI 智能分析', gate: (c) => !!c.aiEngine,
        groups: [{
          title: '推理参数',
          fields: [
            { p: 'streams.ai.enable', l: '启用 AI', t: 'bool' },
            { p: 'streams.ai.start', l: '启动时机', t: 'segment', opts: START_OPTS, dep: 'streams.ai.enable' },
            { p: 'streams.ai.engine', l: '引擎', t: 'text', dep: 'streams.ai.enable' },
            { p: 'streams.ai.model', l: '模型', t: 'text', dep: 'streams.ai.enable' },
            { p: 'streams.ai.acl', l: 'ACL 配置', t: 'text', dep: 'streams.ai.enable' },
            { p: 'streams.ai.width', l: '输入宽', t: 'number', unit: 'px', min: 1, dep: 'streams.ai.enable' },
            { p: 'streams.ai.height', l: '输入高', t: 'number', unit: 'px', min: 1, dep: 'streams.ai.enable' },
            { p: 'streams.ai.fps', l: '推理帧率', t: 'number', unit: 'fps', min: 1, max: 120, dep: 'streams.ai.enable' },
            { p: 'streams.ai.idle_stop_sec', l: '空闲停止', t: 'number', unit: 's', min: 0, dep: 'streams.ai.enable' },
          ],
        }],
      },
      {
        id: 'events', title: '事件规则',
        groups: [{
          title: '区域入侵 / 越界规则',
          fields: [
            { p: 'events', l: '规则（JSON 数组）', t: 'events', wide: true, hint: '当前为 JSON 编辑；可视化区域绘制在后续版本提供。' },
          ],
        }],
      },
    ],
  },
  {
    id: 'storage', title: '存储',
    items: [
      {
        id: 'record', title: '录像',
        groups: [{
          title: '录像与分片',
          fields: [
            { p: 'record.enable', l: '启用录像', t: 'bool' },
            { p: 'record.stream', l: '录像流', t: 'segment', opts: [['main', '主码流'], ['sub', '子码流']], dep: 'record.enable' },
            { p: 'record.format', l: '封装格式', t: 'segment', opts: [['ps', 'PS'], ['mp4', 'MP4'], ['fmp4', 'fMP4']], dep: 'record.enable', hint: '切换格式/录像流会重启录制任务；目录、分片、保留、上限改动需重启进程' },
            { p: 'record.audio', l: '含音频', t: 'bool', dep: 'record.enable' },
            { p: 'record.segment_sec', l: '分片时长', t: 'number', unit: 's', min: 1, dep: 'record.enable' },
            { p: 'record.retain_sec', l: '保留时长', t: 'number', unit: 's', min: 0, dep: 'record.enable' },
            { p: 'record.max_bytes_mb', l: '总量上限', t: 'number', unit: 'MB', min: 0, dep: 'record.enable' },
            { p: 'record.directory', l: '录像目录', t: 'text', wide: true, dep: 'record.enable' },
            { p: 'record.upload_url', l: '上传地址', t: 'text', wide: true, dep: 'record.enable' },
          ],
        }],
      },
    ],
  },
  {
    id: 'network', title: '网络',
    items: [
      {
        id: 'webrtc', title: 'WebRTC 预览',
        groups: [{
          title: '信令与预览',
          fields: [
            { p: 'webrtc.enable', l: '启用', t: 'bool' },
            { p: 'webrtc.signaling_url', l: '信令地址', t: 'text', wide: true, dep: 'webrtc.enable', hint: 'ws:// 或 wss:// 开头的云端信令地址' },
            { p: 'webrtc.signaling_token', l: '观看令牌', t: 'text', wide: true, dep: 'webrtc.enable', hint: '云端签发的 viewer 角色 token（本地预览页连信令与播放用）' },
            { p: 'webrtc.room', l: '房间', t: 'text', dep: 'webrtc.enable' },
            { p: 'webrtc.preview', l: '预览流', t: 'segment', opts: [['main', '主码流'], ['sub', '子码流'], ['ai', 'AI']], dep: 'webrtc.enable' },
            { p: 'webrtc.send_detections', l: '发送检测坐标', t: 'bool', dep: 'webrtc.enable' },
            { p: 'webrtc.max_viewers', l: '最大观看数', t: 'number', min: 0, dep: 'webrtc.enable' },
          ],
        }],
      },
      {
        id: 'push', title: '推流 / 检测上报',
        groups: [
          {
            title: '推流目标',
            fields: [
              { p: 'push.host', l: 'zmedia-fusion 主机', t: 'text' },
              { p: 'push.port', l: 'RTP 端口', t: 'number', min: 0, max: 65535, hint: '0 = 只写日志不发送' },
              { p: 'push.app', l: 'app', t: 'text' },
              { p: 'push.stream', l: 'stream', t: 'text' },
              { p: 'push.stream_id', l: '推流路', t: 'number', min: 0 },
            ],
          },
          {
            title: '检测上报',
            fields: [
              { p: 'push.detect_host', l: '检测上报主机', t: 'text' },
              { p: 'push.detect_port', l: '检测上报端口', t: 'number', min: 0, max: 65535, hint: '0 = 关闭上报' },
            ],
          },
        ],
      },
      {
        id: 'onvif', title: 'ONVIF',
        groups: [
          {
            title: 'ONVIF 服务',
            fields: [
              { p: 'onvif.enable', l: '启用 ONVIF', t: 'bool', hint: '写入 zms 配置 [onvif] 段，保存后需重启进程生效' },
              { p: 'onvif.discovery', l: '设备发现', t: 'bool', dep: 'onvif.enable', hint: '开启 WS-Discovery，局域网内可被搜索到' },
              { p: 'onvif.user', l: '用户名', t: 'text', dep: 'onvif.enable' },
              { p: 'onvif.password', l: '密码', t: 'text', dep: 'onvif.enable', hint: '显示为掩码表示保持原值；输入新值即修改' },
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
              { p: 'onvif.scopes', l: 'Scopes', t: 'text', wide: true, dep: 'onvif.enable', hint: '空格分隔的 ONVIF scope 列表，留空使用默认' },
            ],
          },
          {
            title: '码流与默认参数',
            fields: [
              { p: 'onvif.streams', l: '可用码流', t: 'text', dep: 'onvif.enable', hint: '逗号分隔：main,sub' },
              { p: 'onvif.default_width', l: '默认宽', t: 'number', unit: 'px', min: 1, max: 8192, dep: 'onvif.enable' },
              { p: 'onvif.default_height', l: '默认高', t: 'number', unit: 'px', min: 1, max: 8192, dep: 'onvif.enable' },
              { p: 'onvif.default_fps', l: '默认帧率', t: 'number', unit: 'fps', min: 1, max: 120, dep: 'onvif.enable' },
              { p: 'onvif.default_bitrate_kbps', l: '默认码率', t: 'number', unit: 'kbps', min: 1, dep: 'onvif.enable' },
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
              { p: 'gb28181.enable', l: '启用 GB28181', t: 'bool', hint: '写入 zms 配置 [gb28181] 段，保存后需重启进程生效' },
              { p: 'gb28181.device_id', l: '设备编码', t: 'text', dep: 'gb28181.enable', hint: '20 位 GB28181 国标编码' },
              { p: 'gb28181.channel_id', l: '通道编码', t: 'text', dep: 'gb28181.enable' },
              { p: 'gb28181.server_id', l: '平台编码', t: 'text', dep: 'gb28181.enable' },
              { p: 'gb28181.server_addr', l: '平台地址', t: 'text', dep: 'gb28181.enable' },
              { p: 'gb28181.server_port', l: '平台端口', t: 'number', unit: 'port', min: 1, max: 65535, dep: 'gb28181.enable' },
              { p: 'gb28181.local_port', l: '本地 SIP 端口', t: 'number', unit: 'port', min: 1, max: 65535, dep: 'gb28181.enable' },
              { p: 'gb28181.domain', l: '域', t: 'text', dep: 'gb28181.enable' },
              { p: 'gb28181.user', l: 'SIP 用户名', t: 'text', dep: 'gb28181.enable' },
              { p: 'gb28181.password', l: 'SIP 密码', t: 'text', dep: 'gb28181.enable', hint: '显示为掩码表示保持原值；输入新值即修改' },
            ],
          },
          {
            title: '设备与媒体',
            fields: [
              { p: 'gb28181.device_name', l: '设备名称', t: 'text', dep: 'gb28181.enable' },
              { p: 'gb28181.manufacturer', l: '厂商', t: 'text', dep: 'gb28181.enable' },
              { p: 'gb28181.model', l: '型号', t: 'text', dep: 'gb28181.enable' },
              { p: 'gb28181.app', l: '媒体 app', t: 'text', dep: 'gb28181.enable' },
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
      { id: 'system', title: '设备信息 / 维护', kind: 'system' },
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
