'use strict';

/*
 * 实时预览播放器（零构建、原生 WebRTC）
 *
 * 链路与云端观看页一致：
 *   1. 连 zeroo-media-fusion 信令 WS（webrtc.signaling_url）
 *   2. viewer.hello / viewer.list / turn.credentials 取流列表与 TURN 临时凭证
 *   3. viewer.subscribe 订阅设备发布到云端的流（push.app / push.stream）
 *   4. 优先 P2P 直连（p2p.request → p2p.offer → p2p.answer/candidate），
 *      失败或设备不支持时回退 WHEP（HTTP POST SDP）
 *
 * 界面只展示面向用户的状态（连接中 / 实时中 / 等待设备上线 / 重试中）；
 * 技术日志与链路信息收在右上角「诊断」面板里，默认折叠。
 */

function el(tag, cls, txt) {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (txt != null) e.textContent = txt;
  return e;
}

function svgIcon(paths, size) {
  const s = size || 18;
  const span = el('span');
  span.innerHTML =
    `<svg viewBox="0 0 24 24" width="${s}" height="${s}" fill="none" stroke="currentColor"` +
    ` stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round">${paths}</svg>`;
  return span;
}

const ICON_VOLUME = '<path d="M4 9.5v5h3.5L12 18V6L7.5 9.5z"/><path d="M15.5 9a4.2 4.2 0 0 1 0 6M18 6.5a7.8 7.8 0 0 1 0 11"/>';
const ICON_MUTE = '<path d="M4 9.5v5h3.5L12 18V6L7.5 9.5z"/><path d="m16 9.5 5 5M21 9.5l-5 5"/>';
const ICON_EXPAND = '<path d="M9 4H4v5M15 4h5v5M9 20H4v-5M15 20h5v-5"/>';
const ICON_REFRESH = '<path d="M19.5 12a7.5 7.5 0 1 1-2.2-5.3M19.5 4.5v4h-4"/>';

const STREAM_NAMES = { main: '主码流', sub: '子码流', ai: 'AI' };

