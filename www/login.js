'use strict';

const form = document.getElementById('loginForm');
const userEl = document.getElementById('loginUser');
const passEl = document.getElementById('loginPass');
const btn = document.getElementById('loginBtn');
const errEl = document.getElementById('loginErr');
const eyeBtn = document.getElementById('eyeBtn');

function showErr(msg) {
  errEl.textContent = msg;
  errEl.hidden = !msg;
}

eyeBtn.onclick = () => {
  const show = passEl.type === 'password';
  passEl.type = show ? 'text' : 'password';
  eyeBtn.setAttribute('aria-label', show ? '隐藏密码' : '显示密码');
};

async function login(e) {
  e.preventDefault();
  const user = userEl.value.trim();
  const password = passEl.value;
  if (!user || !password) {
    showErr('请输入用户名和密码');
    return;
  }
  showErr('');
  btn.disabled = true;
  try {
    const r = await fetch('/api/login', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ user, password }),
    });
    const j = await r.json().catch(() => ({}));
    if (r.ok && j.code === 0) {
      location.replace('/');
      return;
    }
    showErr('用户名或密码错误');
  } catch (err) {
    showErr('连接失败，请检查设备网络');
  } finally {
    btn.disabled = false;
  }
}

form.addEventListener('submit', login);

/* 已登录直接进入管理台 */
fetch('/api/session')
  .then((r) => r.json())
  .then((j) => {
    if (j && j.authenticated) location.replace('/');
  })
  .catch(() => {});
