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
  const push = (config && config.push) || {};
  const prefer = opts.prefer || {
    app: push.app || 'live',
    stream: push.stream || 'main',
  };
  const room = webrtc.room || '';

  /* ── 页面骨架 ── */
  const shell = el('div', 'player-shell');
  const stage = el('div', 'player-stage');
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
  stage.appendChild(top);

  const controls = el('div', 'player-controls');
  const meta = el('div', 'meta', STREAM_NAMES[prefer.stream] || prefer.stream);
  const actions = el('div', 'actions');

  const muteBtn = el('button', 'ctrl-btn');
  muteBtn.type = 'button';
  muteBtn.title = '声音';
  muteBtn.appendChild(svgIcon(ICON_MUTE));
  const fsBtn = el('button', 'ctrl-btn');
  fsBtn.type = 'button';
  fsBtn.title = '全屏';
  fsBtn.appendChild(svgIcon(ICON_EXPAND));
  const reconnectBtn = el('button', 'ctrl-btn with-label');
  reconnectBtn.type = 'button';
  reconnectBtn.appendChild(svgIcon(ICON_REFRESH, 16));
  reconnectBtn.appendChild(el('span', 'label', '重连'));

  actions.appendChild(muteBtn);
  actions.appendChild(fsBtn);
  actions.appendChild(reconnectBtn);
  controls.appendChild(meta);
  controls.appendChild(actions);
  stage.appendChild(controls);

  shell.appendChild(stage);
  container.appendChild(shell);

  /* ── 诊断面板（默认折叠） ── */
  const diag = el('div', 'diag-panel');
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
  const previewName = STREAM_NAMES[webrtc.preview] || webrtc.preview || '—';
  addDiagRow('url', '信令地址', webrtc.signaling_url || '（未配置）');
  addDiagRow('room', '房间', room || '（未配置）');
  addDiagRow('preview', '预览流', previewName);
  addDiagRow('mode', '连接方式', '—');
  diag.appendChild(diagGrid);

  const diagLog = el('pre', 'diag-log');
  diag.appendChild(diagLog);

  const diagActions = el('div', 'diag-actions');
  const cfgBtn = el('button', 'ghost', '前往 WebRTC 设置');
  cfgBtn.type = 'button';
  cfgBtn.onclick = () => {
    if (opts.onConfigure) opts.onConfigure();
  };
  diagActions.appendChild(cfgBtn);
  diag.appendChild(diagActions);
  container.appendChild(diag);

  diagBtn.onclick = () => {
    diag.hidden = !diag.hidden;
    diagBtn.setAttribute('aria-expanded', String(!diag.hidden));
  };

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

  const wsUrl = (webrtc.signaling_url || '').trim();
  /* 云端信令（zcloud）要求 token 鉴权：viewer 角色 token 写 webrtc.signaling_token。
   * 同一 token 也用于 WHEP 播放（查询参数 ?token=）。旧 C 直连信令不需要 token，
   * 留空时按原样连接。 */
  const sigToken = (webrtc.signaling_token || '').trim();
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

  function updateMeta(s) {
    if (!s && current) s = current;
    if (!s) return;
    const parts = [STREAM_NAMES[s.stream] || `${s.app}/${s.stream}`];
    if (s.codecs && s.codecs.video) parts.push(String(s.codecs.video).toUpperCase());
    meta.textContent = parts.join(' · ');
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

  /* ── 交互 ── */
  reconnectBtn.onclick = () => {
    retryMs = 1000;
    connect();
  };
  fsBtn.onclick = () => {
    if (stage.requestFullscreen) stage.requestFullscreen().catch(() => {});
  };
  muteBtn.onclick = () => {
    video.muted = !video.muted;
    muteBtn.innerHTML = '';
    muteBtn.appendChild(svgIcon(video.muted ? ICON_MUTE : ICON_VOLUME));
  };

  /* ── 启动 ── */
  if (!wsUrl) {
    setState('err', '未配置信令地址');
    log('未配置信令地址', 'err');
  } else if (!window.RTCPeerConnection) {
    setState('err', '当前浏览器不支持实时预览');
  } else {
    connect();
  }

  return {
    destroy() {
      alive = false;
      clearTimeout(retryTimer);
      stopHeartbeat();
      closeSocket();
      closeP2P(false);
      closeWhep();
      showVideo(false);
      if (document.fullscreenElement === stage) {
        document.exitFullscreen().catch(() => {});
      }
    },
  };
}
