'use strict';

import { PREVIEW, NAV_GROUPS, findSection, configSections } from './schema.js';
import { createPlayer } from './preview.js';

const state = {
  config: null,      /* 当前编辑中的配置对象 */
  baseline: '',      /* 上次从设备读取/保存成功的配置快照（JSON 串） */
  cap: null,         /* /api/capabilities */
  uptime: 0,         /* /api/status uptime_s */
  user: '',          /* 登录账号 */
  mode: 'preview',   /* 主视图：preview 预览 / config 配置 */
  currentId: PREVIEW.id,
  lastConfigId: 'device', /* 配置视图上次停留的页面 */
  collapsed: new Set(),   /* 折叠的侧栏分组 id */
  eventsError: '',   /* 事件规则 JSON 编辑器当前错误 */
  controls: [],      /* 当前页面的字段控件集合 */
  player: null,      /* 实时预览播放器实例（离开页面时销毁） */
};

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

function fmtUptime(s) {
  const h = Math.floor(s / 3600);
  const m = Math.floor((s % 3600) / 60);
  return `${h}h${m}m`;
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

/* ---- 字段校验（DOM 无关，保存前对全量字段复用） ---- */
function validateField(f, cfg) {
  if (f.dep && !getPath(cfg, f.dep)) {
    return '';
  }
  if (f.t === 'events') {
    return state.eventsError || '';
  }
  if (f.t === 'number') {
    const v = getPath(cfg, f.p);
    if (v === null || v === undefined || typeof v !== 'number' || Number.isNaN(v)) {
      return '请输入数字';
    }
    if (f.min != null && v < f.min) return `不能小于 ${f.min}`;
    if (f.max != null && v > f.max) return `不能大于 ${f.max}`;
    if (f.check) return f.check(v, cfg) || '';
  }
  return '';
}

/* ---- 字段控件（海康风行式表单：左 label + 右控件） ---- */
function makeField(f) {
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
    } else {
      errEl.hidden = true;
      wrap.classList.remove('has-error');
    }
  };

  const appendHint = () => {
    if (f.hint) wrap.appendChild(el('div', 'field-hint', f.hint));
  };

  const ctl = {
    f,
    wrap,
    setDisabled: (d) => { wrap.classList.toggle('is-disabled', d); },
    showError,
  };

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

  /* 事件规则 JSON 编辑器 */
  if (f.t === 'events') {
    const ta = document.createElement('textarea');
    ta.className = 'code';
    ta.spellcheck = false;
    const ev = cfg.events;
    ta.value = Array.isArray(ev) ? JSON.stringify(ev, null, 2) : '[]';
    ta.oninput = () => {
      try {
        const parsed = JSON.parse(ta.value);
        if (!Array.isArray(parsed)) throw new Error('顶层需为数组');
        state.config.events = parsed;
        state.eventsError = '';
      } catch (e) {
        state.eventsError = 'JSON 无效：' + e.message;
      }
      afterChange();
    };
    bot.appendChild(ta);
    appendHint();
    ctl.setDisabled = (d) => {
      ta.disabled = d;
      wrap.classList.toggle('is-disabled', d);
    };
    return ctl;
  }

  /* 文本 / 数值 */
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
    input.type = 'text';
    const v = getPath(cfg, f.p);
    input.value = v == null ? '' : String(v);
    input.oninput = () => {
      setPath(state.config, f.p, input.value);
      afterChange();
    };
  }
  box.appendChild(input);
  if (f.unit) box.appendChild(el('span', 'unit', f.unit));
  bot.appendChild(box);
  appendHint();
  ctl.setDisabled = (d) => {
    input.disabled = d;
    wrap.classList.toggle('is-disabled', d);
  };
  return ctl;
}

