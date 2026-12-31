import {api} from './api.js';
import {renderHistory} from './message.js';
import {$, notice} from './ui.js';

// 只给当前对话加载历史。切换对话时，草稿和未完成的回复仍按会话 ID 保留。
export let selectedSession = '';
export let historyMessages = [];
export const pendingReplies = new Map();
export const drafts = new Map();
export let creatingSession = false;

let historySequence = 0;
let firstId = 0;
let lastId = 0;
let loadingOlder = false;

export function setCreating(value) {
  creatingSession = value;
  refreshComposer();
}

export function refreshComposer() {
  const active = pendingReplies.has(selectedSession);
  $('send').disabled = creatingSession || active;
  $('send').textContent = active ? '回复中…' : '发送 ↑';
  $('createSession').disabled = creatingSession;
}

$('question').addEventListener('input', () => {
  drafts.set(selectedSession, $('question').value);
});

export function selectSession(id) {
  selectedSession = id;
  refreshComposer();
  $('question').value = drafts.get(selectedSession) || '';
  ++historySequence;
  firstId = lastId = 0;
  loadingOlder = false;
  $('olderMessages').disabled = false;
  $('olderMessages').hidden = true;
  const pending = pendingReplies.get(id);
  historyMessages = pending?.history || [];
  renderHistory(historyMessages, pending);
}

export function resetConversations() {
  for (const task of pendingReplies.values()) task.controller.abort();
  pendingReplies.clear();
  drafts.clear();
  creatingSession = false;
  selectSession('');
}

export async function loadHistory(older = false) {
  const id = selectedSession;
  if (!id || loadingOlder || pendingReplies.has(id)) return;
  const sequence = ++historySequence;
  const append = !older && lastId > 0;
  const query = new URLSearchParams({limit: 50});
  if (older) {
    loadingOlder = true;
    $('olderMessages').disabled = true;
    query.set('beforeId', firstId);
  } else if (append) {
    query.set('afterId', lastId);
  }
  try {
    const result = await api(`/chat/sessions/${id}/history?${query}`);
    if (sequence !== historySequence || id !== selectedSession || pendingReplies.has(id)) return;
    const scroller = $('conversation');
    const previousHeight = scroller.scrollHeight;
    const previousTop = scroller.scrollTop;
    if (older) {
      if (!result.messages.length) { $('olderMessages').hidden = true; return; }
      historyMessages = [...result.messages, ...historyMessages];
      firstId = result.firstId;
    } else {
      lastId = result.lastId;
      if (append && !result.reset) {
        if (!result.messages.length) return;
        if (!firstId) firstId = result.firstId;
        historyMessages.push(...result.messages);
      } else {
        firstId = result.firstId;
        historyMessages = result.messages;
      }
    }
    $('olderMessages').hidden = firstId <= 1;
    renderHistory(historyMessages);
    if (older) scroller.scrollTop = previousTop + scroller.scrollHeight - previousHeight;
    if (append && !result.reset && result.hasMore) await loadHistory();
  } finally {
    if (older && sequence === historySequence) {
      loadingOlder = false;
      $('olderMessages').disabled = false;
    }
  }
}

$('olderMessages').onclick = () => loadHistory(true).catch(error => notice(error.message));
