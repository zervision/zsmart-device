'use strict';

import {
  MODULES, PREVIEW, PAGES, ICONS,
  findPage, pagesOfModule, configTabs,
} from './schema.js';
import { createPlayer } from './preview.js';

const state = {
  config: null,      /* 当前编辑中的配置对象 */
  baseline: '',      /* 上次从设备读取/保存成功的配置快照（JSON 串） */
  cap: null,         /* /api/capabilities */
  user: '',          /* 登录账号 */
  status: { uptime_s: 0, time_ms: 0, timezone: '' },
  moduleId: 'preview',
  pageId: 'preview',
  tabId: null,
  streamSel: {},     /* tabId -> main | sub（页内码流切换） */
  controls: [],      /* 当前页面的字段控件集合 */
  player: null,      /* 实时预览播放器实例（离开页面时销毁） */
  timers: [],        /* 当前页面的定时器（离开页面时清理） */
};

/* ── 工具 ─────────────────────────────────────────────────────────────── */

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

/** 线性图标（innerHTML 来自 schema.js 静态常量）。 */
function icon(name, size) {
  const s = size || 18;
  const span = el('span', 'icon');
  span.innerHTML =
    `<svg viewBox="0 0 24 24" width="${s}" height="${s}" fill="none" stroke="currentColor"` +
    ` stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round">${ICONS[name] || ''}</svg>`;
  return span;
}

function fmtUptime(s) {
  const d = Math.floor(s / 86400);
  const h = Math.floor((s % 86400) / 3600);
  const m = Math.floor((s % 3600) / 60);
  if (d > 0) return `${d}天${h}小时`;
  return `${h}小时${m}分`;
}

function pad2(n) { return String(n).padStart(2, '0'); }

function fmtDateTime(d) {
  return `${d.getFullYear()}-${pad2(d.getMonth() + 1)}-${pad2(d.getDate())} ` +
    `${pad2(d.getHours())}:${pad2(d.getMinutes())}:${pad2(d.getSeconds())}`;
}


function toast(msg, kind) {
  const wrap = document.getElementById('toastWrap');
  const t = el('div', 'toast ' + (kind || 'ok'), msg);
  wrap.appendChild(t);
  setTimeout(() => {
    t.classList.add('out');
    setTimeout(() => t.remove(), 260);
  }, 4200);
}

/* 统一请求：401 直接回登录页 */
async function apiFetch(url, opts) {
  const r = await fetch(url, opts);
  if (r.status === 401) {
    location.replace('/login.html');
    throw new Error('unauthorized');
  }
  return r;
}

function snapshotUrl(stream) {
  return `/api/snapshot?stream=${encodeURIComponent(stream)}&t=${Date.now()}`;
}

function clearPageTimers() {
  for (const t of state.timers) clearInterval(t);
  state.timers = [];
}

function destroyPlayer() {
  if (state.player) {
    state.player.destroy();
    state.player = null;
  }
}

/* ── 配置路径 → 用户可读名称（用于保存结果提示） ─────────────────────── */

const PATH_LABELS = (() => {
  const map = { events: '事件规则', video_codec: '视频编码', audio_codec: '音频编码' };
  const register = (fields, stream) => {
    for (const f of fields) {
      if (!f.p || !f.l) continue;
      const p = f.p.replace('{s}', stream || 'main');
      if (p.includes('{s}')) continue;
      map[p] = f.l;
    }
  };
  for (const { tab } of configTabs()) {
    for (const g of (tab.groups || [])) {
      for (const f of g.fields) {
        if (f.p && f.p.includes('{s}')) {
          register([f], 'main');
          register([f], 'sub');
        } else {
          register([f]);
        }
      }
    }
  }
  return map;
})();

const TOP_LABELS = {
  sensor: '传感器',
  streams: '码流',
  audio: '音频',
  record: '录像',
  push: '推流',
  webrtc: '本地预览',
  signaling: '云平台',
  onvif: 'ONVIF',
  gb28181: 'GB28181',
  time: '系统时间',
  device: '设备信息',
  device_id: '设备 ID',
  alarm: '报警联动',
};

const STREAM_FIELD_LABELS = {
  'encoder.mode': '编码格式',
  'encoder.rc_mode': '码率类型',
  'encoder.width': '分辨率',
  'encoder.height': '分辨率',
  'encoder.fps': '视频帧率',
  'encoder.bitrate_kbps': '码率上限',
  'encoder.svc': 'SVC 分层编码',
  start: '启动时机',
  enable: '启用',
};

function humanPath(p) {
  const sm = /^streams\.(main|sub)\.(.+)$/.exec(p || '');
  if (sm) {
    const prefix = sm[1] === 'main' ? '主码流' : '子码流';
    const rest = sm[2];
    if (rest.startsWith('osd.')) return prefix + ' OSD';
    if (rest === 'enable' && sm[1] === 'sub') return '启用子码流';
    const sub = STREAM_FIELD_LABELS[rest] || PATH_LABELS[p];
    return sub ? `${prefix} ${sub}` : p;
  }
  if (PATH_LABELS[p]) return PATH_LABELS[p];
  const top = String(p).split('.')[0];
  if (TOP_LABELS[top]) return TOP_LABELS[top];
  return p;
}

/* ── 字段解析与校验（DOM 无关，保存前对全量字段复用） ─────────────────── */

function resolvePath(p, stream) {
  return p ? String(p).replace(/\{s\}/g, stream) : p;
}

function currentStream(tab) {
  return state.streamSel[tab.id] || 'main';
}

function resolveField(f, stream) {
  const out = { ...f };
  if (out.p) out.p = resolvePath(out.p, stream);
  if (out.dep) out.dep = resolvePath(out.dep, stream);
  if (out.pW) out.pW = resolvePath(out.pW, stream);
  if (out.pH) out.pH = resolvePath(out.pH, stream);
  out.stream = stream || 'main';
  return out;
}

function validateEvents(list) {
  if (!Array.isArray(list)) return '规则格式错误';
  const ptOk = (p) => Array.isArray(p) && p.length >= 2 &&
    Number.isFinite(Number(p[0])) && Number.isFinite(Number(p[1]));
  for (let i = 0; i < list.length; i++) {
    const r = list[i] || {};
    const name = r.name || `规则 ${i + 1}`;
    if (r.type === 'line_cross') {
      if (!ptOk(r.line_a) || !ptOk(r.line_b)) return `「${name}」越界线端点缺失`;
      if (Number(r.line_a[0]) === Number(r.line_b[0]) &&
          Number(r.line_a[1]) === Number(r.line_b[1])) {
        return `「${name}」越界线的两个端点不能重合`;
      }
    } else if (!Array.isArray(r.polygon) || r.polygon.length < 3) {
      return `「${name}」区域至少需要 3 个点`;
    }
  }
  return '';
}

function validateNumber(f, n) {
  if (n === null || n === undefined || typeof n !== 'number' || Number.isNaN(n)) {
    return '请输入数字';
  }
  if (f.min != null && n < f.min) return `不能小于 ${f.min}`;
  if (f.max != null && n > f.max) return `不能大于 ${f.max}`;
  if (f.check) return f.check(n, state.config) || '';
  return '';
}

function validateField(f, cfg) {
  if (f.when && !f.when(cfg, f.stream)) {
    return '';
  }
  if (f.dep && !getPath(cfg, f.dep)) {
    return '';
  }
  if (f.t === 'events') {
    return validateEvents(cfg.events == null ? [] : cfg.events);
  }
  if (f.t === 'number' || f.t === 'range') {
    let v = getPath(cfg, f.p);
    if (v == null && f.t === 'range' && f.d != null) v = f.d;
    return validateNumber(f, v);
  }
  if (f.t === 'resolution') {
    const w = getPath(cfg, f.pW);
    const h = getPath(cfg, f.pH);
    const wMin = 1;
    const limW = Number(cfg.sensor?.width) || 0;
    const limH = Number(cfg.sensor?.height) || 0;
    if (!Number.isFinite(w) || w < wMin) return '宽度非法';
    if (!Number.isFinite(h) || h < wMin) return '高度非法';
    if (limW > 0 && (w > limW || h > limH)) return `不能超过采集 ${limW}×${limH}`;
  }
  return '';
}

/* ── 字段控件 ─────────────────────────────────────────────────────────── */