/* ---- 脏状态与联动 ---- */
function refreshDirty() {
  /* 事件 JSON 正在编辑且暂不合法时也算未保存，允许点保存看到错误提示 */
  const dirty = JSON.stringify(state.config) !== state.baseline || !!state.eventsError;
  const bar = document.getElementById('savebar');
  const saveBtn = document.getElementById('saveBtn');
  const revertBtn = document.getElementById('revertBtn');
  bar.classList.toggle('dirty', dirty);
  document.getElementById('saveState').textContent = dirty ? '有未保存的更改' : '已与设备同步';
  saveBtn.disabled = !dirty;
  revertBtn.disabled = !dirty;
}

function afterChange() {
  for (const c of state.controls) {
    const disabled = !!(c.f.dep && !getPath(state.config, c.f.dep));
    c.setDisabled(disabled);
    c.showError(disabled ? '' : validateField(c.f, state.config));
  }
  refreshDirty();
}

/* ---- 导航（折叠式分组，海康风格） ---- */
function renderNav() {
  const nav = document.getElementById('nav');
  nav.innerHTML = '';

  NAV_GROUPS.forEach((g) => {
    const group = el('div', 'group' + (state.collapsed.has(g.id) ? ' collapsed' : ''));
    const head = el('div', 'group-head');
    head.appendChild(el('span', 'group-title', g.title));
    head.appendChild(el('span', 'arrow', '▾'));
    head.onclick = () => {
      if (state.collapsed.has(g.id)) state.collapsed.delete(g.id);
      else state.collapsed.add(g.id);
      renderNav();
    };
    group.appendChild(head);

    const items = el('div', 'group-items');
    g.items.forEach((sec) => {
      const gated = !!(sec.gate && !sec.gate(state.cap || {}));
      const active = state.mode === 'config' && state.currentId === sec.id;
      const item = el('div', 'item' + (active ? ' active' : '') + (gated ? ' disabled' : ''));
      item.appendChild(el('span', 'item-label', sec.title));
      if (gated) {
        item.appendChild(el('span', 'badge', '不支持'));
        item.title = '当前设备能力不支持';
      } else {
        item.onclick = () => selectSection(sec.id);
      }
      items.appendChild(item);
    });
    group.appendChild(items);
    nav.appendChild(group);
  });
}

function renderDevInfo() {
  const c = state.cap || {};
  const res = c.width ? `${c.width}x${c.height}@${c.fps}` : '';
  const badges = [];
  if (c.h265) badges.push('H265');
  if (c.audio) badges.push('Audio');
  if (c.ai) badges.push('AI:' + (c.aiEngine || ''));
  if (c.record) badges.push('Record');
  document.getElementById('devInfo').textContent =
    `${c.sensor || 'sensor'} ${res}  [${badges.join(' | ')}]`;
}

/* ---- 页面渲染 ---- */
function renderConfigSection(body, section) {
  (section.groups || []).forEach((g) => {
    const card = el('section', 'card');
    if (g.title) card.appendChild(el('div', 'card-title', g.title));
    const fields = el('div', 'fields');
    g.fields.forEach((f) => {
      const ctl = makeField(f);
      state.controls.push(ctl);
      fields.appendChild(ctl.wrap);
    });
    card.appendChild(fields);
    body.appendChild(card);
  });
  body.appendChild(el('p', 'page-hint',
    '提示：结构性配置（传感器 / 编码 / 流）保存后可能需重启进程生效；保存结果会明确提示生效范围。'));
}

