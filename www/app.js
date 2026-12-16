'use strict';

let CONFIG = null;
let CAP = null;
let currentId = null;

/* ---- 配置分段与字段（路径对应 ipc_mini.json） ---- */
const SECTIONS = [
  { id: 'device', title: '设备 / 传感器', fields: [
    { p: 'sensor.name',   l: '传感器型号', t: 'text' },
    { p: 'sensor.width',  l: '采集宽',     t: 'number' },
    { p: 'sensor.height', l: '采集高',     t: 'number' },
    { p: 'sensor.fps',    l: '采集帧率',   t: 'number' },
    { p: 'sensor.wdr',    l: 'WDR 模式',   t: 'number' },
    { p: 'sensor.lane_mode', l: 'Lane 模式', t: 'number' },
  ]},
  { id: 'audio', title: '音频', fields: [
    { p: 'audio.enable',     l: '启用音频',   t: 'bool' },
    { p: 'audio.microphone', l: '麦克风输入', t: 'bool' },
    { p: 'audio.codec',      l: '编码',       t: 'select', opts: [['G711U','G711U'],['AAC','AAC']] },
  ]},
  { id: 'main', title: '视音频 / 主码流', fields: [
    { p: 'streams.main.enable',  l: '启用',   t: 'bool' },
    { p: 'streams.main.start',   l: '启动时机', t: 'select', opts: [['boot','开机'],['on_demand','按需']] },
    { p: 'streams.main.encoder.mode', l: '编码模式', t: 'select',
      opts: [['H264_CBR','H264 CBR'],['H264_VBR','H264 VBR'],['H265_CBR','H265 CBR'],['H265_VBR','H265 VBR']] },
    { p: 'streams.main.encoder.width',  l: '宽',       t: 'number' },
    { p: 'streams.main.encoder.height', l: '高',       t: 'number' },
    { p: 'streams.main.encoder.fps',    l: '帧率',     t: 'number' },
    { p: 'streams.main.encoder.bitrate_kbps', l: '码率(kbps)', t: 'number' },
    { p: 'streams.main.encoder.svc',    l: 'SVC',      t: 'bool' },
    { p: 'streams.main.osd.enable',     l: 'OSD 时间', t: 'bool' },
    { p: 'streams.main.osd.x',          l: 'OSD X',    t: 'number' },
    { p: 'streams.main.osd.y',          l: 'OSD Y',    t: 'number' },
    { p: 'streams.main.osd.font_size',  l: 'OSD 字号', t: 'number' },
  ]},
  { id: 'sub', title: '视音频 / 子码流', fields: [
    { p: 'streams.sub.enable',  l: '启用',   t: 'bool' },
    { p: 'streams.sub.start',   l: '启动时机', t: 'select', opts: [['boot','开机'],['on_demand','按需']] },
    { p: 'streams.sub.encoder.mode', l: '编码模式', t: 'select',
      opts: [['inherit','继承主码流'],['H264_CBR','H264 CBR'],['H264_VBR','H264 VBR'],['H265_CBR','H265 CBR'],['H265_VBR','H265 VBR']] },
    { p: 'streams.sub.encoder.width',  l: '宽',       t: 'number' },
    { p: 'streams.sub.encoder.height', l: '高',       t: 'number' },
    { p: 'streams.sub.encoder.fps',    l: '帧率',     t: 'number' },
    { p: 'streams.sub.encoder.bitrate_kbps', l: '码率(kbps)', t: 'number' },
  ]},
  { id: 'ai', title: 'AI 智能分析', gate: (c) => !!c.aiEngine, fields: [
    { p: 'streams.ai.enable',  l: '启用 AI',   t: 'bool' },
    { p: 'streams.ai.start',   l: '启动时机', t: 'select', opts: [['boot','开机'],['on_demand','按需']] },
    { p: 'streams.ai.engine',  l: '引擎',      t: 'text' },
    { p: 'streams.ai.model',   l: '模型',      t: 'text' },
    { p: 'streams.ai.acl',     l: 'ACL 配置',  t: 'text' },
    { p: 'streams.ai.width',   l: '输入宽',    t: 'number' },
    { p: 'streams.ai.height',  l: '输入高',    t: 'number' },
    { p: 'streams.ai.fps',     l: '推理帧率',  t: 'number' },
    { p: 'streams.ai.idle_stop_sec', l: '空闲停止(s)', t: 'number' },
  ]},
  { id: 'record', title: '录像', fields: [
    { p: 'record.enable',       l: '启用录像', t: 'bool' },
    { p: 'record.stream',       l: '录像流',   t: 'select', opts: [['main','主码流'],['sub','子码流']] },
    { p: 'record.audio',        l: '含音频',   t: 'bool' },
    { p: 'record.segment_sec',  l: '分片秒',   t: 'number' },
    { p: 'record.retain_sec',   l: '保留秒',   t: 'number' },
    { p: 'record.max_bytes_mb', l: '总量上限(MB)', t: 'number' },
    { p: 'record.directory',    l: '目录',     t: 'text' },
    { p: 'record.upload_url',   l: '上传地址', t: 'text', wide: true },
  ]},
  { id: 'webrtc', title: 'WebRTC 预览', fields: [
    { p: 'webrtc.enable',        l: '启用',     t: 'bool' },
    { p: 'webrtc.signaling_url', l: '信令地址', t: 'text', wide: true },
    { p: 'webrtc.room',          l: '房间',     t: 'text' },
    { p: 'webrtc.preview',       l: '预览流',   t: 'select', opts: [['main','主码流'],['sub','子码流'],['ai','AI']] },
    { p: 'webrtc.send_detections', l: '发送检测坐标', t: 'bool' },
    { p: 'webrtc.max_viewers',   l: '最大观看数', t: 'number' },
  ]},
  { id: 'push', title: '推流 / 检测上报', fields: [
    { p: 'push.host',        l: 'zmedia-fusion 主机', t: 'text' },
    { p: 'push.port',        l: 'RTP 端口(0=日志)',  t: 'number' },
    { p: 'push.app',         l: 'app',   t: 'text' },
    { p: 'push.stream',      l: 'stream', t: 'text' },
    { p: 'push.stream_id',   l: '推流路', t: 'number' },
    { p: 'push.detect_host', l: '检测上报主机', t: 'text' },
    { p: 'push.detect_port', l: '检测上报端口(0=关)', t: 'number' },
  ]},
  { id: 'events', title: '事件规则（区域入侵 / 越界）', fields: [
    { p: '__events', l: '规则（JSON 数组）', t: 'textarea', wide: true },
  ]},
];