function makeField(def, tab) {
  const stream = currentStream(tab);
  const f = resolveField(def, stream);
  const cfg = state.config;
  const wrap = el('div', 'field' + (f.wide ? ' wide' : ''));
  const row = el('div', 'field-row');
  wrap.appendChild(row);
  let errEl = null;

  const showError = (msg) => {
    if (!errEl) {
      errEl = el('div', 'err-text');
      errEl.hidden = true;
      wrap.appendChild(errEl);
    }
    if (msg) {
      errEl.textContent = msg;
      errEl.hidden = false;
      wrap.classList.add('has-error');
      const adv = wrap.closest('details.adv');
      if (adv) adv.open = true;
    } else {
      errEl.hidden = true;
      wrap.classList.remove('has-error');
    }
  };

  /* 字段提示（现统一不展示，保留空实现避免各分支重复改动） */
  const appendHint = () => {};

  const ctl = {
    f, wrap, stream, tab,
    setDisabled: (d) => { wrap.classList.toggle('is-disabled', d); },
    showError,
    update: null,
    when: def.when || null,
  };

  /* 只读信息行（值由 schema 的 get 动态计算） */
  if (f.t === 'info') {
    row.appendChild(el('label', 'field-label', f.l));
    const ctlEl = el('div', 'field-ctl');
    let text = f.text || '';
    if (typeof f.get === 'function') {
      try { text = f.get(state.config || {}) || '—'; } catch (_) { text = '—'; }
    }
    ctlEl.appendChild(el('div', 'info-value', String(text)));
    row.appendChild(ctlEl);
    return ctl;
  }

  /* 提示条（无路径、无控件） */
  if (f.t === 'note') {
    wrap.classList.add('note-row');
    wrap.appendChild(el('div', 'note', f.text || ''));
    return ctl;
  }

  /* 实时时钟 */
  if (f.t === 'clock') {
    row.appendChild(el('label', 'field-label', f.l));
    const ctlEl = el('div', 'field-ctl');
    const val = el('div', 'clock-value', '—');
    ctlEl.appendChild(val);
    row.appendChild(ctlEl);
    const render = () => { val.textContent = fmtDateTime(now()); };
    render();
    state.timers.push(setInterval(render, 500));
    return ctl;
  }

  /* 滑杆（亮度/对比度/饱和度/锐度等 0..100） */
  if (f.t === 'range') {
    row.appendChild(el('label', 'field-label', f.l));
    const ctlEl = el('div', 'field-ctl');
    const line = el('div', 'range-wrap');
    const input = document.createElement('input');
    input.type = 'range';
    input.className = 'range-input';
    input.min = String(f.min != null ? f.min : 0);
    input.max = String(f.max != null ? f.max : 100);
    input.step = String(f.step != null ? f.step : 1);
    const raw = getPath(cfg, f.p);
    const cur = raw == null ? (f.d != null ? f.d : input.min) : raw;
    input.value = String(cur);
    const val = el('span', 'range-val', String(cur));
    input.oninput = () => {
      const n = Number(input.value);
      setPath(state.config, f.p, n);
      val.textContent = String(n);
      afterChange();
    };
    line.appendChild(input);
    line.appendChild(val);
    ctlEl.appendChild(line);
    row.appendChild(ctlEl);
    ctl.setDisabled = (d) => {
      input.disabled = d;
      wrap.classList.toggle('is-disabled', d);
    };
    ctl.update = () => {
      const v = getPath(state.config, f.p);
      const n = v == null ? (f.d != null ? f.d : f.min) : v;
      if (String(input.value) !== String(n)) input.value = String(n);
      val.textContent = String(n);
    };
    return ctl;
  }

  /* 恢复默认按钮（把一组路径重置为给定值） */
  if (f.t === 'reset') {
    wrap.classList.add('reset-row');
    const btn = el('button', 'btn small', f.text || '恢复默认');
    btn.type = 'button';
    btn.onclick = () => {
      Object.entries(f.values || {}).forEach(([p, v]) => setPath(state.config, p, v));
      renderContent();
    };
    wrap.appendChild(btn);
    return ctl;
  }

  /* 手动校时 */
  if (f.t === 'timeset') {
    row.appendChild(el('label', 'field-label', f.l));
    const ctlEl = el('div', 'field-ctl');
    const line = el('div', 'inline-row');
    const input = document.createElement('input');
    input.type = 'datetime-local';
    input.step = '1';
    input.className = 'plain-input';
    input.value = toDatetimeLocal(now());
    const btn = el('button', 'btn', '立即校准');
    btn.type = 'button';
    btn.onclick = async () => {
      const d = new Date(input.value);
      if (Number.isNaN(d.getTime())) { toast('时间格式无效', 'err'); return; }
      try {
        const r = await apiFetch('/api/time', {
          method: 'POST',
          headers: { 'Content-Type': 'application/json' },
          body: JSON.stringify({ epoch_ms: d.getTime() }),
        });
        const j = await r.json().catch(() => ({}));
        if (r.ok && j.code === 0) {
          state.clockOffset = (j.epoch_ms || d.getTime()) - Date.now();
          toast('设备时间已校准', 'ok');
        } else {
          toast('校时失败：' + (j.msg || r.status), 'err');
        }
      } catch (e) {
        if (e.message !== 'unauthorized') toast('校时失败：' + e, 'err');
      }
    };
    line.appendChild(input);
    line.appendChild(btn);
    ctlEl.appendChild(line);
    row.appendChild(ctlEl);
    appendHint();
    return ctl;
  }

  /* OSD 显示内容（多个布尔开关） */
  if (f.t === 'osdflags') {
    row.appendChild(el('label', 'field-label', f.l));
    const ctlEl = el('div', 'field-ctl');
    const chips = el('div', 'chip-group');
    const items = [
      ['show_name', '通道名称'],
      ['show_date', '日期'],
      ['show_time', '时间'],
    ];
    const base = `streams.${stream}.osd.`;
    /* 与后端 TimeOsdConfig 默认值一致：缺省时日期/时间默认显示 */
    const defaults = { show_name: false, show_date: true, show_time: true };
    const valueOf = (key) => {
      const v = getPath(cfg, base + key);
      return v === undefined ? defaults[key] : !!v;
    };
    const chipBtns = [];
    for (const [key, label] of items) {
      const b = el('button', 'chip' + (valueOf(key) ? ' active' : ''), label);
      b.type = 'button';
      b.onclick = () => {
        /* 首次编辑时把四个开关全部落盘，避免缺省值与显示状态不一致 */
        items.forEach(([k]) => {
          if (getPath(cfg, base + k) === undefined) setPath(cfg, base + k, defaults[k]);
        });
        const next = !getPath(cfg, base + key);
        setPath(cfg, base + key, next);
        items.forEach(([k]) => {
          const btn = chipBtns[items.findIndex((x) => x[0] === k)];
          if (btn) btn.classList.toggle('active', !!getPath(cfg, base + k));
        });
        afterChange();
      };
      chipBtns.push(b);
      chips.appendChild(b);
    }
    ctlEl.appendChild(chips);
    row.appendChild(ctlEl);
    appendHint();
    ctl.setDisabled = (d) => {
      chipBtns.forEach((b) => { b.disabled = d; });
      wrap.classList.toggle('is-disabled', d);
    };
    return ctl;
  }

  /* 数组多选（signaling.streams 等） */
  if (f.t === 'flags') {
    row.appendChild(el('label', 'field-label', f.l));
    const ctlEl = el('div', 'field-ctl');
    const chips = el('div', 'chip-group');
    const btns = [];
    for (const [val, label] of (f.opts || [])) {
      const b = el('button', 'chip', label);
      b.type = 'button';
      b.onclick = () => { toggleArrayValue(f.p, val, btns, afterChange); };
      btns.push({ btn: b, v: val });
      chips.appendChild(b);
    }
    syncArrayChips(f.p, btns);
    ctlEl.appendChild(chips);
    row.appendChild(ctlEl);
    appendHint();
    ctl.setDisabled = (d) => {
      btns.forEach((x) => { x.btn.disabled = d; });
      wrap.classList.toggle('is-disabled', d);
    };
    return ctl;
  }

  /* 开关 */
  if (f.t === 'bool') {
    wrap.classList.add('boolean');
    row.appendChild(el('span', 'field-label', f.l));
    const sw = el('label', 'switch');
    const input = document.createElement('input');
    input.type = 'checkbox';
    input.checked = !!getPath(cfg, f.p);
    input.onchange = () => {
      setPath(state.config, f.p, input.checked);
      afterChange();
    };
    sw.appendChild(input);
    sw.appendChild(el('span', 'track'));
    row.appendChild(sw);
    appendHint();
    ctl.setDisabled = (d) => {
      input.disabled = d;
      wrap.classList.toggle('is-disabled', d);
    };
    return ctl;
  }

  row.appendChild(el('label', 'field-label', f.l));
  const bot = el('div', 'field-ctl');
  row.appendChild(bot);

  /* 分段选择 */
  if (f.t === 'segment') {
    const seg = el('div', 'seg');
    const cur = getPath(cfg, f.p);
    const btns = [];
    (f.opts || []).forEach(([v, text]) => {
      const b = el('button', 'seg-btn' + (cur === v ? ' active' : ''), text);
      b.type = 'button';
      b.onclick = () => {
        btns.forEach((x) => x.btn.classList.remove('active'));
        b.classList.add('active');
        setPath(state.config, f.p, v);
        afterChange();
      };
      btns.push({ btn: b, v });
      seg.appendChild(b);
    });
    bot.appendChild(seg);
    appendHint();
    ctl.setDisabled = (d) => {
      btns.forEach((x) => { x.btn.disabled = d; });
      wrap.classList.toggle('is-disabled', d);
    };
    return ctl;
  }

  /* 下拉选择 */
  if (f.t === 'select') {
    const sel = document.createElement('select');
    (f.opts || []).forEach(([v, text]) => {
      const o = document.createElement('option');
      o.value = v;
      o.textContent = text;
      sel.appendChild(o);
    });
    const cur = getPath(cfg, f.p);
    if (cur != null) sel.value = String(cur);
    sel.onchange = () => {
      setPath(state.config, f.p, sel.value);
      afterChange();
    };
    bot.appendChild(sel);
    appendHint();
    ctl.setDisabled = (d) => {
      sel.disabled = d;
      wrap.classList.toggle('is-disabled', d);
    };
    return ctl;
  }

  /* 分辨率（预设下拉 + 自定义宽高） */
  if (f.t === 'resolution') {
    const sel = document.createElement('select');
    const custom = el('div', 'res-custom');
    const wIn = document.createElement('input');
    wIn.type = 'number'; wIn.min = '1';
    const xSep = el('span', 'res-x', '×');
    const hIn = document.createElement('input');
    hIn.type = 'number'; hIn.min = '1';
    const presets = resolutionPresets();
    const sync = () => {
      const w = Number(getPath(cfg, f.pW)) || 0;
      const h = Number(getPath(cfg, f.pH)) || 0;
      const hit = presets.find(([pw, ph]) => pw === w && ph === h);
      sel.value = hit ? `${hit[0]}x${hit[1]}` : 'custom';
      custom.hidden = !!hit;
      wIn.value = w || '';
      hIn.value = h || '';
    };
    presets.forEach(([w, h]) => {
      const o = document.createElement('option');
      o.value = `${w}x${h}`;
      o.textContent = `${w}×${h}`;
      sel.appendChild(o);
    });
    const oCustom = document.createElement('option');
    oCustom.value = 'custom';
    oCustom.textContent = '自定义';
    sel.appendChild(oCustom);
    sel.onchange = () => {
      if (sel.value === 'custom') {
        custom.hidden = false;
        wIn.focus();
        return;
      }
      const [w, h] = sel.value.split('x').map(Number);
      setPath(state.config, f.pW, w);
      setPath(state.config, f.pH, h);
      sync();
      afterChange();
    };
    const onNum = () => {
      setPath(state.config, f.pW, wIn.value === '' ? null : Number(wIn.value));
      setPath(state.config, f.pH, hIn.value === '' ? null : Number(hIn.value));
      sel.value = 'custom';
      afterChange();
    };
    wIn.oninput = onNum;
    hIn.oninput = onNum;
    custom.appendChild(wIn);
    custom.appendChild(xSep);
    custom.appendChild(hIn);
    bot.appendChild(sel);
    bot.appendChild(custom);
    sync();
    appendHint();
    ctl.setDisabled = (d) => {
      sel.disabled = d;
      wIn.disabled = d;
      hIn.disabled = d;
      wrap.classList.toggle('is-disabled', d);
    };
    return ctl;
  }

  /* 事件规则编辑器 */
  if (f.t === 'events') {
    const editor = makeEventsEditor();
    bot.appendChild(editor);
    return ctl;
  }

  /* 文本 / 数值 / 密码 */
  const box = el('div', 'input-wrap');
  const input = document.createElement('input');
  if (f.t === 'number') {
    input.type = 'number';
    if (f.min != null) input.min = String(f.min);
    if (f.max != null) input.max = String(f.max);
    const v = getPath(cfg, f.p);
    input.value = v == null ? '' : String(v);
    input.oninput = () => {
      const raw = input.value;
      setPath(state.config, f.p, raw === '' ? null : Number(raw));
      afterChange();
    };
  } else {
    input.type = f.secret ? 'password' : 'text';
    const v = getPath(cfg, f.p);
    input.value = v == null ? '' : String(v);
    input.oninput = () => {
      setPath(state.config, f.p, input.value);
      afterChange();
    };
  }
  box.appendChild(input);
  if (f.unit) box.appendChild(el('span', 'unit', f.unit));
  if (f.secret) {
    const MASK = '********';
    const eye = document.createElement('button');
    eye.type = 'button';
    eye.className = 'input-eye';
    eye.title = '显示';
    eye.setAttribute('aria-label', '显示');
    eye.innerHTML = '<svg viewBox="0 0 24 24" width="16" height="16" fill="none" stroke="currentColor" stroke-width="1.8"><path d="M2.5 12S6 5.5 12 5.5 21.5 12 21.5 12 18 18.5 12 18.5 2.5 12 2.5 12Z"/><circle cx="12" cy="12" r="3"/></svg>';
    /* 掩码字段（onvif.password / signaling.token 等）按需向后端取明文；
     * 只看不改时 state.config 仍保持掩码，保存不会把明文写进 overrides。 */
    let hiddenVal = input.value;
    let plain = null;
    const origOnInput = input.oninput;
    input.oninput = () => {
      if (plain !== null) plain = null;
      hiddenVal = input.value;
      origOnInput();
    };
    eye.onclick = async () => {
      if (input.type === 'text') {
        input.value = hiddenVal;
        input.type = 'password';
        eye.title = '显示';
        eye.setAttribute('aria-label', eye.title);
        eye.classList.remove('on');
        return;
      }
      if (hiddenVal === MASK) {
        if (plain == null) {
          try {
            const r = await apiFetch('/api/config/secret?path=' + encodeURIComponent(f.p));
            const j = await r.json().catch(() => ({}));
            if (!r.ok || j.code !== 0) {
              toast('读取明文失败：' + (j.msg || r.status), 'err');
              return;
            }
            plain = j.value == null ? '' : String(j.value);
          } catch (e) {
            if (e.message !== 'unauthorized') toast('读取明文失败：' + e, 'err');
            return;
          }
        }
        input.value = plain;
      }
      input.type = 'text';
      eye.title = '隐藏';
      eye.setAttribute('aria-label', eye.title);
      eye.classList.add('on');
    };
    box.appendChild(eye);
  }
  bot.appendChild(box);
  appendHint();
  ctl.setDisabled = (d) => {
    input.disabled = d;
    wrap.classList.toggle('is-disabled', d);
  };
  return ctl;
}

