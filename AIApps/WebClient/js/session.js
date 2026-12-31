import {api, authVersion} from './api.js';
import {
  selectedSession, selectSession, creatingSession, setCreating, loadHistory,
  pendingReplies, drafts, resetConversations
} from './conversation.js';
import {$, notice} from './ui.js';

let sessions = [];
let sessionPage = 1;
let sessionsSequence = 0;
let menuSessionId = '';
let menuTrigger;
export let deletingSession = false;

export function resetSessions() {
  ++sessionsSequence;
  sessions = [];
  sessionPage = 1;
  deletingSession = false;
  $('sessionPages').hidden = true;
  resetConversations();
  renderSessions();
}

export function sessionTitle(id) {
  return sessions.find(session => session.id === id)?.title || '对话';
}

export function renderSessions() {
  closeSessionMenu();
  $('sessionCount').textContent = sessions.length;
  $('sessionList').replaceChildren();
  if (!sessions.length) {
    const hint = document.createElement('p');
    hint.className = 'sessions-empty';
    hint.textContent = '发送第一条消息，即可开始新对话。';
    $('sessionList').append(hint);
  }
  for (const session of sessions) {
    const {id} = session;
    const item = document.createElement('button');
    item.type = 'button';
    item.className = 'session-item';
    item.setAttribute('aria-haspopup', 'menu');
    item.classList.toggle('active', id === selectedSession);
    if (id === selectedSession) item.setAttribute('aria-current', 'page');
    const icon = document.createElement('span');
    const active = pendingReplies.has(id);
    icon.textContent = active ? '●' : '◌';
    icon.setAttribute('aria-hidden', 'true');
    const title = document.createElement('span');
    title.textContent = displayedSessionTitle(session);
    item.title = (active ? '回复中 · ' : '') + title.textContent;
    item.setAttribute('aria-label', item.title);
    item.append(icon, title);
    item.onclick = async () => {
      if (selectedSession === id) return;
      selectSession(id);
      renderSessions();
      try { await loadHistory(); } catch (error) { notice(error.message); }
    };
    item.oncontextmenu = event => {
      event.preventDefault();
      const area = item.getBoundingClientRect();
      openSessionMenu(id, item, event.clientX || area.left, event.clientY || area.bottom);
    };
    item.onkeydown = event => {
      if (event.key !== 'ContextMenu' && !(event.shiftKey && event.key === 'F10')) return;
      event.preventDefault();
      const area = item.getBoundingClientRect();
      openSessionMenu(id, item, area.left, area.bottom);
    };
    $('sessionList').append(item);
  }
}

function displayedSessionTitle(session) {
  return session.title || '新对话';
}

export function updateSessionTitle(id, title) {
  const session = sessions.find(item => item.id === id);
  if (!session || typeof title !== 'string' || !title || session.title === title) return;
  ++sessionsSequence;
  session.title = title;
  renderSessions();
}

function openSessionMenu(id, trigger, x, y) {
  const menu = $('sessionMenu');
  menuSessionId = id;
  menuTrigger = trigger;
  menu.hidden = false;
  menu.style.left = Math.max(4, Math.min(x, innerWidth - menu.offsetWidth - 4)) + 'px';
  menu.style.top = Math.max(4, Math.min(y, innerHeight - menu.offsetHeight - 4)) + 'px';
  $('deleteSession').disabled = pendingReplies.has(id) || deletingSession;
  $('deleteSession').focus({preventScroll: true});
}

function closeSessionMenu(restoreFocus = false) {
  $('sessionMenu').hidden = true;
  menuSessionId = '';
  if (restoreFocus && menuTrigger?.isConnected) menuTrigger.focus({preventScroll: true});
  menuTrigger = null;
}

document.addEventListener('pointerdown', event => {
  if (!$('sessionMenu').contains(event.target)) closeSessionMenu();
});
document.addEventListener('keydown', event => {
  if (event.key === 'Escape' && !$('sessionMenu').hidden) closeSessionMenu(true);
});
window.addEventListener('resize', () => closeSessionMenu());
$('sessionList').addEventListener('scroll', () => closeSessionMenu());

export async function loadSessions(page = sessionPage) {
  const version = authVersion;
  const sequence = ++sessionsSequence;
  const result = await api(`/chat/sessions?page=${page}&limit=50`);
  if (version !== authVersion || sequence !== sessionsSequence) return;
  if (!result.sessions.length && page > 1) return loadSessions(page - 1);
  sessionPage = page;
  $('sessionPages').hidden = page === 1 && !result.hasMore;
  $('pageNumber').textContent = page;
  $('previousPage').disabled = page <= 1;
  $('nextPage').disabled = !result.hasMore;
  if (JSON.stringify(sessions) === JSON.stringify(result.sessions)) return;
  sessions = result.sessions;
  if (selectedSession && !sessions.some(session => session.id === selectedSession)) {
    selectSession('');
  }
  renderSessions();
}

$('previousPage').onclick = () => loadSessions(sessionPage - 1).catch(error => notice(error.message));
$('nextPage').onclick = () => loadSessions(sessionPage + 1).catch(error => notice(error.message));

export async function createSession() {
  if (deletingSession || creatingSession) return '';
  const version = authVersion;
  setCreating(true);
  try {
    const result = await api('/chat/sessions', {});
    if (version !== authVersion) return '';
    if (!result.sessionId) throw new Error('无法创建新对话');
    ++sessionsSequence;
    if (sessionPage !== 1) sessions = [];
    sessionPage = 1;
    $('sessionPages').hidden = true;
    if (!sessions.some(session => session.id === result.sessionId)) {
      sessions.unshift({id: result.sessionId, title: result.title});
    }
    selectSession(result.sessionId);
    renderSessions();
    return result.sessionId;
  } catch (error) {
    if (version === authVersion) notice(error.message);
    return '';
  } finally {
    if (version === authVersion) setCreating(false);
  }
}

$('createSession').onclick = async () => {
  if (await createSession()) $('question').focus();
};

$('deleteSession').onclick = async () => {
  const id = menuSessionId;
  closeSessionMenu(true);
  if (!id || pendingReplies.has(id) || deletingSession || !window.confirm('删除这段对话及其消息？')) return;
  const version = authVersion;
  deletingSession = true;
  try {
    await api(`/chat/sessions/${id}`, undefined, 'DELETE');
    if (version !== authVersion) return;
    ++sessionsSequence;
    drafts.delete(id);
    sessions = sessions.filter(session => session.id !== id);
    if (selectedSession === id) {
      selectSession('');
    }
    renderSessions();
  } catch (error) { if (version === authVersion) notice(error.message); }
  finally {
    if (version === authVersion) {
      deletingSession = false;
    }
  }
};
