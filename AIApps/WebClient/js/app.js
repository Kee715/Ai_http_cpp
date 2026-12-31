import {api, authVersion} from './api.js';
import {bindAuth, showLogin, showUser} from './auth.js';
import {loadSessions, resetSessions} from './session.js';
import {loadHistory} from './conversation.js';
import {loadModelSettings, resetSettings} from './settings.js';
import {$, notice} from './ui.js';
import './chat.js';

let syncing = false;

function logout() {
  showLogin();
  syncing = false;
  resetSessions();
  resetSettings();
}

async function login(username, restoring = false) {
  showUser(username, () => {
    logout();
    notice('登录已过期，请重新登录');
  });
  resetSessions();
  const version = authVersion;
  try {
    await loadSessions();
    if (version === authVersion) await loadModelSettings();
  } catch (error) {
    if (version !== authVersion) return;
    if (!restoring) throw error;
    logout();
  }
}

bindAuth(login, logout);

setInterval(async () => {
  if ($('chat').hidden || syncing) return;
  syncing = true;
  const version = authVersion;
  loadModelSettings();
  try {
    await loadSessions();
    if (version === authVersion) await loadHistory();
  } catch (error) {
    if (version === authVersion) notice('同步失败：' + error.message);
  } finally {
    if (version === authVersion) syncing = false;
  }
}, 3000);

// 刷新页面时，先用已有的 Cookie 恢复登录状态。
async function restoreLogin() {
  const version = authVersion;
  try {
    const user = await api('/auth/me');
    if (version === authVersion) await login(user.username, true);
  } catch {
    if (version === authVersion) logout();
  }
}

restoreLogin();