function toggleArrayValue(path, val, btns, afterChangeFn) {
  const cur = getPath(state.config, path);
  const arr = Array.isArray(cur) ? cur.slice() : [];
  const i = arr.indexOf(val);
  if (i >= 0) arr.splice(i, 1); else arr.push(val);
  if (arr.length === 0) return; /* 至少保留一项 */
  setPath(state.config, path, arr);
  syncArrayChips(path, btns);
  afterChangeFn();
}

function syncArrayChips(path, btns) {
  const cur = getPath(state.config, path);
  const arr = Array.isArray(cur) ? cur : [];
  btns.forEach((x) => x.btn.classList.toggle('active', arr.includes(x.v)));
}

/** 分辨率预设：传感器原生 + 常用档，超过采集能力的不出现。 */
function resolutionPresets() {
  const s = state.cap || {};
  const list = [];
  const add = (w, h) => {
    if (!(w > 0 && h > 0)) return;
    if (s.width > 0 && (w > s.width || h > s.height)) return;
    if (list.some(([x, y]) => x === w && y === h)) return;
    list.push([w, h]);
  };
  add(Number(s.width), Number(s.height));
  add(1920, 1080);
  add(1280, 720);
  add(704, 576);
  add(640, 480);
  add(352, 288);
  return list;
}

/* ── 事件规则编辑器 ───────────────────────────────────────────────────── */

const RULE_TYPE_OPTS = [['intrusion', '区域入侵'], ['line_cross', '越界检测']];
const RULE_TARGET_OPTS = [[0, '人体'], [2, '车辆'], [15, '宠物']];
const RULE_DIRECTION_OPTS = [[0, '双向'], [1, 'A→B'], [2, 'B→A']];

function defaultRule(type, index) {
  if (type === 'line_cross') {
    return {
      name: `越界检测 ${index}`, type: 'line_cross',
      line_a: [0.1, 0.6], line_b: [0.9, 0.6], direction: 0, classes: [0],
    };
  }
  return {
    name: `区域入侵 ${index}`, type: 'intrusion',
    polygon: [[0.25, 0.25], [0.75, 0.25], [0.75, 0.75], [0.25, 0.75]],
    min_dwell_ms: 2000, classes: [0],
  };
}

function makeEventsEditor() {
  const root = el('div', 'events-editor');
  const list = el('div', 'rule-list');
  const foot = el('div', 'rule-foot');
  const addBtn = el('button', 'btn', '+ 添加规则');
  addBtn.type = 'button';
  addBtn.onclick = () => {
    if (!Array.isArray(state.config.events)) state.config.events = [];
    state.config.events.push(defaultRule('intrusion', state.config.events.length + 1));
    renderRows();
    afterChange();
  };
  foot.appendChild(addBtn);
  root.appendChild(list);
  root.appendChild(foot);

  function renderRows() {
    list.innerHTML = '';
    const rules = Array.isArray(state.config.events) ? state.config.events : [];
    if (!rules.length) {
      list.appendChild(el('div', 'rule-empty', '暂无检测规则。点击「添加规则」创建区域入侵或越界检测。'));
      return;
    }
    rules.forEach((rule, i) => list.appendChild(renderRuleCard(rule, i, renderRows)));
  }

  renderRows();
  return root;
}

