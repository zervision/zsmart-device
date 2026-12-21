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
 */

function el(tag, cls, txt) {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  if (txt != null) e.textContent = txt;
  return e;
}

export function createPlayer(container, config, opts = {}) {
  const webrtc = (config && config.webrtc) || {};
  const push = (config && config.push) || {};
  const prefer = opts.prefer || {
    app: push.app || 'live',
    stream: push.stream || 'main',
  };
  const room = webrtc.room || '';

  /* ── 页面骨架 ── */
  const card = el('section', 'card preview-card live');
  const stage = el('div', 'player-stage');
  const video = document.createElement('video');
  video.autoplay = true;
  video.muted = true;
  video.playsInline = true;
  video.setAttribute('playsinline', '');
  video.controls = true;
  stage.appendChild(video);

  const placeholder = el('div', 'player-ph');
  placeholder.appendChild(el('div', 'ph-icon', '▶'));
  placeholder.appendChild(el('div', 'ph-title', '实时预览'));
  const phText = el('div', 'ph-desc', '连接信令中…');
  placeholder.appendChild(phText);
  stage.appendChild(placeholder);

  const pill = el('div', 'player-pill');
  const pillDot = el('span', 'dot connecting');
  const pillText = el('span', 'pill-text', '连接中…');
  pill.appendChild(pillDot);
  pill.appendChild(pillText);
  stage.appendChild(pill);

  const bar = el('div', 'player-bar');
  const meta = el('div', 'player-meta', `${prefer.app}/${prefer.stream}`);
  const actions = el('div', 'player-actions');
  const fsBtn = el('button', 'ghost', '全屏');
  fsBtn.type = 'button';
  const reconnectBtn = el('button', 'ghost', '重新连接');
  reconnectBtn.type = 'button';
  actions.appendChild(fsBtn);
  actions.appendChild(reconnectBtn);
  bar.appendChild(meta);
  bar.appendChild(actions);

  const logEl = el('div', 'player-log');

  card.appendChild(stage);
  card.appendChild(bar);
  card.appendChild(logEl);
  container.appendChild(card);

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

  function log(msg, kind) {
    const t = new Date().toLocaleTimeString('zh-CN', { hour12: false });
    logEl.textContent = `[${t}] ${msg}`;
    if (kind === 'err') logEl.classList.add('err');
    else logEl.classList.remove('err');
  }

  function setStatus(text, kind) {
    pillDot.className = 'dot ' + (kind || 'connecting');
    pillText.textContent = text;
    phText.textContent = text;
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
    setStatus('连接信令中…', 'connecting');
    let sock;
    try {
      sock = new WebSocket(withToken(wsUrl, sigToken));
    } catch (e) {
      setStatus('信令地址无效', 'err');
      log('WebSocket 地址无效: ' + e.message, 'err');
      return;
    }
    ws = sock;
    sock.onopen = () => {
      if (ws !== sock || !alive) return;
      retryMs = 1000;
      setStatus('信令已连接，查询流…', 'connecting');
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
      setStatus('信令连接断开，重连中…', 'err');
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
            setStatus('等待设备推流…', 'warn');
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
      setStatus('未发现可用流', 'warn');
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
    setStatus('订阅 ' + key + '…', 'connecting');
    log('订阅流 ' + key);
    if (!wsSend('viewer.subscribe', { app: s.app, stream: s.stream, aiDetect: false })) {
      log('信令未连接，无法订阅', 'err');
    }
  }

  function updateMeta(s) {
    if (!s && current) s = current;
    if (!s) return;
    const parts = [`${s.app}/${s.stream}`];
    if (s.codecs && s.codecs.video) parts.push(String(s.codecs.video).toUpperCase());
    if (s.state) parts.push(s.state === 'pushing' ? '推流中' : s.state);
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
    if (video.srcObject) setStatus('缓冲中…', 'warn');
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
    setStatus('P2P 请求设备直连…', 'connecting');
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
      setStatus('P2P 播放中', 'ok');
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
        setStatus('P2P 播放中', 'ok');
      } else if (pc.connectionState === 'failed') {
        log('P2P 连接失败，回退 WHEP', 'warn');
        p2pFailed = true;
        closeP2P(true);
        if (current && current.state === 'pushing') startWhep();
      }
    };

    try {
      setStatus('P2P 协商中…', 'connecting');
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
      setStatus('浏览器不支持 WebRTC', 'err');
      return;
    }
    const target = fixWhepUrl(current.whepUrl);
    const pc = new window.RTCPeerConnection({ iceServers });
    whepPc = pc;
    setStatus('WHEP 协商中…', 'connecting');
    pc.ontrack = (ev) => {
      if (whepPc !== pc) return;
      attachTrack(ev);
      setStatus('WHEP 播放中', 'ok');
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
      setStatus('WHEP 播放中', 'ok');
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

  /* ── 启动 ── */
  if (!wsUrl) {
    setStatus('未配置信令地址', 'err');
    phText.textContent = '请先在「WebRTC 预览」中填写信令地址并启用。';
  } else if (!window.RTCPeerConnection) {
    setStatus('浏览器不支持 WebRTC', 'err');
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