export function createPlayer(container, config, opts = {}) {
  const webrtc = (config && config.webrtc) || {};
  const sigCfg = (config && config.signaling) || {};
  const push = (config && config.push) || {};
  const prefer = opts.prefer || {
    app: push.app || 'live',
    stream: push.stream || 'main',
  };
  const room = webrtc.room || '';
  const wsUrl = (webrtc.signaling_url || sigCfg.url || '').trim();
  const sigToken = (webrtc.signaling_token || '').trim();

  /* ── 页面骨架（对齐 zvision 预览布局：左侧视频卡片 + 白色控制栏 + 右侧可折叠面板） ── */
  const page = el('div', 'pv-page');

  const layout = el('div', 'pv-layout');
  const videoCard = el('section', 'pv-card');
  const stageOuter = el('div', 'pv-stage-outer mode-fit');
  const stage = el('div', 'pv-stage');
  const video = document.createElement('video');
  video.autoplay = true;
  video.muted = true;
  video.playsInline = true;
  video.setAttribute('playsinline', '');
  stage.appendChild(video);

  const center = el('div', 'player-center');
  const spinner = el('div', 'spinner');
  const centerText = el('div', 'state-text', '正在连接…');
  center.appendChild(spinner);
  center.appendChild(centerText);
  stage.appendChild(center);

  const pausedOverlay = el('div', 'pv-paused', '已暂停预览');
  pausedOverlay.hidden = true;
  stage.appendChild(pausedOverlay);

  const top = el('div', 'player-top');
  const pill = el('div', 'live-pill');
  const pillDot = el('span', 'dot connecting');
  const pillText = el('span', 'pill-text', '正在连接…');
  pill.appendChild(pillDot);
  pill.appendChild(pillText);
  top.appendChild(pill);

  const diagBtn = el('button', 'diag-toggle', '诊断');
  diagBtn.type = 'button';
  diagBtn.setAttribute('aria-expanded', 'false');
  top.appendChild(diagBtn);

  stageOuter.appendChild(stage);
  stageOuter.appendChild(top);
  videoCard.appendChild(stageOuter);

  /* 控制栏：视频正下方独立白色条，不遮挡画面 */
  const controls = el('div', 'pv-controls');
  const ctrlLeft = el('div', 'pv-ctrl-group');
  const ctrlRight = el('div', 'pv-ctrl-group');

  const streamList = (Array.isArray(opts.streams) && opts.streams.length)
    ? opts.streams.filter((n) => STREAM_NAMES[n])
    : [];
  const streamBtns = [];
  if (streamList.length > 1) {
    const sw = el('div', 'pv-seg');
    streamList.forEach((name) => {
      const b = el('button', 'pv-seg-btn' + (name === prefer.stream ? ' active' : ''),
        STREAM_NAMES[name]);
      b.type = 'button';
      b.onclick = () => switchStream(name);
      streamBtns.push({ name, btn: b });
      sw.appendChild(b);
    });
    ctrlLeft.appendChild(sw);
    ctrlLeft.appendChild(el('span', 'pv-divider'));
  }

  const ICON_PAUSE = '<path d="M6 19h4V5H6v14zm8-14v14h4V5h-4z" fill="currentColor" stroke="none"/>';
  const ICON_PLAY = '<path d="M8 5v14l11-7z" fill="currentColor" stroke="none"/>';
  const ICON_CAMERA = '<path d="M3 9a2 2 0 0 1 2-2h.93a2 2 0 0 0 1.664-.89l.812-1.22A2 2 0 0 1 10.07 4h3.86a2 2 0 0 1 1.664.89l.812 1.22A2 2 0 0 0 18.07 7H19a2 2 0 0 1 2 2v9a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2V9z"/><path d="M15 13a3 3 0 1 1-6 0 3 3 0 0 1 6 0z"/>';
  const ICON_ZOOM = '<path d="M21 21l-6-6m2-5a7 7 0 1 1-14 0 7 7 0 0 1 14 0zM10 7v3m0 0v3m0-3h3m-3 0H7"/>';

  const playPauseBtn = el('button', 'pv-btn');
  playPauseBtn.type = 'button';
  const playPauseIcon = el('span', 'pv-btn-icon');
  playPauseIcon.appendChild(svgIcon(ICON_PAUSE, 15));
  const playPauseText = el('span', '', '暂停');
  playPauseBtn.appendChild(playPauseIcon);
  playPauseBtn.appendChild(playPauseText);
  ctrlLeft.appendChild(playPauseBtn);

  const muteBtn = el('button', 'pv-icon-btn');
  muteBtn.type = 'button';
  muteBtn.title = '静音切换';
  muteBtn.appendChild(svgIcon(ICON_MUTE, 16));
  ctrlLeft.appendChild(muteBtn);

  const snapshotBtn = el('button', 'pv-btn');
  snapshotBtn.type = 'button';
  snapshotBtn.appendChild(svgIcon(ICON_CAMERA, 15));
  snapshotBtn.appendChild(el('span', '', '抓图'));
  ctrlLeft.appendChild(snapshotBtn);

  const reconnectBtn = el('button', 'pv-btn');
  reconnectBtn.type = 'button';
  reconnectBtn.appendChild(svgIcon(ICON_REFRESH, 15));
  reconnectBtn.appendChild(el('span', '', '重连'));
  ctrlLeft.appendChild(reconnectBtn);

  const modeSeg = el('div', 'pv-seg');
  const aspectBtns = [];
  [['fit', '自适应'], ['1to1', '1:1 原始'], ['fill', '铺满']].forEach(([mode, label]) => {
    const b = el('button', 'pv-seg-btn' + (mode === 'fit' ? ' active' : ''), label);
    b.type = 'button';
    b.onclick = () => setAspect(mode);
    aspectBtns.push({ mode, btn: b });
    modeSeg.appendChild(b);
  });
  ctrlRight.appendChild(modeSeg);

  const zoomBtn = el('button', 'pv-icon-btn');
  zoomBtn.type = 'button';
  zoomBtn.title = '电子放大 (1.5x)';
  zoomBtn.appendChild(svgIcon(ICON_ZOOM, 16));
  ctrlRight.appendChild(zoomBtn);

  const fsBtn = el('button', 'pv-icon-btn');
  fsBtn.type = 'button';
  fsBtn.title = '全屏';
  fsBtn.appendChild(svgIcon(ICON_EXPAND, 16));
  ctrlRight.appendChild(fsBtn);

  controls.appendChild(ctrlLeft);
  controls.appendChild(ctrlRight);
  videoCard.appendChild(controls);

  const zoomBadge = el('div', 'pv-zoom-badge', '电子放大 1.5x');
  zoomBadge.hidden = true;
  stageOuter.appendChild(zoomBadge);

  layout.appendChild(videoCard);

  /* ── 右侧可折叠面板：实时状态 / 画面调节 / 抓图记录 ── */
  const sidePanel = el('aside', 'pv-side');
  const tabBar = el('div', 'pv-tabs');
  const tabDefs = [
    ['status', '实时状态'],
    ['image', '画面调节'],
    ['snaps', '抓图记录'],
  ];
  const tabBtns = [];
  const panes = {};
  tabDefs.forEach(([id, label]) => {
    const b = el('button', 'pv-tab-btn' + (id === 'status' ? ' active' : ''), label);
    b.type = 'button';
    b.onclick = () => selectPanelTab(id);
    tabBtns.push({ id, btn: b });
    tabBar.appendChild(b);
  });
  const tabCount = el('span', 'pv-tab-count', '(0)');
  tabBtns[2].btn.appendChild(tabCount);
  sidePanel.appendChild(tabBar);
  const paneWrap = el('div', 'pv-pane-wrap');

  /* 实时状态 */
  const statusPane = el('div', 'pv-pane');
  const statGrid = el('div', 'pv-stats');
  const statEls = {};
  const addStat = (key, label, accent) => {
    const cell = el('div', 'pv-stat' + (accent ? ' accent' : ''));
    cell.appendChild(el('div', 'pv-stat-k', label));
    const v = el('div', 'pv-stat-v', '—');
    cell.appendChild(v);
    statGrid.appendChild(cell);
    statEls[key] = v;
  };
  addStat('codec', '编码格式');
  addStat('res', '分辨率');
  addStat('fps', '实时帧率');
  addStat('bitrate', '实时码率', true);
  addStat('qp', '平均 QP');
  addStat('loss', '丢包率');
  statusPane.appendChild(statGrid);

  const chartCard = el('div', 'pv-chart-card');
  const chartHead = el('div', 'pv-chart-head');
  chartHead.appendChild(el('span', 'pv-chart-title', '码率波动曲线'));
  chartHead.appendChild(el('span', 'pv-chart-unit', '单位: kbps'));
  chartCard.appendChild(chartHead);
  const chartCanvas = document.createElement('canvas');
  chartCanvas.width = 250;
  chartCanvas.height = 110;
  chartCanvas.className = 'pv-chart-canvas';
  chartCard.appendChild(chartCanvas);
  statusPane.appendChild(chartCard);
  panes.status = statusPane;

  /* 画面调节（仅影响本页预览显示，不改设备编码/录像） */
  const imagePane = el('div', 'pv-pane');
  imagePane.hidden = true;
  const imgState = { brightness: 100, contrast: 100, saturation: 100 };
  const applyFilter = () => {
    try {
      video.style.filter = `brightness(${imgState.brightness}%) contrast(${imgState.contrast}%) saturate(${imgState.saturation}%)`;
    } catch (e) { /* ignore */ }
  };
  const addSlider = (key, label) => {
    const box = el('div', 'pv-slider-box');
    const head = el('div', 'pv-slider-head');
    head.appendChild(el('span', '', label));
    const val = el('span', 'pv-slider-val', '100%');
    head.appendChild(val);
    const input = document.createElement('input');
    input.type = 'range';
    input.min = '50';
    input.max = '200';
    input.value = '100';
    input.className = 'pv-slider';
    input.addEventListener('input', () => {
      imgState[key] = Number(input.value) || 100;
      val.textContent = input.value + '%';
      applyFilter();
    });
    box.appendChild(head);
    box.appendChild(input);
    imagePane.appendChild(box);
    return { input, val };
  };
  const sliders = [
    addSlider('brightness', '亮度'),
    addSlider('contrast', '对比度'),
    addSlider('saturation', '饱和度'),
  ];
  const resetImgBtn = el('button', 'pv-reset-btn', '恢复默认');
  resetImgBtn.type = 'button';
  resetImgBtn.onclick = () => {
    imgState.brightness = 100; imgState.contrast = 100; imgState.saturation = 100;
    sliders.forEach((sl) => { sl.input.value = '100'; sl.val.textContent = '100%'; });
    applyFilter();
  };
  imagePane.appendChild(resetImgBtn);
  imagePane.appendChild(el('div', 'pv-pane-tip', '仅调节本页预览画面，不影响设备编码与录像'));
  panes.image = imagePane;

  /* 抓图记录 */
  const snapsPane = el('div', 'pv-pane');
  snapsPane.hidden = true;
  const snapList = el('div', 'pv-snap-list');
  const snapEmpty = el('div', 'pv-snap-empty', '点击下方“抓图”添加记录');
  snapList.appendChild(snapEmpty);
  snapsPane.appendChild(snapList);
  panes.snaps = snapsPane;

  [statusPane, imagePane, snapsPane].forEach((p) => paneWrap.appendChild(p));
  sidePanel.appendChild(paneWrap);
  layout.appendChild(sidePanel);
  page.appendChild(layout);

  function selectPanelTab(id) {
    tabBtns.forEach((t) => t.btn.classList.toggle('active', t.id === id));
    Object.keys(panes).forEach((k) => { panes[k].hidden = k !== id; });
  }

  /* 折叠/展开右侧面板：按钮在页面标题栏（app.js 渲染） */
  const toggleBtn = document.getElementById('pvToggleBtn');
  const toggleText = document.getElementById('pvToggleText');
  const toggleIcon = document.getElementById('pvToggleIcon');
  if (toggleBtn) {
    toggleBtn.onclick = () => {
      const collapsed = sidePanel.classList.toggle('collapsed');
      if (toggleText) toggleText.textContent = collapsed ? '展开面板' : '收起面板';
      if (toggleIcon) toggleIcon.style.transform = collapsed ? 'rotate(180deg)' : '';
      toggleBtn.setAttribute('aria-expanded', String(!collapsed));
    };
  }

  /* 抓图放大弹窗 */
  const snapModal = el('div', 'pv-modal');
  snapModal.hidden = true;
  const modalBox = el('div', 'pv-modal-box');
  const modalHead = el('div', 'pv-modal-head');
  const modalTitle = el('span', 'pv-modal-title', '抓图预览');
  const modalClose = el('button', 'icon-btn', '×');
  modalClose.type = 'button';
  modalHead.appendChild(modalTitle);
  modalHead.appendChild(modalClose);
  const modalBody = el('div', 'pv-modal-body');
  const modalImg = document.createElement('img');
  modalImg.alt = '抓图';
  modalBody.appendChild(modalImg);
  modalBox.appendChild(modalHead);
  modalBox.appendChild(modalBody);
  snapModal.appendChild(modalBox);
  page.appendChild(snapModal);
  const closeModal = () => { snapModal.hidden = true; };
  modalClose.onclick = closeModal;
  snapModal.onclick = (ev) => { if (ev.target === snapModal) closeModal(); };

  /* ── 诊断面板（默认折叠，覆盖在视频区下方） ── */
  const diag = el('div', 'diag-panel pv-diag');
  diag.hidden = true;
  const diagGrid = el('div', 'diag-grid');
  const diagRows = {};
  const addDiagRow = (key, label, value) => {
    const k = el('span', 'k', label);
    const v = el('span', 'v', value);
    const cell = el('div');
    cell.appendChild(k);
    cell.appendChild(v);
    diagGrid.appendChild(cell);
    diagRows[key] = v;
  };
  addDiagRow('url', '信令地址', wsUrl || '（未配置）');
  addDiagRow('room', '房间', room || '（未配置）');
  addDiagRow('streams', '开放码流',
    (Array.isArray(sigCfg.streams) && sigCfg.streams.length
      ? sigCfg.streams.map((n) => STREAM_NAMES[n] || n).join(' / ') : '—'));
  addDiagRow('mode', '连接方式', '—');
  diag.appendChild(diagGrid);

  const diagLog = el('pre', 'diag-log');
  diag.appendChild(diagLog);

  const diagActions = el('div', 'diag-actions');
  const cfgBtn = el('button', 'btn', '前往云平台设置');
  cfgBtn.type = 'button';
  cfgBtn.onclick = () => {
    if (opts.onConfigure) opts.onConfigure();
  };
  diagActions.appendChild(cfgBtn);
  diag.appendChild(diagActions);
  page.appendChild(diag);

  diagBtn.onclick = () => {
    diag.hidden = !diag.hidden;
    diagBtn.setAttribute('aria-expanded', String(!diag.hidden));
  };

  container.appendChild(page);

  /* meta 仅用于兼容内部状态文本（画面标题由 header 徽标显示） */
  const meta = el('span', 'pv-meta', STREAM_NAMES[prefer.stream] || prefer.stream);

  /* ── 状态 ── */
  let alive = true;
  let ws = null;
  let wsSeq = 0;
  let retryMs = 1000;
  let retryTimer = null;
  let hbTimer = null;

  let streams = [];
  let current = null; /* {app, stream, state, p2p, whepUrl, token} */
  let subscribedKey = '';
  let iceServers = [];
  let turnCred = null;

  let p2pPc = null;
  let p2pPeer = '';
  let p2pPendingCands = [];
  let p2pWaitingOffer = false;
  let p2pFailed = false;
  let p2pTimer = null;

  let whepPc = null;
  let whepResource = '';
  let whepRetries = 0;
  let whepRetryTimer = null;

  /* 云端信令（zcloud）要求 token 鉴权：viewer 角色 token 写 webrtc.signaling_token。
   * 同一 token 也用于 WHEP 播放（查询参数 ?token=）。 */
  function withToken(raw, tok) {
    try {
      const u = new URL(raw, location.href);
      if (tok && !u.searchParams.has('token')) u.searchParams.set('token', tok);
      return u.toString();
    } catch (e) {
      return raw;
    }
  }
  const relayOnly = new URLSearchParams(location.search).get('relay') === '1';

  /* ── 诊断日志 ── */
  const logLines = [];
  function log(msg, kind) {
    const t = new Date().toLocaleTimeString('zh-CN', { hour12: false });
    const line = el('span', kind === 'err' ? 'err' : (kind === 'warn' ? 'warn' : ''), `[${t}] ${msg}\n`);
    logLines.push(line);
    if (logLines.length > 200) {
      const old = logLines.shift();
      old.remove();
    }
    diagLog.appendChild(line);
    diagLog.scrollTop = diagLog.scrollHeight;
  }

  /* ── 面向用户的状态 ── */
  function setState(kind, text) {
    pillDot.className = 'dot ' + (kind || 'connecting');
    pillText.textContent = text;
    pill.className = 'live-pill' + (kind === 'ok' ? ' live' : '');
    centerText.textContent = text;
    spinner.hidden = kind !== 'connecting';
  }

  function setConnMode(mode) {
    diagRows.mode.textContent = mode === 'p2p'
      ? 'P2P 直连'
      : (mode === 'whep' ? '云端转发' : '—');
  }

  function showVideo(has) {
    stage.classList.toggle('has-video', has);
    if (!has) {
      const ms = video.srcObject;
      if (ms) {
        ms.getTracks().forEach((t) => t.stop());
        video.srcObject = null;
      }
    }
  }

  /* ── 信令 ── */
  function wsSend(type, payload, ref) {
    if (!ws || ws.readyState !== WebSocket.OPEN) return false;
    ws.send(JSON.stringify({
      v: 1,
      type,
      id: 'dev-' + (++wsSeq),
      ref: ref || null,
      ts: Date.now(),
      payload: payload || {},
    }));
    return true;
  }

  function closeSocket() {
    if (ws) {
      const old = ws;
      ws = null;
      old.onopen = old.onmessage = old.onclose = old.onerror = null;
      try { old.close(); } catch (e) { /* ignore */ }
    }
  }

  function connect() {
    if (!alive) return;
    clearTimeout(retryTimer);
    closeSocket();
    closeP2P(false);
    closeWhep();
    subscribedKey = '';
    current = null;
    setConnMode('');
    setState('connecting', '正在连接…');
    let sock;
    try {
      sock = new WebSocket(withToken(wsUrl, sigToken));
    } catch (e) {
      setState('err', '预览地址无效');
      log('WebSocket 地址无效: ' + e.message, 'err');
      return;
    }
    ws = sock;
    sock.onopen = () => {
      if (ws !== sock || !alive) return;
      retryMs = 1000;
      log('信令已连接 ' + wsUrl);
      wsSend('viewer.hello', {});
      wsSend('viewer.list', {});
      wsSend('turn.credentials', {});
      startHeartbeat();
    };
    sock.onmessage = (ev) => {
      if (ws !== sock) return;
      let msg;
      try { msg = JSON.parse(ev.data); } catch (e) { return; }
      handleMessage(msg);
    };
    sock.onerror = () => { /* onclose 处理 */ };
    sock.onclose = () => {
      if (ws !== sock) return;
      ws = null;
      stopHeartbeat();
      closeP2P(false);
      closeWhep();
      subscribedKey = '';
      if (!alive) return;
      setConnMode('');
      setState('err', '连接中断，正在重试…');
      log('信令连接断开', 'err');
      retryTimer = setTimeout(connect, retryMs);
      retryMs = Math.min(retryMs * 2, 15000);
    };
  }

  function startHeartbeat() {
    stopHeartbeat();
    hbTimer = setInterval(() => {
      if (!ws || ws.readyState !== WebSocket.OPEN) return;
      wsSend('heartbeat', {});
      wsSend('viewer.list', {});
    }, 15000);
  }

  function stopHeartbeat() {
    if (hbTimer) { clearInterval(hbTimer); hbTimer = null; }
  }

  function handleMessage(msg) {
    const p = (msg && msg.payload && typeof msg.payload === 'object') ? msg.payload : {};
    switch (msg.type) {
      case 'stream.list':
        streams = Array.isArray(p.streams) ? p.streams : [];
        pickAndSubscribe();
        break;
      case 'viewer.subscribed':
        if (current) {
          current.whepUrl = p.whepUrl || '';
          current.token = p.token || current.token;
          current.ticket = p.ticket || current.ticket;
          current.state = p.state || '';
          current.p2p = !!p.p2p;
          updateMeta();
          if (current.p2p) startP2P();
          else if (current.state === 'pushing') startWhep();
        }
        break;
      case 'stream.state': {
        const hit = current && p.app === current.app && p.stream === current.stream;
        if (hit) {
          current.state = p.state || '';
          if (current.state === 'pushing') {
            if (current.p2p && !p2pFailed) startP2P();
            else startWhep();
          } else if (current.state === 'stopped' || current.state === 'idle') {
            closeP2P(false);
            closeWhep();
            p2pFailed = false;
            showVideo(false);
            setConnMode('');
            setState('warn', '等待设备上线…');
          }
        }
        break;
      }
      case 'p2p.offer':
        if (current && (!p.app || p.app === current.app) &&
            (!p.stream || p.stream === current.stream)) {
          handleP2POffer(p);
        }
        break;
      case 'p2p.candidate':
        if (p2pPc && p2pPeer && (!p.from || p.from === p2pPeer)) {
          addRemoteCandidates(p.candidate);
        }
        break;
      case 'p2p.closed':
        if (current && (!p.stream || p.stream === current.stream) &&
            (!p.from || !p2pPeer || p.from === p2pPeer)) {
          log('P2P 已关闭: ' + (p.reason || 'closed'), 'warn');
          p2pFailed = true;
          closeP2P(false);
          if (current && current.state === 'pushing') startWhep();
        }
        break;
      case 'turn.credentials':
        turnCred = p;
        rebuildIceServers();
        break;
      case 'error':
        log('服务端错误: ' + (p.message || p.code || JSON.stringify(p)), 'err');
        break;
      case 'ai.detect':
      case 'heartbeat.ack':
      case 'pong':
        break;
      default:
        log('收到消息: ' + msg.type);
    }
  }

  /* ── 选流与订阅 ── */
  function pickStream() {
    if (!streams.length) return null;
    const exact = streams.find((s) => s.app === prefer.app && s.stream === prefer.stream);
    if (exact) return exact;
    if (room) {
      const byRoom = streams.find((s) => s.deviceId === room && (s.pushing || s.state === 'pushing'));
      if (byRoom) return byRoom;
    }
    const pushing = streams.filter((s) => s.pushing || s.state === 'pushing');
    if (pushing.length) {
      /* 有设备标识时优先同一设备 */
      return pushing.find((s) => !room || !s.deviceId || s.deviceId === room) || pushing[0];
    }
    return streams.find((s) => s.deviceId === room) || streams[0];
  }

  function pickAndSubscribe() {
    const s = pickStream();
    if (!s) {
      setState('warn', '等待设备上线…');
      return;
    }
    const key = s.app + '/' + s.stream;
    updateMeta(s);
    if (subscribedKey === key && current) {
      if (s.pushing || s.state === 'pushing') {
        current.state = 'pushing';
        if (current.p2p && !p2pFailed) startP2P();
        else if (!current.p2p) startWhep();
      }
      return;
    }
    if (current) {
      wsSend('viewer.unsubscribe', { app: current.app, stream: current.stream });
    }
    closeP2P(true);
    closeWhep();
    p2pFailed = false;
    whepRetries = 0;
    current = { app: s.app, stream: s.stream, state: s.state || '', p2p: !!s.p2p, whepUrl: '', token: sigToken, ticket: '' };
    subscribedKey = key;
    setState('connecting', '正在连接…');
    log('订阅流 ' + key);
    if (!wsSend('viewer.subscribe', { app: s.app, stream: s.stream, aiDetect: false })) {
      log('信令未连接，无法订阅', 'err');
    }
  }

  let liveCodec = '';

  function updateMeta(s) {
    if (!s && current) s = current;
    if (!s) return;
    const parts = [STREAM_NAMES[s.stream] || `${s.app}/${s.stream}`];
    if (s.codecs && s.codecs.video) {
      liveCodec = String(s.codecs.video);
      parts.push(liveCodec.toUpperCase());
    }
    meta.textContent = parts.join(' · ');
    refreshConfigStats();
  }

  /* 切换主/子码流：改订阅的流名，重新走订阅 → P2P/WHEP 建链。 */
  function switchStream(name) {
    if (!name || prefer.stream === name) return;
    prefer.stream = name;
    liveCodec = '';
    streamBtns.forEach((x) => x.btn.classList.toggle('active', x.name === name));
    meta.textContent = STREAM_NAMES[name] || name;
    log('切换预览流 ' + (STREAM_NAMES[name] || name));
    p2pFailed = false;
    whepRetries = 0;
    bitrateHistory.length = 0;
    lastRtp = { bytes: 0, ts: 0 };
    refreshConfigStats();
    drawChart();
    pickAndSubscribe();
  }

  /* ── ICE（TURN 凭证） ── */
  function turnHost() {
    try {
      const h = new URL(wsUrl, location.href).hostname;
      if (h && h !== '127.0.0.1' && h !== 'localhost') return h;
    } catch (e) { /* ignore */ }
    return location.hostname || '127.0.0.1';
  }

  function rebuildIceServers() {
    if (!turnCred || !turnCred.username) {
      iceServers = [];
      return;
    }
    const host = turnHost();
    iceServers = [
      { urls: 'stun:' + host + ':3478' },
      {
        urls: 'turn:' + host + ':3478?transport=udp',
        username: turnCred.username,
        credential: turnCred.password,
      },
    ];
    log('已获取 TURN 临时凭证');
  }

  function waitIceComplete(pc, timeoutMs) {
    return new Promise((resolve) => {
      if (pc.iceGatheringState === 'complete') { resolve(); return; }
      let done = false;
      const finish = () => {
        if (done) return;
        done = true;
        clearTimeout(timer);
        pc.removeEventListener('icegatheringstatechange', onChange);
        resolve();
      };
      const onChange = () => { if (pc.iceGatheringState === 'complete') finish(); };
      const timer = setTimeout(finish, timeoutMs);
      pc.addEventListener('icegatheringstatechange', onChange);
    });
  }

  /* ── 视频挂载 ── */
  function attachTrack(ev) {
    if (!video.srcObject) video.srcObject = new MediaStream();
    const ms = video.srcObject;
    const tracks = (ev.streams && ev.streams[0])
      ? ev.streams[0].getTracks()
      : (ev.track ? [ev.track] : []);
    tracks.forEach((t) => {
      if (!ms.getTracks().some((x) => x.id === t.id)) ms.addTrack(t);
    });
    stage.classList.add('has-video');
    video.play().catch(() => {});
  }

  video.addEventListener('playing', () => {
    stage.classList.add('has-video');
  });
  video.addEventListener('waiting', () => {
    if (video.srcObject) setState('warn', '缓冲中…');
  });

  /* ── P2P 直连 ── */
  function closeP2P(sendStop) {
    if (p2pTimer) { clearTimeout(p2pTimer); p2pTimer = null; }
    const pc = p2pPc;
    const wasConnected = stage.classList.contains('has-video');
    p2pPc = null;
    p2pPeer = '';
    p2pPendingCands = [];
    p2pWaitingOffer = false;
    if (pc) {
      pc.onicecandidate = null;
      pc.ontrack = null;
      pc.onconnectionstatechange = null;
      try { pc.close(); } catch (e) { /* ignore */ }
    }
    if (sendStop && current && ws && ws.readyState === WebSocket.OPEN) {
      wsSend('p2p.stop', { app: current.app, stream: current.stream });
    }
    if (wasConnected && !whepPc) showVideo(false);
  }

  function startP2P() {
    if (!current || !current.p2p || p2pFailed) return;
    if (p2pPc || p2pWaitingOffer) return;
    if (!window.RTCPeerConnection) {
      p2pFailed = true;
      if (current.state === 'pushing') startWhep();
      return;
    }
    p2pWaitingOffer = true;
    setState('connecting', '正在连接…');
    log('P2P 请求设备直连 ' + current.app + '/' + current.stream);
    if (!wsSend('p2p.request', { app: current.app, stream: current.stream })) {
      p2pWaitingOffer = false;
      p2pFailed = true;
      return;
    }
    p2pTimer = setTimeout(() => {
      p2pTimer = null;
      if (p2pPc || whepPc || !current || !current.p2p) return;
      log('P2P 建立超时，回退 WHEP', 'warn');
      p2pFailed = true;
      closeP2P(true);
      if (current && current.state === 'pushing') startWhep();
    }, 8000);
  }

  function flushPendingCands(pc) {
    if (!pc || !p2pPendingCands.length) return;
    const list = p2pPendingCands;
    p2pPendingCands = [];
    list.forEach((cand) => {
      pc.addIceCandidate(cand).catch((e) => log('P2P addIceCandidate: ' + e.message, 'warn'));
    });
  }

  function addRemoteCandidates(text) {
    const pc = p2pPc;
    if (!pc || !text) return;
    const lines = String(text).split(/\r?\n/);
    for (let raw of lines) {
      let line = raw.trim();
      if (line.startsWith('a=')) line = line.slice(2);
      if (!line.startsWith('candidate:')) continue;
      const cand = { candidate: line, sdpMid: '0', sdpMLineIndex: 0 };
      if (!pc.remoteDescription || !pc.remoteDescription.type) {
        p2pPendingCands.push(cand);
      } else {
        pc.addIceCandidate(cand).catch((e) => log('P2P addIceCandidate: ' + e.message, 'warn'));
      }
    }
  }

  async function handleP2POffer(p) {
    if (!current || !p || !p.sdp || !p.from) return;
    if (p2pPc && p2pPeer === p.from) {
      log('P2P：忽略重复 offer');
      return;
    }
    if (p2pPc) closeP2P(false);
    p2pWaitingOffer = false;
    if (!window.RTCPeerConnection) {
      p2pFailed = true;
      if (current.state === 'pushing') startWhep();
      return;
    }
    const p2pOpts = { iceServers };
    if (relayOnly) p2pOpts.iceTransportPolicy = 'relay';
    const pc = new window.RTCPeerConnection(p2pOpts);
    p2pPc = pc;
    p2pPeer = p.from;
    p2pPendingCands = [];

    pc.ontrack = (ev) => {
      if (p2pPc !== pc) return;
      attachTrack(ev);
      setConnMode('p2p');
      setState('ok', '实时中');
      updateMeta();
    };
    pc.onicecandidate = (ev) => {
      if (p2pPc !== pc || !ev.candidate || !current) return;
      wsSend('p2p.candidate', {
        app: current.app,
        stream: current.stream,
        to: p.from,
        candidate: ev.candidate.candidate,
      });
    };
    pc.onconnectionstatechange = () => {
      if (p2pPc !== pc) return;
      log('P2P 状态: ' + pc.connectionState);
      if (pc.connectionState === 'connected' || pc.connectionState === 'completed') {
        if (p2pTimer) { clearTimeout(p2pTimer); p2pTimer = null; }
        setConnMode('p2p');
        setState('ok', '实时中');
      } else if (pc.connectionState === 'failed') {
        log('P2P 连接失败，回退 WHEP', 'warn');
        p2pFailed = true;
        closeP2P(true);
        if (current && current.state === 'pushing') startWhep();
      }
    };

    try {
      setState('connecting', '正在连接…');
      await pc.setRemoteDescription({ type: 'offer', sdp: p.sdp });
      if (p2pPc !== pc) return;
      flushPendingCands(pc);
      const answer = await pc.createAnswer();
      await pc.setLocalDescription(answer);
      await waitIceComplete(pc, 2000);
      if (p2pPc !== pc) return;
      wsSend('p2p.answer', {
        app: current.app,
        stream: current.stream,
        to: p.from,
        sdp: pc.localDescription.sdp,
      });
      log('P2P 应答已发送 peer=' + p.from);
    } catch (e) {
      if (p2pPc === pc) {
        log('P2P 应答失败: ' + e.message, 'err');
        p2pFailed = true;
        closeP2P(true);
        if (current && current.state === 'pushing') startWhep();
      }
    }
  }

  /* ── WHEP 回退 ── */
  function fixWhepUrl(raw) {
    try {
      const u = new URL(raw, location.href);
      const h = u.hostname;
      if ((h === '127.0.0.1' || h === 'localhost') &&
          location.hostname !== '127.0.0.1' && location.hostname !== 'localhost') {
        u.host = location.host;
        u.protocol = location.protocol === 'https:' ? 'https:' : 'http:';
      }
      if (current && !current.ticket && current.token && !u.searchParams.has('token')) {
        u.searchParams.set('token', current.token);
      }
      return u.toString();
    } catch (e) {
      return raw;
    }
  }

  function closeWhep() {
    if (whepRetryTimer) { clearTimeout(whepRetryTimer); whepRetryTimer = null; }
    const pc = whepPc;
    whepPc = null;
    if (pc) {
      pc.onicecandidate = null;
      pc.ontrack = null;
      pc.onconnectionstatechange = null;
      try { pc.close(); } catch (e) { /* ignore */ }
    }
    if (whepResource) {
      const res = whepResource;
      whepResource = '';
      const opts = { method: 'DELETE', mode: 'cors' };
      if (current && current.ticket) {
        opts.headers = { Authorization: 'Bearer ' + current.ticket };
      }
      fetch(res, opts).catch(() => {});
    }
    if (!p2pPc) showVideo(false);
  }

  async function startWhep() {
    if (!current || !current.whepUrl || whepPc) return;
    if (!window.RTCPeerConnection) {
      setState('err', '当前浏览器不支持实时预览');
      return;
    }
    const target = fixWhepUrl(current.whepUrl);
    const pc = new window.RTCPeerConnection({ iceServers });
    whepPc = pc;
    setState('connecting', '正在连接…');
    pc.ontrack = (ev) => {
      if (whepPc !== pc) return;
      attachTrack(ev);
      setConnMode('whep');
      setState('ok', '实时中');
      updateMeta();
    };
    pc.onconnectionstatechange = () => {
      if (whepPc !== pc) return;
      log('WebRTC 状态: ' + pc.connectionState);
      if (pc.connectionState === 'failed') {
        closeWhep();
        if (current && current.state === 'pushing' && whepRetries < 5) {
          whepRetries += 1;
          whepRetryTimer = setTimeout(() => {
            if (current && current.state === 'pushing') startWhep();
          }, 1500);
        }
      }
    };
    try {
      pc.addTransceiver('video', { direction: 'recvonly' });
      pc.addTransceiver('audio', { direction: 'recvonly' });
      const offer = await pc.createOffer();
      await pc.setLocalDescription(offer);
      await waitIceComplete(pc, 2000);
      if (whepPc !== pc) return;
      log('WHEP POST ' + target);
      const postHeaders = { 'Content-Type': 'application/sdp', Accept: 'application/sdp' };
      if (current && current.ticket) {
        postHeaders.Authorization = 'Bearer ' + current.ticket;
      }
      const res = await fetch(target, {
        method: 'POST',
        mode: 'cors',
        headers: postHeaders,
        body: pc.localDescription.sdp,
      });
      const text = await res.text();
      if (!res.ok) throw new Error('WHEP ' + res.status + ' ' + text.slice(0, 160));
      if (whepPc !== pc) return;
      const loc = res.headers.get('Location');
      if (loc) {
        try { whepResource = new URL(loc, target).toString(); } catch (e) { whepResource = loc; }
        if (current && !current.ticket && current.token && whepResource.indexOf('token=') < 0) {
          whepResource += (whepResource.indexOf('?') >= 0 ? '&' : '?') +
            'token=' + encodeURIComponent(current.token);
        }
      }
      await pc.setRemoteDescription({ type: 'answer', sdp: text });
      if (whepPc !== pc) return;
      whepRetries = 0;
      setConnMode('whep');
      setState('ok', '实时中');
      log('WHEP 协商完成');
    } catch (e) {
      if (whepPc === pc) {
        log('WHEP 失败: ' + e.message, 'err');
        closeWhep();
        if (current && current.state === 'pushing' && whepRetries < 5) {
          whepRetries += 1;
          whepRetryTimer = setTimeout(() => {
            if (current && current.state === 'pushing') startWhep();
          }, 1500);
        }
      }
    }
  }

  /* ── 右侧面板：实时状态 ── */
  const bitrateHistory = [];
  let lastRtp = { bytes: 0, ts: 0 };
  let statsTimer = null;

  function streamCfg() {
    return ((config && config.streams) || {})[prefer.stream] || {};
  }
  function encCfg() {
    return streamCfg().encoder || {};
  }
  function codecLabel() {
    const raw = String(liveCodec || (config && config.video_codec) || 'h264').toLowerCase();
    if (raw.includes('265') || raw.includes('hevc')) return 'H.265';
    if (raw.includes('264') || raw.includes('avc')) return 'H.264';
    return raw.toUpperCase();
  }
  function resLabel(w, h) {
    if (h >= 2160 || w >= 3840) return '4K';
    if (h >= 1080 || w >= 1920) return '1080P';
    if (h >= 720 || w >= 1280) return '720P';
    if (w >= 704) return 'D1';
    return `${w}×${h}`;
  }
  function currentResolution() {
    const vw = Number(video.videoWidth) || 0;
    const vh = Number(video.videoHeight) || 0;
    if (vw && vh) return { w: vw, h: vh };
    const enc = encCfg();
    return { w: Number(enc.width) || 0, h: Number(enc.height) || 0 };
  }
  function refreshConfigStats() {
    const { w, h } = currentResolution();
    const badgeText = document.getElementById('pvBadgeText');
    if (badgeText) {
      badgeText.textContent = STREAM_NAMES[prefer.stream] +
        (w && h ? ' · ' + resLabel(w, h) : '');
    }
    statEls.codec.textContent = codecLabel();
    statEls.res.textContent = (w && h) ? `${w}×${h}` : '—';
  }

  function drawChart() {
    const ctx = chartCanvas.getContext && chartCanvas.getContext('2d');
    if (!ctx) return;
    const w = chartCanvas.width;
    const h = chartCanvas.height;
    ctx.clearRect(0, 0, w, h);
    ctx.strokeStyle = '#F3F4F6';
    ctx.lineWidth = 1;
    for (let i = 1; i <= 3; i++) {
      const y = (h / 4) * i;
      ctx.beginPath();
      ctx.moveTo(0, y);
      ctx.lineTo(w, y);
      ctx.stroke();
    }
    const data = bitrateHistory;
    if (data.length < 2) return;
    const cfgBr = Number(encCfg().bitrate_kbps) || 2048;
    const maxVal = Math.max(cfgBr * 1.4, ...data, 1);
    const stepX = w / (data.length - 1);
    const yOf = (v) => h - (Math.min(v, maxVal) / maxVal) * (h - 14) - 6;
    ctx.beginPath();
    ctx.moveTo(0, h);
    data.forEach((v, idx) => ctx.lineTo(idx * stepX, yOf(v)));
    ctx.lineTo((data.length - 1) * stepX, h);
    ctx.closePath();
    const grad = ctx.createLinearGradient(0, 0, 0, h);
    grad.addColorStop(0, 'rgba(224, 79, 68, 0.22)');
    grad.addColorStop(1, 'rgba(224, 79, 68, 0)');
    ctx.fillStyle = grad;
    ctx.fill();
    ctx.beginPath();
    data.forEach((v, idx) => {
      const x = idx * stepX;
      const y = yOf(v);
      if (idx === 0) ctx.moveTo(x, y);
      else ctx.lineTo(x, y);
    });
    ctx.strokeStyle = '#E04F44';
    ctx.lineWidth = 2;
    ctx.stroke();
  }

  async function sampleStats() {
    if (!alive) return;
    let fps = 0;
    let kbps = 0;
    let qp = null;
    let loss = null;
    const pc = p2pPc || whepPc;
    if (pc && typeof pc.getStats === 'function') {
      try {
        const report = await pc.getStats();
        report.forEach((r) => {
          if (r.type !== 'inbound-rtp') return;
          if (r.kind !== 'video' && r.mediaType !== 'video') return;
          if (r.framesPerSecond) fps = Number(r.framesPerSecond) || 0;
          if (r.bytesReceived != null) {
            const now = Date.now();
            if (lastRtp.ts && now > lastRtp.ts && r.bytesReceived >= lastRtp.bytes) {
              kbps = ((r.bytesReceived - lastRtp.bytes) * 8) / (now - lastRtp.ts);
            }
            lastRtp = { bytes: r.bytesReceived, ts: now };
          }
          if (r.packetsReceived > 0 && r.packetsLost != null) {
            loss = Math.max(0, r.packetsLost) * 100 / (r.packetsLost + r.packetsReceived);
          }
        });
      } catch (e) { /* ignore */ }
    }
    try {
      const r = await fetch('/api/telemetry');
      if (r.ok) {
        const t = await r.json();
        const sid = prefer.stream === 'main' ? 0 : (prefer.stream === 'sub' ? 1 : 2);
        const row = (t.streams || []).find((x) => x.stream_id === sid);
        if (row) {
          if (!fps) fps = Number(row.fps_actual) || 0;
          if (row.mean_qp != null && row.mean_qp >= 0) qp = row.mean_qp;
          if (!kbps && row.frame_bytes && row.fps_actual) {
            kbps = (Number(row.frame_bytes) * 8 * Number(row.fps_actual)) / 1000;
          }
        }
      }
    } catch (e) { /* ignore */ }
    if (!alive) return;
    statEls.fps.textContent = fps ? `${Math.round(fps)} fps` : '—';
    if (kbps > 0) {
      statEls.bitrate.textContent = `${Math.round(kbps)} kbps`;
      bitrateHistory.push(Math.round(kbps));
      if (bitrateHistory.length > 24) bitrateHistory.shift();
      drawChart();
    }
    statEls.qp.textContent = qp != null ? String(qp) : '—';
    if (loss != null) {
      statEls.loss.textContent = `${loss.toFixed(1)}%`;
      statEls.loss.className = 'pv-stat-v ' + (loss > 2 ? 'warn' : 'ok');
    }
    const { w, h } = currentResolution();
    if (w && h) {
      statEls.res.textContent = `${w}×${h}`;
      const badgeText = document.getElementById('pvBadgeText');
      if (badgeText) badgeText.textContent = STREAM_NAMES[prefer.stream] + ' · ' + resLabel(w, h);
    }
  }

  /* ── 抓图记录 ── */
  let snapCount = 0;
  function addSnapshot(dataUrl, label) {
    if (snapEmpty) snapEmpty.remove();
    snapCount += 1;
    tabCount.textContent = `(${snapCount})`;
    const sc = streamCfg();
    const enc = encCfg();
    const timeStr = new Date().toLocaleTimeString('zh-CN', { hour12: false });
    const item = el('div', 'pv-snap-item');
    const img = document.createElement('img');
    img.src = dataUrl;
    img.alt = '抓图';
    item.appendChild(img);
    const cap = el('div', 'pv-snap-cap');
    cap.appendChild(el('span', '', timeStr));
    cap.appendChild(el('span', '', STREAM_NAMES[prefer.stream] || ''));
    item.appendChild(cap);
    item.onclick = () => {
      modalImg.src = dataUrl;
      modalTitle.textContent = `抓图预览 · ${timeStr} (${enc.width || '?'}×${enc.height || '?'})`;
      snapModal.hidden = false;
    };
    snapList.prepend(item);
    return { dataUrl, label: label || sc.name || '' };
  }

  /* ── 画面比例 / 电子放大 / 播放暂停 ── */
  function setAspect(mode) {
    stageOuter.classList.remove('mode-fit', 'mode-1to1', 'mode-fill');
    stageOuter.classList.add('mode-' + mode);
    aspectBtns.forEach((x) => x.btn.classList.toggle('active', x.mode === mode));
  }
  let zoomed = false;
  zoomBtn.onclick = () => {
    zoomed = !zoomed;
    stage.classList.toggle('zoomed', zoomed);
    zoomBadge.hidden = !zoomed;
    zoomBtn.classList.toggle('active', zoomed);
  };
  let paused = false;
  function setPaused(on) {
    paused = !!on;
    pausedOverlay.hidden = !paused;
    playPauseText.textContent = paused ? '播放' : '暂停';
    playPauseIcon.innerHTML = '';
    playPauseIcon.appendChild(svgIcon(paused ? ICON_PLAY : ICON_PAUSE, 15));
    try {
      if (paused) video.pause(); else video.play().catch(() => {});
    } catch (e) { /* ignore */ }
  }
  playPauseBtn.onclick = () => setPaused(!paused);
  video.addEventListener('playing', () => { refreshConfigStats(); });

  snapshotBtn.onclick = () => {
    try {
      if (!video.videoWidth || !video.videoHeight) {
        log('当前没有画面，无法抓图', 'warn');
        return;
      }
      const c = document.createElement('canvas');
      c.width = video.videoWidth;
      c.height = video.videoHeight;
      const ctx = c.getContext && c.getContext('2d');
      if (!ctx) return;
      ctx.drawImage(video, 0, 0, c.width, c.height);
      const url = c.toDataURL('image/jpeg', 0.9);
      addSnapshot(url);
      selectPanelTab('snaps');
    } catch (e) {
      log('抓图失败: ' + e.message, 'err');
    }
  };

  /* ── 交互 ── */
  reconnectBtn.onclick = () => {
    retryMs = 1000;
    connect();
  };
  fsBtn.onclick = () => {
    const target = stageOuter;
    if (!document.fullscreenElement) {
      if (target.requestFullscreen) target.requestFullscreen().catch(() => {});
    } else if (document.exitFullscreen) {
      document.exitFullscreen().catch(() => {});
    }
  };
  muteBtn.onclick = () => {
    video.muted = !video.muted;
    muteBtn.innerHTML = '';
    muteBtn.appendChild(svgIcon(video.muted ? ICON_MUTE : ICON_VOLUME, 16));
    muteBtn.classList.toggle('active', video.muted);
  };

  /* ── 启动 ── */
  refreshConfigStats();
  drawChart();
  sampleStats();
  statsTimer = setInterval(sampleStats, 1000);

  if (!wsUrl) {
    setState('err', '未配置信令地址');
    log('未配置信令地址', 'err');
  } else if (!window.RTCPeerConnection) {
    setState('err', '当前浏览器不支持实时预览');
  } else {
    connect();
  }

  return {
    stream() { return prefer.stream; },
    setStream(name) { switchStream(name); },
    destroy() {
      alive = false;
      clearTimeout(retryTimer);
      if (statsTimer) { clearInterval(statsTimer); statsTimer = null; }
      stopHeartbeat();
      closeSocket();
      closeP2P(false);
      closeWhep();
      showVideo(false);
      if (document.fullscreenElement === stageOuter) {
        document.exitFullscreen().catch(() => {});
      }
    },
  };
}