function renderRuleCard(rule, index, rerender) {
  const card = el('div', 'rule-card');
  const head = el('div', 'rule-head');
  const title = el('span', 'rule-title', `规则 ${index + 1}`);
  const nameIn = document.createElement('input');
  nameIn.type = 'text';
  nameIn.className = 'plain-input rule-name';
  nameIn.placeholder = '规则名称';
  nameIn.value = rule.name || '';
  nameIn.oninput = () => { rule.name = nameIn.value; afterChange(); };
  const del = el('button', 'icon-btn rule-del', '');
  del.type = 'button';
  del.title = '删除规则';
  del.innerHTML = '<svg viewBox="0 0 24 24" width="16" height="16" fill="none" ' +
    'stroke="currentColor" stroke-width="1.7" stroke-linecap="round"><path d="M5 7h14M9 7V5h6v2M7 7l1 12h8l1-12"/></svg>';
  del.onclick = () => {
    state.config.events.splice(index, 1);
    rerender();
    afterChange();
  };
  head.appendChild(title);
  head.appendChild(nameIn);
  head.appendChild(del);
  card.appendChild(head);

  const body = el('div', 'rule-body');

  /* 检测类型 */
  const typeRow = el('div', 'rule-row');
  typeRow.appendChild(el('span', 'rule-label', '检测类型'));
  const typeSel = document.createElement('select');
  RULE_TYPE_OPTS.forEach(([v, t]) => {
    const o = document.createElement('option');
    o.value = v; o.textContent = t;
    typeSel.appendChild(o);
  });
  typeSel.value = rule.type || 'intrusion';
  typeSel.onchange = () => {
    const fresh = defaultRule(typeSel.value, index + 1);
    fresh.name = rule.name || fresh.name;
    fresh.classes = Array.isArray(rule.classes) && rule.classes.length ? rule.classes.slice() : [0];
    Object.keys(rule).forEach((k) => delete rule[k]);
    Object.assign(rule, fresh);
    rerender();
    afterChange();
  };
  typeRow.appendChild(typeSel);
  body.appendChild(typeRow);

  /* 检测目标 */
  const targetRow = el('div', 'rule-row');
  targetRow.appendChild(el('span', 'rule-label', '检测目标'));
  const chips = el('div', 'chip-group');
  const classes = Array.isArray(rule.classes) ? rule.classes : [];
  RULE_TARGET_OPTS.forEach(([id, label]) => {
    const active = classes.length === 0 || classes.includes(id);
    const b = el('button', 'chip' + (active ? ' active' : ''), label);
    b.type = 'button';
    b.onclick = () => {
      /* 空数组 = 全部目标；点选后按显式集合处理 */
      let cur = Array.isArray(rule.classes) && rule.classes.length
        ? rule.classes.slice() : RULE_TARGET_OPTS.map(([v]) => v);
      const i = cur.indexOf(id);
      if (i >= 0) cur.splice(i, 1); else cur.push(id);
      rule.classes = cur;
      rerender();
      afterChange();
    };
    chips.appendChild(b);
  });
  targetRow.appendChild(chips);
  body.appendChild(targetRow);

  /* 类型相关参数 */
  if (rule.type === 'line_cross') {
    const dirRow = el('div', 'rule-row');
    dirRow.appendChild(el('span', 'rule-label', '越界方向'));
    const dirSel = document.createElement('select');
    RULE_DIRECTION_OPTS.forEach(([v, t]) => {
      const o = document.createElement('option');
      o.value = String(v); o.textContent = t;
      dirSel.appendChild(o);
    });
    dirSel.value = String(Number(rule.direction) || 0);
    dirSel.onchange = () => { rule.direction = Number(dirSel.value); afterChange(); };
    dirRow.appendChild(dirSel);
    body.appendChild(dirRow);
  } else {
    const dwellRow = el('div', 'rule-row');
    dwellRow.appendChild(el('span', 'rule-label', '停留时长'));
    const dwellWrap = el('div', 'input-wrap');
    const dwell = document.createElement('input');
    dwell.type = 'number'; dwell.min = '0'; dwell.max = '600000'; dwell.step = '100';
    dwell.value = rule.min_dwell_ms == null ? '2000' : String(rule.min_dwell_ms);
    dwell.oninput = () => { rule.min_dwell_ms = Number(dwell.value) || 0; afterChange(); };
    dwellWrap.appendChild(dwell);
    dwellWrap.appendChild(el('span', 'unit', 'ms'));
    dwellRow.appendChild(dwellWrap);
    body.appendChild(dwellRow);
  }

  /* 区域 */
  const regionRow = el('div', 'rule-row');
  regionRow.appendChild(el('span', 'rule-label', '检测区域'));
  const regionInfo = el('span', 'rule-region-info', regionSummary(rule));
  const editBtn = el('button', 'btn', '编辑区域');
  editBtn.type = 'button';
  editBtn.onclick = () => openRegionModal(rule, () => {
    regionInfo.textContent = regionSummary(rule);
    rerender();
    afterChange();
  });
  regionRow.appendChild(editBtn);
  regionRow.appendChild(regionInfo);
  body.appendChild(regionRow);

  card.appendChild(body);
  return card;
}

function regionSummary(rule) {
  if (rule.type === 'line_cross') {
    const a = Array.isArray(rule.line_a) ? rule.line_a : [];
    const b = Array.isArray(rule.line_b) ? rule.line_b : [];
    if (a.length >= 2 && b.length >= 2) return '已绘制越界线';
    return '未绘制';
  }
  const n = Array.isArray(rule.polygon) ? rule.polygon.length : 0;
  return n ? `已绘制区域（${n} 个顶点）` : '未绘制';
}

function fmtPt(p) {
  if (!Array.isArray(p) || p.length < 2) return '—';
  return `${Math.round(p[0] * 100)}%,${Math.round(p[1] * 100)}%`;
}

/* ── 区域编辑弹窗（画面上点/拖） ───────────────────────────────────────── */