function renderPreview(body) {
  const w = (state.config && state.config.webrtc) || {};
  const ready = !!(w.enable && w.signaling_url);
  if (!ready) {
    const card = el('section', 'card preview-card');
    const ph = el('div', 'preview-ph');
    ph.appendChild(el('div', 'ph-icon', '▶'));
    ph.appendChild(el('div', 'ph-title', '实时预览未启用'));
    ph.appendChild(el('p', 'ph-desc',
      w.enable
        ? '尚未填写信令地址（webrtc.signaling_url），无法连接云端预览。'
        : 'WebRTC 预览当前处于关闭状态；启用并填写信令地址后即可在此页观看实时画面。'));
    const btn = el('button', 'ghost', '前往 WebRTC 配置');
    btn.type = 'button';
    btn.onclick = () => selectSection('webrtc');
    ph.appendChild(btn);
    card.appendChild(ph);
    body.appendChild(card);
    return;
  }

  /* 实时播放器：WS 信令订阅 + P2P 直连（失败回退 WHEP） */
  state.player = createPlayer(body, state.config);

  /* 预览链路摘要 */
  const card = el('section', 'card');
  card.appendChild(el('div', 'card-title', '预览链路'));
  const info = el('div', 'kv-list');
  const previewName = { main: '主码流', sub: '子码流', ai: 'AI' }[w.preview] || w.preview || '—';
  const rows = [
    ['信令地址', w.signaling_url || '（未配置）'],
    ['房间 / 设备标识', w.room || '（未配置）'],
    ['预览流', previewName],
  ];
  rows.forEach(([k, v]) => {
    const r = el('div', 'kv');
    r.appendChild(el('span', 'k', k));
    r.appendChild(el('span', 'v', String(v)));
    info.appendChild(r);
  });
  card.appendChild(info);
  body.appendChild(card);
}

function kvRows(card, rows) {
  const info = el('div', 'kv-list');
  rows.forEach(([k, v]) => {
    const r = el('div', 'kv');
    r.appendChild(el('span', 'k', k));
    r.appendChild(el('span', 'v', String(v)));
    info.appendChild(r);
  });
  card.appendChild(info);
}

function renderSystem(body) {
  const c = state.cap || {};
  const card = el('section', 'card');
  card.appendChild(el('div', 'card-title', '设备能力'));
  kvRows(card, [
    ['传感器', c.sensor || '—'],
    ['采集分辨率', c.width ? `${c.width}×${c.height}@${c.fps}` : '—'],
    ['视频编码', c.h265 ? 'H.265 / H.264' : 'H.264'],
    ['音频', c.audio ? '已启用' : '未启用'],
    ['AI', c.ai ? `已启用（${c.aiEngine || '—'}）` : '未启用'],
    ['录像', c.record ? '已启用' : '未启用'],
    ['事件规则', `${c.events != null ? c.events : 0} 条`],
    ['运行时间', fmtUptime(state.uptime)],
  ]);
  body.appendChild(card);

  const card1 = el('section', 'card');
  card1.appendChild(el('div', 'card-title', '当前账号'));
  kvRows(card1, [
    ['登录账号', state.user || '—'],
    ['权限', '管理员'],
    ['账号说明', '登录账号与密码在设备配置文件中维护，管理页面不支持修改'],
  ]);
  const outBtn = el('button', 'ghost', '退出登录');
  outBtn.type = 'button';
  outBtn.onclick = logout;
  card1.appendChild(outBtn);
  body.appendChild(card1);

  const card2 = el('section', 'card');
  card2.appendChild(el('div', 'card-title', '配置生效说明'));
  kvRows(card2, [
    ['即时生效', '开关类项（如录像、检测上报）保存后立即生效'],
    ['重启编码管线', '码流编码参数变更时按需重建编码管线'],
    ['需重启进程', '传感器、ONVIF、GB28181 等结构性配置变更需重启 zsmart-device 进程'],
  ]);
  body.appendChild(card2);
}

function renderSection() {
  const { section, group } = findSection(state.currentId);
  const body = document.getElementById('body');
  const bar = document.getElementById('savebar');
  if (state.player) {
    state.player.destroy();
    state.player = null;
  }
  body.innerHTML = '';
  state.controls = [];
  state.eventsError = '';

  document.getElementById('crumb').textContent = group ? group.title : '';
  document.getElementById('sectionTitle').textContent = section.title;

  const kind = section.kind || 'config';
  if (kind === 'preview') {
    bar.hidden = true;
    renderPreview(body);
  } else if (kind === 'system') {
    bar.hidden = true;
    renderSystem(body);
  } else {
    bar.hidden = false;
    renderConfigSection(body, section);
    afterChange();
  }
}

function selectSection(id) {
  setMode('config', id);
}