/* ---- 工具 ---- */
function getPath(obj, path) {
  return path.split('.').reduce((o, k) => (o == null ? undefined : o[k]), obj);
}
function setPath(obj, path, val) {
  const ks = path.split('.');
  let o = obj;
  for (let i = 0; i < ks.length - 1; i++) {
    if (o[ks[i]] == null || typeof o[ks[i]] !== 'object') o[ks[i]] = {};
    o = o[ks[i]];
  }
  o[ks[ks.length - 1]] = val;
}
function el(tag, cls, txt) {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (txt != null) e.textContent = txt;
  return e;
}

/* ---- 渲染 ---- */
function renderNav() {
  const nav = document.getElementById('nav');
  nav.innerHTML = '';
  SECTIONS.forEach((sec) => {
    const gated = sec.gate ? !sec.gate(CAP || {}) : false;
    const item = el('div', 'item' + (gated ? ' disabled' : ''), sec.title);
    if (!gated) item.onclick = () => selectSection(sec.id);
    nav.appendChild(item);
  });
}

function renderDevInfo() {
  const c = CAP || {};
  const res = c.width ? `${c.width}x${c.height}@${c.fps}` : '';
  const badges = [];
  if (c.h265) badges.push('H265');
  if (c.audio) badges.push('Audio');
  if (c.ai) badges.push('AI:' + (c.aiEngine || ''));
  if (c.record) badges.push('Record');
  document.getElementById('devInfo').textContent =
    `${c.sensor || 'sensor'} ${res}  [${badges.join(' | ')}]`;
}