function openRegionModal(rule, onDone) {
  const isLine = rule.type === 'line_cross';
  if (isLine) {
    if (!Array.isArray(rule.line_a) || rule.line_a.length < 2) rule.line_a = [0.1, 0.6];
    if (!Array.isArray(rule.line_b) || rule.line_b.length < 2) rule.line_b = [0.9, 0.6];
  } else if (!Array.isArray(rule.polygon)) {
    rule.polygon = [];
  }

  const overlay = el('div', 'modal-overlay');
  const modal = el('div', 'modal');
  const head = el('div', 'modal-head');
  head.appendChild(el('span', 'modal-title', isLine ? '编辑越界线' : '编辑检测区域'));
  const closeBtn = el('button', 'icon-btn', '×');
  closeBtn.type = 'button';
  closeBtn.onclick = close;
  head.appendChild(closeBtn);
  modal.appendChild(head);

  const tip = el('div', 'modal-tip', isLine
    ? '拖动 A、B 两个端点调整越界线位置。'
    : '在画面上点击添加顶点，拖动顶点调整位置（最多 8 个点，至少 3 个点）。');
  modal.appendChild(tip);

  const stage = el('div', 'region-stage');
  const img = document.createElement('img');
  img.alt = '';
  img.draggable = false;
  img.src = snapshotUrl('sub');
  stage.appendChild(img);

  const VB_W = 160;
  const VB_H = 90;
  const svg = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
  svg.setAttribute('viewBox', `0 0 ${VB_W} ${VB_H}`);
  svg.setAttribute('class', 'region-svg');
  stage.appendChild(svg);

  modal.appendChild(stage);

  const foot = el('div', 'modal-foot');
  if (!isLine) {
    const undo = el('button', 'btn', '撤销上一点');
    undo.type = 'button';
    undo.onclick = () => { rule.polygon.pop(); draw(); };
    const clear = el('button', 'btn', '清空');
    clear.type = 'button';
    clear.onclick = () => { rule.polygon = []; draw(); };
    foot.appendChild(undo);
    foot.appendChild(clear);
  }
  const spacer = el('div', 'spacer');
  foot.appendChild(spacer);
  const done = el('button', 'btn primary', '完成');
  done.type = 'button';
  done.onclick = () => { close(); onDone(); };
  foot.appendChild(done);
  modal.appendChild(foot);

  overlay.appendChild(modal);
  document.getElementById('modalRoot').appendChild(overlay);

  function toNorm(ev) {
    const rect = stage.getBoundingClientRect();
    const nx = Math.min(1, Math.max(0, (ev.clientX - rect.left) / rect.width));
    const ny = Math.min(1, Math.max(0, (ev.clientY - rect.top) / rect.height));
    return [Math.round(nx * 1000) / 1000, Math.round(ny * 1000) / 1000];
  }

  const svgNS = 'http://www.w3.org/2000/svg';
  const mk = (tag, attrs) => {
    const e = document.createElementNS(svgNS, tag);
    for (const k in attrs) e.setAttribute(k, attrs[k]);
    return e;
  };

  function draw() {
    svg.innerHTML = '';
    if (isLine) {
      const a = rule.line_a;
      const b = rule.line_b;
      svg.appendChild(mk('line', {
        x1: a[0] * VB_W, y1: a[1] * VB_H, x2: b[0] * VB_W, y2: b[1] * VB_H,
        stroke: '#ff4d4f', 'stroke-width': 1.2, 'stroke-dasharray': '3 2',
      }));
      [['A', a], ['B', b]].forEach(([label, pt]) => {
        const c = mk('circle', {
          cx: pt[0] * VB_W, cy: pt[1] * VB_H, r: 2.6,
          fill: '#ff4d4f', stroke: '#fff', 'stroke-width': 0.8, class: 'handle',
        });
        c.dataset.kind = label;
        c.addEventListener('pointerdown', startDrag);
        svg.appendChild(c);
        const t = mk('text', {
          x: pt[0] * VB_W + 3, y: pt[1] * VB_H - 3,
          fill: '#fff', 'font-size': 5, 'paint-order': 'stroke',
          stroke: '#000', 'stroke-width': 1.2,
        });
        t.textContent = label;
        svg.appendChild(t);
      });
    } else {
      const pts = rule.polygon;
      if (pts.length >= 3) {
        svg.appendChild(mk('polygon', {
          points: pts.map((p) => `${p[0] * VB_W},${p[1] * VB_H}`).join(' '),
          fill: 'rgba(255,77,79,0.18)', stroke: '#ff4d4f', 'stroke-width': 1,
        }));
      } else if (pts.length === 2) {
        svg.appendChild(mk('line', {
          x1: pts[0][0] * VB_W, y1: pts[0][1] * VB_H,
          x2: pts[1][0] * VB_W, y2: pts[1][1] * VB_H,
          stroke: '#ff4d4f', 'stroke-width': 1, 'stroke-dasharray': '3 2',
        }));
      }
      pts.forEach((pt, i) => {
        const c = mk('circle', {
          cx: pt[0] * VB_W, cy: pt[1] * VB_H, r: 2.2,
          fill: '#ff4d4f', stroke: '#fff', 'stroke-width': 0.8, class: 'handle',
        });
        c.dataset.idx = String(i);
        c.addEventListener('pointerdown', startDrag);
        svg.appendChild(c);
      });
    }
  }

  let dragging = null; /* {kind:'poly', idx} | {kind:'A'|'B'} */
  function startDrag(ev) {
    ev.stopPropagation();
    const kind = ev.currentTarget.dataset.kind;
    if (kind === 'A' || kind === 'B') {
      dragging = { kind };
    } else {
      dragging = { kind: 'poly', idx: Number(ev.currentTarget.dataset.idx) };
    }
    ev.currentTarget.setPointerCapture?.(ev.pointerId);
  }

  function moveHandle(ev) {
    if (!dragging) return;
    const pt = toNorm(ev);
    if (dragging.kind === 'A') rule.line_a = pt;
    else if (dragging.kind === 'B') rule.line_b = pt;
    else if (Array.isArray(rule.polygon) && rule.polygon[dragging.idx]) {
      rule.polygon[dragging.idx] = pt;
    }
    draw();
  }

  function endDrag() { dragging = null; }

  stage.addEventListener('pointerdown', (ev) => {
    if (ev.target.closest && ev.target.closest('.handle')) return;
    if (isLine) return;
    if (rule.polygon.length >= 8) {
      toast('最多 8 个顶点', 'warn');
      return;
    }
    rule.polygon.push(toNorm(ev));
    draw();
  });
  window.addEventListener('pointermove', moveHandle);
  window.addEventListener('pointerup', endDrag);

  function close() {
    window.removeEventListener('pointermove', moveHandle);
    window.removeEventListener('pointerup', endDrag);
    overlay.remove();
  }
  overlay.addEventListener('click', (ev) => { if (ev.target === overlay) close(); });

  draw();
}

/* ── 脏状态与联动 ─────────────────────────────────────────────────────── */

function refreshDirty() {
  const dirty = JSON.stringify(state.config) !== state.baseline;
  const bar = document.getElementById('savebar');
  const editable = isEditablePage();
  bar.hidden = !editable || !dirty;
  document.getElementById('saveBtn').disabled = !dirty;
  document.getElementById('revertBtn').disabled = !dirty;
}

function isEditablePage() {
  const page = findPage(state.pageId);
  if (page.kind === 'preview') return false;
  if (page.id === 'system') return true; /* 基本信息可改设备名称/编号 */
  return (page.tabs || []).some((t) => !t.kind || t.kind === 'fields');
}

function afterChange() {
  for (const c of state.controls) {
    const disabled = !!(c.f.dep && !getPath(state.config, c.f.dep));
    c.setDisabled(disabled);
    c.showError(disabled ? '' : validateField(c.f, state.config));
    if (c.when) c.wrap.hidden = !c.when(state.config, c.stream);
    if (c.update) c.update();
  }
  refreshDirty();
}

/* ── 导航 ─────────────────────────────────────────────────────────────── */

function renderRail() {
  const rail = document.getElementById('rail');
  rail.innerHTML = '';
  for (const m of MODULES) {
    const b = el('button', 'rail-item' + (state.moduleId === m.id ? ' active' : ''));
    b.type = 'button';
    b.appendChild(icon(m.icon, 20));
    b.appendChild(el('span', 'rail-label', m.title));
    b.onclick = () => selectModule(m.id);
    rail.appendChild(b);
  }
}

function renderSubnav() {
  const subnav = document.getElementById('subnav');
  subnav.innerHTML = '';
  const pages = pagesOfModule(state.moduleId);
  if (state.moduleId === 'preview' || !pages.length) {
    subnav.hidden = true;
    return;
  }
  subnav.hidden = false;
  const head = el('div', 'subnav-head', state.moduleId === 'maintenance' ? '维护' : '配置');
  subnav.appendChild(head);
  for (const p of pages) {
    const item = el('div', 'subnav-item' + (state.pageId === p.id ? ' active' : ''));
    item.appendChild(icon(p.icon || 'info', 16));
    item.appendChild(el('span', 'subnav-label', p.title));
    item.onclick = () => selectPage(p.id);
    subnav.appendChild(item);
  }
}

function selectModule(id) {
  const pages = pagesOfModule(id);
  if (pages.length) selectPage(pages[0].id);
}

function selectPage(id, tabId) {
  const page = findPage(id);
  state.pageId = page.id;
  state.moduleId = page.module;
  state.tabId = tabId || ((page.tabs && page.tabs[0] && page.tabs[0].id) || null);
  renderAll();
}

function selectTab(tabId) {
  state.tabId = tabId;
  renderAll();
}

function renderAll() {
  clearPageTimers();
  destroyPlayer();
  renderRail();
  renderSubnav();
  renderContent();
  refreshDirty();
  document.getElementById('content').scrollTop = 0;
}

/* ── 内容区渲染 ───────────────────────────────────────────────────────── */

function pageHeader(page, tab) {
  const titleEl = document.getElementById('pageTitle');
  titleEl.textContent = page.title;
  if (page.kind === 'preview') {
    const badge = el('span', 'pv-badge');
    badge.appendChild(el('span', 'pv-badge-dot'));
    const bt = el('span', '', '主码流');
    bt.id = 'pvBadgeText';
    badge.appendChild(bt);
    titleEl.appendChild(badge);
  }
  const tabsBar = document.getElementById('tabsBar');
  tabsBar.innerHTML = '';
  const tabs = page.tabs || [];
  if (tabs.length <= 1) {
    tabsBar.hidden = true;
  } else {
    tabsBar.hidden = false;
    for (const t of tabs) {
      const b = el('button', 'tab-btn' + (t.id === state.tabId ? ' active' : ''), t.title);
      b.type = 'button';
      b.onclick = () => selectTab(t.id);
      tabsBar.appendChild(b);
    }
  }
  const actions = document.getElementById('pageActions');
  actions.innerHTML = '';
  if (page.kind === 'preview') {
    const toggle = el('button', 'pv-panel-toggle');
    toggle.id = 'pvToggleBtn';
    toggle.type = 'button';
    toggle.setAttribute('aria-expanded', 'true');
    const toggleIcon = icon('chevrons', 13);
    toggleIcon.id = 'pvToggleIcon';
    toggle.appendChild(toggleIcon);
    const tt = el('span', '', '收起面板');
    tt.id = 'pvToggleText';
    toggle.appendChild(tt);
    actions.appendChild(toggle);
  } else {
    const reload = el('button', 'btn', '重新加载');
    reload.type = 'button';
    reload.prepend(icon('refresh', 14));
    reload.onclick = () => reloadConfig();
    actions.appendChild(reload);
  }
}

