import {api, changeAccount} from './api.js';
import {$, notice} from './ui.js';

export function showLogin() {
  changeAccount();
  $('auth').hidden = false;
  $('chat').hidden = true;
  $('password').value = '';
}

export function showUser(username, onExpired) {
  changeAccount(onExpired);
  $('auth').hidden = true;
  $('chat').hidden = false;
  $('currentUser').textContent = username;
  $('userAvatar').textContent = username.slice(0, 1).toUpperCase();
  $('password').value = '';
  notice('');
}

export function bindAuth(onLogin, onLogout) {
  async function authenticate(registration) {
    if ($('login').disabled || !$('authForm').reportValidity()) return;
    $('login').disabled = true;
    $('register').disabled = true;
    try {
      await api(registration ? '/register' : '/login', {
        username: $('username').value, password: $('password').value
      });
      if (registration) { notice('注册成功，现在可以登录'); return; }
      const user = await api('/auth/me');
      await onLogin(user.username);
      $('question').focus();
    } catch (error) {
      notice(error.message);
    } finally {
      $('login').disabled = false;
      $('register').disabled = false;
    }
  }

  $('authForm').onsubmit = event => { event.preventDefault(); authenticate(false); };
  $('register').onclick = () => authenticate(true);
  $('logout').onclick = async () => {
    try {
      await api('/logout', {});
      onLogout();
      notice('已退出登录');
    } catch (error) { notice(error.message); }
  };
}