/* ---- 主视图切换：预览 / 配置 ---- */
function setMode(mode, id) {
  state.mode = mode;
  const layout = document.getElementById('layout');
  document.getElementById('tabPreview').classList.toggle('active', mode === 'preview');
  document.getElementById('tabConfig').classList.toggle('active', mode === 'config');
  layout.classList.toggle('preview-mode', mode === 'preview');
  if (mode === 'preview') {
    state.currentId = PREVIEW.id;
  } else {
    const next = id || state.lastConfigId || 'device';
    state.currentId = next;
    state.lastConfigId = next;
    /* 选中项所在分组自动展开 */
    for (const g of NAV_GROUPS) {
      if (g.items.some((it) => it.id === next)) state.collapsed.delete(g.id);
    }
  }
  renderNav();
  renderSection();
  document.getElementById('content').scrollTop = 0;
}

/* ---- 登录/退出 ---- */
async function logout() {
  try {
    await fetch('/api/logout', { method: 'POST' });
  } catch (e) { /* ignore */ }
  location.replace('/login.html');
}

/* ---- 保存 / 放弃 / 重新加载 ---- */
async function save() {
  const errs = [];
  let firstId = null;
  for (const sec of configSections()) {
    for (const g of (sec.groups || [])) {
      for (const f of g.fields) {
        const e = validateField(f, state.config);
        if (e) {
          if (!firstId) firstId = sec.id;
          errs.push(`${sec.title} · ${f.l}：${e}`);
        }
      }
    }
  }
  if (errs.length) {
    if (firstId && firstId !== state.currentId) {
      selectSection(firstId);
    }
    toast('无法保存：' + errs.join('；'), 'err');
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
        msg = '已保存，需重启进程生效。';
        kind = 'warn';
      } else if (ap.ok === false) {
        msg = '已保存，但应用失败：' + (ap.msg || '未知错误');
        kind = 'err';
      } else {
        const parts = [];
        if (ap.applied && ap.applied.length) parts.push('已即时生效：' + ap.applied.join(', '));
        if (ap.restarted && ap.restarted.length) parts.push('已重启编码管线：' + ap.restarted.join(', '));
        if (ap.need_restart && ap.need_restart.length) {
          parts.push('需重启进程：' + ap.need_restart.join(', '));
          kind = 'warn';
        }
        msg = parts.length ? '已保存。' + parts.join('；') : '已保存，无配置变化。';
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
  state.eventsError = '';
  selectSection(state.currentId);
  toast('已放弃未保存的更改', 'ok');
}

async function reloadConfig(quiet) {
  try {
    const r = await apiFetch('/api/config');
    state.config = await r.json();
    if (!state.config || typeof state.config !== 'object') state.config = {};
    state.baseline = JSON.stringify(state.config);
    state.eventsError = '';
    if (state.mode === 'config') selectSection(state.currentId);
    if (!quiet) toast('已从设备重新加载配置', 'ok');
  } catch (e) {
    if (e.message !== 'unauthorized') toast('重新加载失败：' + e, 'err');
  }
}

/* ---- 状态轮询 ---- */
async function pollStatus() {
  try {
    const r = await apiFetch('/api/status');
    const j = await r.json();
    state.uptime = j.uptime_s || 0;
    document.getElementById('statusInfo').textContent = '运行 ' + fmtUptime(state.uptime);
    if (state.mode === 'config' && state.currentId === 'system' && state.cap) {
      renderSection();
    }
  } catch (e) { /* ignore */ }
}

/* ---- 启动 ---- */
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

  document.getElementById('userName').textContent = state.user || 'admin';
  document.getElementById('logoutBtn').onclick = logout;
  document.getElementById('tabPreview').onclick = () => setMode('preview');
  document.getElementById('tabConfig').onclick = () => setMode('config');
  renderDevInfo();
  document.getElementById('saveBtn').onclick = save;
  document.getElementById('revertBtn').onclick = revertChanges;
  document.getElementById('reloadBtn').onclick = () => reloadConfig(false);
  setMode('preview');
  pollStatus();
  setInterval(pollStatus, 5000);
}

boot();