function renderContent() {
  clearPageTimers();
  const page = findPage(state.pageId);
  const tab = (page.tabs || []).find((t) => t.id === state.tabId) || null;
  pageHeader(page, tab);
  const body = document.getElementById('body');
  body.innerHTML = '';
  body.className = 'page-body' + (page.kind === 'preview' ? ' preview-mode' : '');
  document.body.classList.toggle('preview-active', page.kind === 'preview');
  state.controls = [];

  if (page.kind === 'preview') {
    renderPreview(body);
    return;
  }
  if (!tab) return;
  if (tab.kind === 'telemetry') {
    renderTelemetry(body);
    return;
  }
  if (tab.kind === 'reboot') {
    renderReboot(body);
    return;
  }
  renderFieldsTab(body, tab);
  afterChange();
  if (tab.kind === 'info') {
    renderInfoExtra(body);
  }
}

/* 码流切换条（主码流 / 子码流） */
function streamSwitchBar(tab) {
  const bar = el('div', 'substream-bar');
  bar.appendChild(el('span', 'substream-label', '码流'));
  const seg = el('div', 'seg');
  const cur = currentStream(tab);
  const btns = [];
  [['main', '主码流'], ['sub', '子码流']].forEach(([v, label]) => {
    const b = el('button', 'seg-btn' + (cur === v ? ' active' : ''), label);
    b.type = 'button';
    b.onclick = () => {
      state.streamSel[tab.id] = v;
      renderContent();
    };
    btns.push(b);
    seg.appendChild(b);
  });
  bar.appendChild(seg);
  return bar;
}

function renderFieldsTab(body, tab) {
  if (tab.streamSwitch) {
    body.appendChild(streamSwitchBar(tab));
  }
  const split = tab.side === 'osdpos';
  const layout = el('div', split ? 'form-split' : 'form-col');
  const formCol = el('div', 'form-col-inner');
  layout.appendChild(formCol);
  body.appendChild(layout);

  (tab.groups || []).forEach((g) => {
    const main = (g.fields || []).filter((f) => !f.adv);
    const adv = (g.fields || []).filter((f) => f.adv);
    if (g.advOnly && !adv.length) return;
    if (!adv.length && !main.length) return;

    if (g.title && !g.advOnly) {
      formCol.appendChild(el('div', 'group-title', g.title));
    }
    const card = el('section', 'card');
    const addFields = (parent, list) => {
      const fields = el('div', 'fields');
      list.forEach((def) => {
        const ctl = makeField(def, tab);
        state.controls.push(ctl);
        fields.appendChild(ctl.wrap);
      });
      parent.appendChild(fields);
    };
    if (main.length) addFields(card, main);
    if (adv.length) {
      const details = document.createElement('details');
      details.className = 'adv';
      const summary = el('summary', '', g.advOnly ? (g.title || '高级设置') : '高级设置');
      details.appendChild(summary);
      addFields(details, adv);
      card.appendChild(details);
    }
    formCol.appendChild(card);
  });

  if (split) {
    const sideCol = el('div', 'side-col');
    sideCol.appendChild(makeOsdSidePreview(tab));
    layout.appendChild(sideCol);
  }
}

/* ── OSD 位置预览（右侧画面 + 拖拽） ───────────────────────────────────── */

function composeOsdTimeText(cfg, stream) {
  const o = cfg.streams?.[stream]?.osd || {};
  /* 缺省值与后端一致：日期/时间默认显示 */
  const on = (k, dft) => (o[k] === undefined ? dft : !!o[k]);
  const parts = [];
  const d = now();
  if (on('show_date', true)) {
    parts.push(`${d.getFullYear()}-${pad2(d.getMonth() + 1)}-${pad2(d.getDate())}`);
  }
  if (on('show_time', true)) parts.push(`${pad2(d.getHours())}:${pad2(d.getMinutes())}:${pad2(d.getSeconds())}`);
  return parts.join(' ');
}

function composeOsdNameText(cfg, stream) {
  const o = cfg.streams?.[stream]?.osd || {};
  return o.show_name ? String(o.name || '') : '';
}

function makeOsdSidePreview(tab) {
  const stream = currentStream(tab);
  const cfg = state.config;
  const card = el('section', 'card osd-side');
  const head = el('div', 'side-head');
  head.appendChild(el('span', 'side-title', 'OSD 位置预览'));
  const refresh = el('button', 'btn small', '刷新画面');
  refresh.type = 'button';
  const img = document.createElement('img');
  img.alt = '';
  img.draggable = false;
  const loadImg = () => { img.src = snapshotUrl('sub'); };
  refresh.onclick = loadImg;
  head.appendChild(refresh);
  card.appendChild(head);

  const stage = el('div', 'osd-stage');
  stage.appendChild(img);
  const timeBox = el('div', 'osd-box', '');
  const nameBox = el('div', 'osd-box', '');
  timeBox.title = '点击选中后拖动调整时间位置';
  nameBox.title = '点击选中后拖动调整通道名称位置';
  stage.appendChild(timeBox);
  stage.appendChild(nameBox);
  const coords = el('div', 'osd-coords');
  card.appendChild(stage);
  card.appendChild(coords);

  /* 当前选中的框：'time' | 'name' | null；只有选中项才显示坐标 */
  let selected = null;

  loadImg();

  const streamSize = () => {
    const w = Number(getPath(cfg, `streams.${stream}.encoder.width`)) || 1280;
    const h = Number(getPath(cfg, `streams.${stream}.encoder.height`)) || 720;
    return { w, h };
  };

  const applyStyle = (box, o, stageH, text) => {
    box.textContent = text;
    box.style.fontSize = `${Math.max(9, (Number(o.font_size) || 32) / streamSize().h * stageH)}px`;
    box.style.color = o.color === 'black' ? '#111' : '#fff';
    box.style.textShadow = o.color === 'black'
      ? '0 0 2px #fff, 0 0 2px #fff' : '0 0 2px #000, 0 0 2px #000';
  };

  const render = () => {
    const o = getPath(cfg, `streams.${stream}.osd`) || {};
    const { w, h } = streamSize();
    const rect = stage.getBoundingClientRect();
    const stageH = rect.height || 270;
    const timeText = composeOsdTimeText(cfg, stream);
    const nameText = composeOsdNameText(cfg, stream);
    const showTime = !!o.enable && !!timeText;
    const showName = !!o.enable && !!nameText;

    /* 被隐藏的框不能保持选中 */
    if (selected === 'time' && !showTime) selected = null;
    if (selected === 'name' && !showName) selected = null;
    timeBox.classList.toggle('is-selected', selected === 'time');
    nameBox.classList.toggle('is-selected', selected === 'name');

    /* 时间：左上角（x/y 像素，可由用户拖动） */
    timeBox.hidden = !showTime;
    if (showTime) {
      applyStyle(timeBox, o, stageH, timeText);
      const x = Math.max(0, Number(o.x) || 0);
      const y = Math.max(0, Number(o.y) || 0);
      timeBox.style.right = '';
      timeBox.style.bottom = '';
      timeBox.style.left = `${(x / w) * 100}%`;
      timeBox.style.top = `${(y / h) * 100}%`;
    }

    /* 通道名称：右下角（name_x/name_y 未设置时自动贴右下；拖动后落盘） */
    nameBox.hidden = !showName;
    if (showName) {
      applyStyle(nameBox, o, stageH, nameText);
      const nx = Number(o.name_x);
      const ny = Number(o.name_y);
      if (!Number.isFinite(nx) || nx < 0 || !Number.isFinite(ny) || ny < 0) {
        nameBox.style.left = '';
        nameBox.style.top = '';
        nameBox.style.right = '2%';
        nameBox.style.bottom = '3%';
      } else {
        nameBox.style.right = '';
        nameBox.style.bottom = '';
        nameBox.style.left = `${(nx / w) * 100}%`;
        nameBox.style.top = `${(ny / h) * 100}%`;
      }
    }

    /* 坐标行只展示当前选中的框，未选中任何框时整行隐藏 */
    const parts = [];
    if (selected === 'time') {
      parts.push(`时间 X ${Math.round(Number(o.x) || 0)} · Y ${Math.round(Number(o.y) || 0)}`);
    } else if (selected === 'name') {
      const nx = Number(o.name_x);
      const ny = Number(o.name_y);
      parts.push((!Number.isFinite(nx) || nx < 0 || !Number.isFinite(ny) || ny < 0)
        ? '名称 自动右下角' : `名称 X ${Math.round(nx)} · Y ${Math.round(ny)}`);
    }
    coords.hidden = !parts.length;
    coords.textContent = parts.length ? parts.join(' ｜ ').concat(' px（可拖动）') : '';
  };
  render();
  state.timers.push(setInterval(render, 1000));
  state.controls.push({
    f: {}, wrap: card, stream, tab,
    setDisabled() {}, showError() {}, update: render,
  });

  /* 拖拽：时间与名称各自独立定位；按下即选中该框，点击空白处取消选中 */
  let drag = null;
  const bindDrag = (box, key, xKey, yKey) => {
    box.addEventListener('pointerdown', (ev) => {
      if (box.hidden) return;
      ev.preventDefault();
      selected = key;
      render();
      const br = box.getBoundingClientRect();
      drag = { box, xKey, yKey, offX: ev.clientX - br.left, offY: ev.clientY - br.top };
      box.setPointerCapture?.(ev.pointerId);
    });
  };
  bindDrag(timeBox, 'time', 'x', 'y');
  bindDrag(nameBox, 'name', 'name_x', 'name_y');
  stage.addEventListener('pointerdown', (ev) => {
    if (ev.target === timeBox || ev.target === nameBox) return;
    if (selected) {
      selected = null;
      render();
    }
  });

  const onMove = (ev) => {
    if (!drag) return;
    const rect = stage.getBoundingClientRect();
    const { w, h } = streamSize();
    const px = Math.min(rect.width, Math.max(0, ev.clientX - rect.left - drag.offX));
    const py = Math.min(rect.height, Math.max(0, ev.clientY - rect.top - drag.offY));
    /* OSD 坐标按 2 像素对齐（SDK 要求） */
    const snap2 = (v) => Math.max(0, Math.round(v / 2) * 2);
    setPath(cfg, `streams.${stream}.osd.${drag.xKey}`, snap2((px / rect.width) * w));
    setPath(cfg, `streams.${stream}.osd.${drag.yKey}`, snap2((py / rect.height) * h));
    render();
    refreshDirty();
  };
  const onUp = () => {
    if (!drag) return;
    drag = null;
    afterChange();
  };
  window.addEventListener('pointermove', onMove);
  window.addEventListener('pointerup', onUp);

  return card;
}

