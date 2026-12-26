'use strict';

import { PREVIEW, NAV_GROUPS, ICONS, findSection, configSections } from './schema.js';
import { createPlayer } from './preview.js';

const state = {
  config: null,      /* 当前编辑中的配置对象 */
  baseline: '',      /* 上次从设备读取/保存成功的配置快照（JSON 串） */
  cap: null,         /* /api/capabilities */
  uptime: 0,         /* /api/status uptime_s */
  user: '',          /* 登录账号 */
  currentId: PREVIEW.id,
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

/* 配置路径 → 用户可读名称（用于保存结果提示） */
const PATH_LABELS = (() => {
  const map = { events: '事件规则' };
  for (const g of NAV_GROUPS) {
    for (const sec of g.items) {
      for (const grp of (sec.groups || [])) {
        for (const f of grp.fields) map[f.p] = f.l;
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
  webrtc: 'WebRTC 预览',
  onvif: 'ONVIF',
  gb28181: 'GB28181',
};

function humanPath(p) {
  if (PATH_LABELS[p]) return PATH_LABELS[p];
  const top = String(p).split('.')[0];
  if (TOP_LABELS[top]) return TOP_LABELS[top];
  return p;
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

/* ---- 字段控件（左 label + 右控件） ---- */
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
      const adv = wrap.closest('details.adv');
      if (adv) adv.open = true;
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
  bar.hidden = !dirty;
  document.getElementById('saveState').textContent = '有未保存的更改';
  document.getElementById('saveBtn').disabled = !dirty;
  document.getElementById('revertBtn').disabled = !dirty;
}

function afterChange() {
  for (const c of state.controls) {
    const disabled = !!(c.f.dep && !getPath(state.config, c.f.dep));
    c.setDisabled(disabled);
    c.showError(disabled ? '' : validateField(c.f, state.config));
  }
  refreshDirty();
}

/* ---- 导航（实时预览 + 折叠分组） ---- */
function makeNavItem(sec, active, gated) {
  const item = el('div', 'item' + (active ? ' active' : '') + (gated ? ' disabled' : ''));
  item.appendChild(icon(sec.icon || 'info', 18));
  item.appendChild(el('span', 'item-label', sec.title));
  if (gated) {
    item.appendChild(el('span', 'badge', '不支持'));
    item.title = '当前设备不支持该功能';
  } else {
    item.onclick = () => selectSection(sec.id);
  }
  return item;
}

function renderNav() {
  const nav = document.getElementById('nav');
  nav.innerHTML = '';

  const top = el('div', 'nav-top');
  top.appendChild(makeNavItem(PREVIEW, state.currentId === PREVIEW.id, false));
  nav.appendChild(top);

  NAV_GROUPS.forEach((g) => {
    const group = el('div', 'group' + (state.collapsed.has(g.id) ? ' collapsed' : ''));
    const head = el('div', 'group-head');
    head.appendChild(el('span', 'group-title', g.title));
    head.appendChild(icon('chevron', 14));
    head.querySelector('.icon').classList.add('arrow');
    head.onclick = () => {
      if (state.collapsed.has(g.id)) state.collapsed.delete(g.id);
      else state.collapsed.add(g.id);
      renderNav();
    };
    group.appendChild(head);

    const items = el('div', 'group-items');
    g.items.forEach((sec) => {
      const gated = !!(sec.gate && !sec.gate(state.cap || {}));
      const active = state.currentId === sec.id;
      items.appendChild(makeNavItem(sec, active, gated));
    });
    group.appendChild(items);
    nav.appendChild(group);
  });
}

function renderDevChip() {
  const c = state.cap || {};
  document.getElementById('devName').textContent = c.sensor || '设备';
  renderUptime();
}

function renderUptime() {
  const up = document.getElementById('devUptime');
  up.textContent = state.uptime ? '运行 ' + fmtUptime(state.uptime) : '';
}

/* ---- 页面渲染 ---- */
function renderConfigSection(body, section) {
  (section.groups || []).forEach((g) => {
    const card = el('section', 'card');
    if (g.title) card.appendChild(el('div', 'card-title', g.title));
    const main = g.fields.filter((f) => !f.adv);
    const adv = g.fields.filter((f) => f.adv);

    const addFields = (parent, list) => {
      const fields = el('div', 'fields');
      list.forEach((f) => {
        const ctl = makeField(f);
        state.controls.push(ctl);
        fields.appendChild(ctl.wrap);
      });
      parent.appendChild(fields);
    };

    addFields(card, main);
    if (adv.length) {
      const details = document.createElement('details');
      details.className = 'adv';
      const summary = document.createElement('summary');
      summary.textContent = '高级设置';
      details.appendChild(summary);
      addFields(details, adv);
      card.appendChild(details);
    }
    body.appendChild(card);
  });
}

function renderPreview(body) {
  const w = (state.config && state.config.webrtc) || {};
  const ready = !!(w.enable && w.signaling_url);
  if (!ready) {
    const card = el('section', 'card');
    const ph = el('div', 'empty-state');
    const ic = el('div', 'empty-icon');
    ic.appendChild(icon('camera', 28));
    ph.appendChild(ic);
    ph.appendChild(el('div', 'empty-title', w.enable ? '尚未配置信令地址' : '实时预览未启用'));
    ph.appendChild(el('p', 'empty-desc',
      w.enable
        ? '填写信令地址后即可在此查看实时画面。'
        : '在 WebRTC 预览设置中启用并填写信令地址后，可在此查看实时画面。'));
    const btn = el('button', 'primary', '前往设置');
    btn.type = 'button';
    btn.onclick = () => selectSection('webrtc');
    ph.appendChild(btn);
    card.appendChild(ph);
    body.appendChild(card);
    return;
  }

  const wrap = el('div', 'preview-wrap');
  body.appendChild(wrap);
  /* 实时播放器：WS 信令订阅 + P2P 直连（失败回退 WHEP），诊断面板默认折叠 */
  state.player = createPlayer(wrap, state.config);
}

function kvRows(card, rows) {
  const info = el('div', 'kv-list');
  rows.forEach(([k, v]) => {
    const r = el('div', 'kv');
    r.appendChild(el('span', 'k', k));
    const val = el('span', 'v');
    if (v && typeof v === 'object' && v.node) val.appendChild(v.node);
    else val.textContent = String(v);
    r.appendChild(val);
    info.appendChild(r);
  });
  card.appendChild(info);
}

function renderSystem(body) {
  const c = state.cap || {};
  const card = el('section', 'card');
  card.appendChild(el('div', 'card-title', '设备信息'));
  const uptimeSpan = el('span', '', state.uptime ? fmtUptime(state.uptime) : '—');
  uptimeSpan.id = 'uptimeValue';
  kvRows(card, [
    ['传感器', c.sensor || '—'],
    ['采集分辨率', c.width ? `${c.width}×${c.height}@${c.fps}` : '—'],
    ['视频编码', c.h265 ? 'H.265 / H.264' : 'H.264'],
    ['音频', c.audio ? '已启用' : '未启用'],
    ['AI 分析', c.ai ? `已启用（${c.aiEngine || '—'}）` : '未启用'],
    ['录像', c.record ? '已启用' : '未启用'],
    ['事件规则', `${c.events != null ? c.events : 0} 条`],
    ['运行时间', { node: uptimeSpan }],
  ]);
  body.appendChild(card);
}

function renderSection() {
  const { section, group } = findSection(state.currentId);
  const body = document.getElementById('body');
  const actions = document.getElementById('pageActions');
  if (state.player) {
    state.player.destroy();
    state.player = null;
  }
  body.innerHTML = '';
  actions.innerHTML = '';
  state.controls = [];
  state.eventsError = '';

  document.getElementById('crumb').textContent = group ? group.title : '';
  document.getElementById('sectionTitle').textContent = section.title;

  const kind = section.kind || 'config';
  if (kind === 'preview') {
    document.getElementById('savebar').hidden = true;
    renderPreview(body);
  } else if (kind === 'system') {
    document.getElementById('savebar').hidden = true;
    renderSystem(body);
  } else {
    const reload = el('button', 'ghost', '重新加载');
    reload.type = 'button';
    reload.prepend(icon('refresh', 16));
    reload.onclick = () => reloadConfig(false);
    actions.appendChild(reload);

    renderConfigSection(body, section);
    afterChange();
  }
}

function selectSection(id) {
  state.currentId = id;
  /* 选中项所在分组自动展开 */
  for (const g of NAV_GROUPS) {
    if (g.items.some((it) => it.id === id)) state.collapsed.delete(g.id);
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
        msg = `已保存。以下配置需重启设备进程后生效：${shown}`;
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
    const kind = findSection(state.currentId).section.kind || 'config';
    if (kind === 'config' || kind === 'preview') renderSection();
    if (!quiet) toast('已重新加载配置', 'ok');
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
    document.getElementById('devDot').className = 'dot ok';
    renderUptime();
    const upEl = document.getElementById('uptimeValue');
    if (upEl) upEl.textContent = fmtUptime(state.uptime);
  } catch (e) {
    document.getElementById('devDot').className = 'dot err';
  }
}

/* ---- 用户菜单 ---- */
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

  const uname = state.user || 'admin';
  document.getElementById('userName').textContent = uname;
  document.getElementById('userAvatar').textContent = uname.slice(0, 1);
  setupUserMenu();

  renderDevChip();
  document.getElementById('saveBtn').onclick = save;
  document.getElementById('revertBtn').onclick = revertChanges;

  selectSection(PREVIEW.id);
  pollStatus();
  setInterval(pollStatus, 5000);
}

boot();
