// 登录或退出时更新版本，旧账号的迟到响应不能影响新账号。
export let authVersion = 0;
let onExpired;

export function changeAccount(expiredHandler) {
  ++authVersion;
  onExpired = expiredHandler;
}

async function request(path, body, method, signal) {
  const version = authVersion;
  const options = {method, signal};
  if (body !== undefined) {
    options.headers = {'Content-Type': 'application/json'};
    options.body = JSON.stringify(body);
  }
  const response = await fetch(path, options);
  if (!response.ok) {
    const data = await response.json().catch(() => null);
    if (response.status === 401 && version === authVersion) onExpired?.();
    throw new Error(data?.error || `请求失败：${response.status}`);
  }
  return response;
}

export async function api(path, body, method = body === undefined ? 'GET' : 'POST') {
  const response = await request(path, body, method);
  return response.json();
}

export async function openChatStream(sessionId, question, signal) {
  const response = await request('/chat/stream', {sessionId, question}, 'POST', signal);
  return response.body;
}