/* ── 实时预览页 ───────────────────────────────────────────────────────── */

function renderPreview(body) {
  const w = (state.config && state.config.webrtc) || {};
  const sig = (state.config && state.config.signaling) || {};
  const sigUrl = w.signaling_url || sig.url || '';
  const ready = !!(w.enable !== false && sigUrl);
  const page = el('div', 'preview-page');
  body.appendChild(page);

  if (ready) {
    const wrap = el('div', 'preview-wrap');
    const exposed = Array.isArray(sig.streams)
      ? sig.streams.filter((n) => n === 'main' || n === 'sub') : [];
    const previewStreams = (sig.enable && exposed.length)
      ? exposed.slice()
      : ['main', ...(state.config?.streams?.sub?.enable !== false ? ['sub'] : [])];
    state.player = createPlayer(wrap, state.config, {
      streams: previewStreams,
      onConfigure: () => selectPage('network', 'cloud'),
    });
    page.appendChild(wrap);
    return;
  }

  const toggle = document.getElementById('pvToggleBtn');
  if (toggle) toggle.hidden = true;
  const card = el('section', 'card');
  const ph = el('div', 'empty-state');
  const ic = el('div', 'empty-icon');
  ic.appendChild(icon('camera', 28));
  ph.appendChild(ic);
  ph.appendChild(el('div', 'empty-title', w.enable !== false ? '尚未配置信令服务地址' : '实时预览未启用'));
  ph.appendChild(el('p', 'empty-desc',
    w.enable
      ? '在「网络 › 云平台接入」填写信令服务地址后即可在此查看实时画面。'
      : '在「网络 › 云平台接入」中启用预览并填写信令地址后，可在此查看实时画面。'));
  const btn = el('button', 'btn primary', '前往云平台接入');
  btn.type = 'button';
  btn.onclick = () => selectPage('network', 'cloud');
  ph.appendChild(btn);
  card.appendChild(ph);
  page.appendChild(card);
}

function renderTelemetry(body) {
  const card = el('section', 'card');
  card.appendChild(el('div', 'group-title', '图像实时遥测'));
  const grid = el('div', 'tele-grid');
  body.appendChild(card);
  card.appendChild(grid);

  const fields = [
    ['曝光时间', 'exp', (t) => (t.exp_time_us ? `${(t.exp_time_us / 1000).toFixed(1)} ms` : '—')],
    ['增益', 'gain', (t) => (t.gain_x1024 ? `${(t.gain_x1024 / 1024).toFixed(2)} ×` : '—')],
    ['ISO', 'iso', (t) => (t.iso ? String(t.iso) : '—')],
    ['曝光状态', 'expmax', (t) => (t.exposure_is_max ? '已达上限（暗光）' : '正常')],
    ['NPU 耗时', 'npu', (t) => (t.npu_ms ? `${t.npu_ms} ms` : '—')],
  ];
  const cells = {};
  for (const [label, key, fmt] of fields) {
    const c = el('div', 'tele-cell');
    c.appendChild(el('div', 'tele-k', label));
    const v = el('div', 'tele-v', '—');
    c.appendChild(v);
    grid.appendChild(c);
    cells[key] = { v, fmt };
  }

  const table = el('table', 'tele-table');
  const thead = document.createElement('thead');
  const hr = document.createElement('tr');
  ['码流', '实测帧率', '最近帧大小', '平均 QP', '丢帧'].forEach((h) => {
    const th = document.createElement('th');
    th.textContent = h;
    hr.appendChild(th);
  });
  thead.appendChild(hr);
  table.appendChild(thead);
  const tbody = document.createElement('tbody');
  table.appendChild(tbody);
  card.appendChild(table);

  const streamNames = ['主码流', '子码流', 'AI'];
  const update = (t) => {
    if (!t || t.available === false) {
      cellText('无遥测数据');
      return;
    }
    for (const key in cells) {
      cells[key].v.textContent = cells[key].fmt(t);
    }
    tbody.innerHTML = '';
    for (const s of (t.streams || [])) {
      const tr = document.createElement('tr');
      const vals = [
        streamNames[s.stream_id] || `流 ${s.stream_id}`,
        `${s.fps_actual} fps`,
        `${s.frame_bytes} B`,
        s.mean_qp >= 0 ? String(s.mean_qp) : '—',
        String(s.discard_pics || 0),
      ];
      for (const v of vals) {
        const td = document.createElement('td');
        td.textContent = v;
        tr.appendChild(td);
      }
      tbody.appendChild(tr);
    }
  };
  const cellText = (text) => {
    for (const key in cells) cells[key].v.textContent = text;
  };

  const poll = async () => {
    try {
      const r = await apiFetch('/api/telemetry');
      if (!r.ok) return;
      update(await r.json());
    } catch (e) { /* ignore */ }
  };
  poll();
  state.timers.push(setInterval(poll, 2000));
}

/* ── 基本信息（只读信息 + 可编辑设备名称/编号） ───────────────────────── */

function renderInfoExtra(body) {
  const cfg = state.config || {};
  const cap = state.cap || {};

  const makeCard = (title, iconName, rows) => {
    const card = el('section', 'card info-card');
    const head = el('div', 'info-card-head');
    head.appendChild(icon(iconName, 15));
    head.appendChild(el('span', '', title));
    card.appendChild(head);
    const list = el('div', 'info-list');
    rows.forEach(([k, v]) => {
      const row = el('div', 'info-row');
      row.appendChild(el('span', 'info-k', k));
      const val = el('span', 'info-v');
      if (v && v.node) val.appendChild(v.node);
      else if (v && v.mono) val.appendChild(el('span', 'mono', v.mono));
      else val.textContent = v || '—';
      if (v && v.copy) {
        const btn = el('button', 'btn small copy-btn', '复制');
        btn.type = 'button';
        btn.onclick = async () => {
          try {
            if (navigator.clipboard && navigator.clipboard.writeText) {
              await navigator.clipboard.writeText(v.copy);
            } else {
              const ta = document.createElement('textarea');
              ta.value = v.copy;
              document.body.appendChild(ta);
              ta.select();
              document.execCommand('copy');
              ta.remove();
            }
            toast('已复制', 'ok');
          } catch (_) {
            toast('复制失败', 'err');
          }
        };
        val.appendChild(btn);
      }
      row.appendChild(val);
      list.appendChild(row);
    });
    card.appendChild(list);
    return card;
  };

  const statusBadge = (on) => {
    const b = el('span', 'status-badge' + (on ? ' ok' : ' off'), on ? '已启用' : '未启用');
    return { node: b };
  };

  const uptimeVal = el('span', '', state.status.uptime_s ? fmtUptime(state.status.uptime_s) : '—');
  uptimeVal.id = 'uptimeValue';

  const deviceId = cfg.device_id ? String(cfg.device_id) : '';
  const firmware = cfg.onvif?.firmware_version ? String(cfg.onvif.firmware_version) : '';

  const grid = el('div', 'info-grid');
  grid.appendChild(makeCard('设备详情', 'chip', [
    ['设备型号', cfg.onvif?.model || '—'],
    ['设备 ID', deviceId ? { mono: deviceId, copy: deviceId } : '—'],
    ['传感器型号', cap.sensor || '—'],
    ['制造商', cfg.onvif?.manufacturer || '—'],
  ]));
  grid.appendChild(makeCard('版本信息', 'info', [
    ['固件版本', firmware ? { mono: firmware } : '—'],
    ['运行时间', { node: uptimeVal }],
    ['管理地址', location.hostname || '—'],
  ]));
  grid.appendChild(makeCard('运行状态', 'monitor', [
    ['录像', statusBadge(!!cfg.record?.enable)],
    ['智能分析', statusBadge(!!cfg.streams?.ai?.enable)],
    ['事件规则', `${Array.isArray(cfg.events) ? cfg.events.length : 0} 条`],
  ]));
  body.appendChild(grid);
}