function renderForm(sec) {
  document.getElementById('sectionTitle').textContent = sec.title;
  const form = document.getElementById('form');
  form.innerHTML = '';
  sec.fields.forEach((f) => {
    const wrap = el('div', 'field' + (f.wide ? ' wide' : ''));
    wrap.appendChild(el('label', null, f.l));
    let input;
    if (f.t === 'textarea') {
      input = document.createElement('textarea');
      input.value = JSON.stringify(CONFIG.events || [], null, 2);
      input.oninput = () => {
        try { CONFIG.events = JSON.parse(input.value); input.style.borderColor = ''; }
        catch (e) { input.style.borderColor = '#d9534f'; }
      };
    } else if (f.t === 'bool') {
      const line = el('div', 'checkline');
      input = document.createElement('input');
      input.type = 'checkbox';
      input.checked = !!getPath(CONFIG, f.p);
      input.onchange = () => setPath(CONFIG, f.p, input.checked);
      line.appendChild(input);
      wrap.appendChild(line);
      form.appendChild(wrap);
      return;
    } else if (f.t === 'select') {
      input = document.createElement('select');
      (f.opts || []).forEach(([v, label]) => {
        const o = document.createElement('option');
        o.value = v; o.textContent = label;
        input.appendChild(o);
      });
      input.value = getPath(CONFIG, f.p);
      input.onchange = () => setPath(CONFIG, f.p, input.value);
    } else if (f.t === 'number') {
      input = document.createElement('input');
      input.type = 'number';
      input.value = getPath(CONFIG, f.p);
      input.onchange = () => setPath(CONFIG, f.p, Number(input.value));
    } else {
      input = document.createElement('input');
      input.type = 'text';
      input.value = getPath(CONFIG, f.p) == null ? '' : getPath(CONFIG, f.p);
      input.oninput = () => setPath(CONFIG, f.p, input.value);
    }
    wrap.appendChild(input);
    form.appendChild(wrap);
  });
}

function selectSection(id) {
  currentId = id;
  [...document.querySelectorAll('.sidenav .item')].forEach((n) => n.classList.remove('active'));
  const sec = SECTIONS.find((s) => s.id === id);
  renderNav();
  // re-highlight
  [...document.querySelectorAll('.sidenav .item')].forEach((n) => {
    if (n.textContent === sec.title) n.classList.add('active');
  });
  renderForm(sec);
  document.getElementById('saveMsg').textContent = '';
}

async function save() {
  const msg = document.getElementById('saveMsg');
  msg.className = 'msg';
  const btn = document.getElementById('saveBtn');
  btn.disabled = true;
  try {
    const r = await fetch('/api/config', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(CONFIG),
    });
    const j = await r.json().catch(() => ({}));
    if (r.ok && j.code === 0) {
      msg.textContent = '已保存。结构性配置需重启进程生效。';
    } else {
      msg.className = 'msg err';
      msg.textContent = '保存失败: ' + (j.msg || r.status);
    }
  } catch (e) {
    msg.className = 'msg err';
    msg.textContent = '保存失败: ' + e;
  } finally {
    btn.disabled = false;
  }
}

async function pollStatus() {
  try {
    const j = await fetch('/api/status').then((r) => r.json());
    const s = j.uptime_s || 0;
    const h = Math.floor(s / 3600), m = Math.floor((s % 3600) / 60);
    document.getElementById('statusInfo').textContent = `运行 ${h}h${m}m`;
  } catch (e) { /* ignore */ }
}

async function boot() {
  try {
    CAP = await fetch('/api/capabilities').then((r) => r.json());
  } catch (e) { CAP = {}; }
  try {
    CONFIG = await fetch('/api/config').then((r) => r.json());
  } catch (e) { CONFIG = {}; }
  renderDevInfo();
  document.getElementById('saveBtn').onclick = save;
  const first = SECTIONS.find((s) => !(s.gate && !s.gate(CAP))) || SECTIONS[0];
  selectSection(first.id);
  pollStatus();
  setInterval(pollStatus, 5000);
}

boot();