/* ── 维护操作 ─────────────────────────────────────────────────────────── */

function renderReboot(body) {
  const card = el('section', 'card');
  const btn = el('button', 'btn danger', '重启设备');
  btn.type = 'button';
  btn.prepend(icon('power', 15));
  btn.onclick = async () => {
    if (!window.confirm('确定要重启设备吗？')) return;
    btn.disabled = true;
    try {
      const r = await apiFetch('/api/reboot', { method: 'POST' });
      const j = await r.json().catch(() => ({}));
      if (r.ok && j.code === 0) {
        toast('设备正在重启，约 1 分钟后刷新页面', 'warn');
      } else {
        toast('重启失败：' + (j.msg || r.status), 'err');
        btn.disabled = false;
      }
    } catch (e) {
      if (e.message !== 'unauthorized') {
        toast('重启失败：' + e, 'err');
        btn.disabled = false;
      }
    }
  };
  card.appendChild(btn);
  body.appendChild(card);
}

/* ── 时钟 ─────────────────────────────────────────────────────────────── */

state.clockOffset = 0; /* 服务器时间 - 本机时间（毫秒） */

function now() {
  return new Date(Date.now() + state.clockOffset);
}

function toDatetimeLocal(d) {
  return `${d.getFullYear()}-${pad2(d.getMonth() + 1)}-${pad2(d.getDate())}T` +
    `${pad2(d.getHours())}:${pad2(d.getMinutes())}:${pad2(d.getSeconds())}`;
}

/* ── 登录/退出 ────────────────────────────────────────────────────────── */

async function logout() {
  try {
    await fetch('/api/logout', { method: 'POST' });
  } catch (e) { /* ignore */ }
  location.replace('/login.html');
}

/* ── 保存 / 放弃 / 重新加载 ───────────────────────────────────────────── */

function validateAll() {
  const errs = [];
  let target = null;
  for (const { page, tab } of configTabs()) {
    for (const g of (tab.groups || [])) {
      for (const def of (g.fields || [])) {
        const streams = (def.p && def.p.includes('{s}')) ? ['main', 'sub'] : ['main'];
        for (const s of streams) {
          const f = resolveField(def, s);
          if (f.t === 'events' && errs.some((e) => e.tabId === tab.id)) continue;
          const e = validateField(f, state.config);
          if (e) {
            if (!target) target = { pageId: page.id, tabId: tab.id };
            const streamTag = (def.p && def.p.includes('{s}')) ? (s === 'main' ? '主码流 ' : '子码流 ') : '';
            const label = f.l ? `${streamTag}${f.l}` : (streamTag ? `${streamTag.trim()} ${tab.title}` : tab.title);
            errs.push({ pageId: page.id, tabId: tab.id, label, msg: e });
          }
        }
      }
    }
  }
  return { errs, target };
}

async function save() {
  const { errs, target } = validateAll();
  if (errs.length) {
    if (target && (target.pageId !== state.pageId || target.tabId !== state.tabId)) {
      selectPage(target.pageId, target.tabId);
    }
    toast('无法保存：' + errs.map((e) => `${e.label}：${e.msg}`).join('；'), 'err');
    return;
  }

  const btn = document.getElementById('saveBtn');
  btn.disabled = true;
  try {
    const r = await apiFetch('/api/config', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(state.config),
    });
    const j = await r.json().catch(() => ({}));
    if (r.ok && j.code === 0) {
      state.baseline = JSON.stringify(state.config);
      const ap = j.apply || null;
      let msg;
      let kind = 'ok';
      if (!ap) {
        msg = '已保存，重启设备进程后生效';
        kind = 'warn';
      } else if (ap.ok === false) {
        msg = '已保存，但应用失败：' + (ap.msg || '未知错误');
        kind = 'err';
      } else if (ap.need_restart && ap.need_restart.length) {
        const names = ap.need_restart.map(humanPath);
        const shown = names.length > 4
          ? names.slice(0, 4).join('、') + ` 等 ${names.length} 项`
          : names.join('、');
        msg = `已保存。以下配置需重启设备后生效（维护 › 维护操作）：${shown}`;
        kind = 'warn';
      } else if (ap.restarted && ap.restarted.length) {
        msg = '已保存，编码管线已重启生效';
      } else {
        msg = '已保存并生效';
      }
      toast(msg, kind);
      /* 重新读取掩码后的配置（密码类字段恢复成掩码状态） */
      await reloadConfig(true);
    } else {
      toast('保存失败：' + (j.msg || r.status), 'err');
    }
  } catch (e) {
    if (e.message !== 'unauthorized') toast('保存失败：' + e, 'err');
  } finally {
    btn.disabled = false;
    refreshDirty();
  }
}

function revertChanges() {
  state.config = JSON.parse(state.baseline);
  renderAll();
  toast('已放弃未保存的更改', 'ok');
}

async function reloadConfig(quiet) {
  try {
    const r = await apiFetch('/api/config');
    state.config = await r.json();
    if (!state.config || typeof state.config !== 'object') state.config = {};
    state.baseline = JSON.stringify(state.config);
    renderAll();
    if (!quiet) toast('已重新加载配置', 'ok');
  } catch (e) {
    if (e.message !== 'unauthorized') toast('重新加载失败：' + e, 'err');
  }
}

/* ── 状态轮询 ─────────────────────────────────────────────────────────── */

async function pollStatus() {
  try {
    const r = await apiFetch('/api/status');
    const j = await r.json();
    state.status.uptime_s = j.uptime_s || 0;
    if (j.time_ms) state.clockOffset = j.time_ms - Date.now();
    state.status.time_ms = j.time_ms || 0;
    state.status.timezone = j.timezone || '';
    document.getElementById('devDot').className = 'dot ok';
    const up = document.getElementById('devUptime');
    if (up) up.textContent = state.status.uptime_s ? '运行 ' + fmtUptime(state.status.uptime_s) : '';
    const upEl = document.getElementById('uptimeValue');
    if (upEl && state.status.uptime_s) upEl.textContent = fmtUptime(state.status.uptime_s);
  } catch (e) {
    document.getElementById('devDot').className = 'dot err';
  }
}

function renderDevChip() {
  const c = state.cap || {};
  const name = (state.config && state.config.device && state.config.device.name) || c.sensor || '设备';
  document.getElementById('devName').textContent = name;
}

/* ── 用户菜单 ─────────────────────────────────────────────────────────── */

function setupUserMenu() {
  const btn = document.getElementById('userBtn');
  const dd = document.getElementById('userDropdown');
  const close = () => {
    dd.hidden = true;
    btn.setAttribute('aria-expanded', 'false');
  };
  btn.onclick = (ev) => {
    ev.stopPropagation();
    const open = dd.hidden;
    dd.hidden = !open;
    btn.setAttribute('aria-expanded', String(open));
  };
  document.addEventListener('click', close);
  dd.addEventListener('click', (ev) => ev.stopPropagation());
  document.getElementById('logoutBtn').onclick = logout;
}

/* ── 启动 ─────────────────────────────────────────────────────────────── */

async function boot() {
  let sess = null;
  try {
    sess = await fetch('/api/session').then((r) => r.json());
  } catch (e) { /* ignore */ }
  if (!sess || !sess.authenticated) {
    location.replace('/login.html');
    return;
  }
  state.user = sess.user || '';

  try {
    state.cap = await apiFetch('/api/capabilities').then((r) => r.json());
  } catch (e) {
    state.cap = {};
  }
  try {
    state.config = await apiFetch('/api/config').then((r) => r.json());
  } catch (e) {
    state.config = {};
  }
  if (!state.config || typeof state.config !== 'object') state.config = {};
  state.baseline = JSON.stringify(state.config);

  const uname = state.user || 'admin';
  document.getElementById('userName').textContent = uname;
  document.getElementById('userAvatar').textContent = uname.slice(0, 1).toUpperCase();
  setupUserMenu();

  renderDevChip();
  document.getElementById('saveBtn').onclick = save;
  document.getElementById('revertBtn').onclick = revertChanges;

  selectPage(PREVIEW.id);
  pollStatus();
  setInterval(pollStatus, 5000);
}

boot();
