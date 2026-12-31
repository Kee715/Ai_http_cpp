import {authVersion, openChatStream} from './api.js';
import {readReply} from './stream.js';
import {renderPending, renderHistory} from './message.js';
import {
  selectedSession, pendingReplies, drafts, historyMessages, creatingSession,
  refreshComposer, loadHistory
} from './conversation.js';
import {createSession, deletingSession, renderSessions, sessionTitle, updateSessionTitle} from './session.js';
import {$, notice} from './ui.js';

let pendingRender = 0;

function schedulePendingRender() {
  if (pendingRender) return;
  pendingRender = requestAnimationFrame(() => {
    pendingRender = 0;
    renderPending(pendingReplies.get(selectedSession));
  });
}

async function streamAnswer(id, task, version) {
  const body = await openChatStream(id, task.question, task.controller.signal);
  return readReply(body, event => {
    if (version !== authVersion) return;
    updateSessionTitle(id, event.title);
    if (!event.text) return;
    task.answer += event.text;
    if (id === selectedSession) schedulePendingRender();
  });
}

document.querySelectorAll('[data-prompt]').forEach(button => {
  button.onclick = () => {
    $('question').value = button.dataset.prompt;
    drafts.set(selectedSession, button.dataset.prompt);
    $('question').focus();
  };
});
$('question').addEventListener('keydown', event => {
  if (event.key === 'Enter' && !event.shiftKey && !event.isComposing) {
    event.preventDefault();
    $('chatForm').requestSubmit();
  }
});
$('chatForm').onsubmit = async event => {
  event.preventDefault();
  const question = $('question').value;
  if (creatingSession || deletingSession || pendingReplies.has(selectedSession) || !question.trim()) return;
  const version = authVersion;
  let id = selectedSession;
  notice('');
  if (!id) {
    id = await createSession();
    if (!id || version !== authVersion) return;
    drafts.delete('');
  }

  const task = {question, answer: '', history: historyMessages, controller: new AbortController()};
  pendingReplies.set(id, task);
  drafts.delete(id);
  $('question').value = '';
  refreshComposer();
  renderSessions();
  renderPending(task);
  let reply;
  try {
    reply = await streamAnswer(id, task, version);
    if (version !== authVersion || !reply) return;
    updateSessionTitle(id, reply.title);
  } catch (error) {
    if (version !== authVersion) return;
    if (!drafts.get(id)) drafts.set(id, question);
    if (selectedSession === id && !$('question').value) $('question').value = question;
    notice(selectedSession === id ? error.message : sessionTitle(id) + ' · ' + error.message);
  } finally {
    if (pendingReplies.get(id) === task) {
      pendingReplies.delete(id);
      renderSessions();
      if (selectedSession === id) {
        refreshComposer();
        renderPending();
      }
    }
  }
  if (selectedSession !== id || !reply) return;
  renderHistory([
    ...historyMessages,
    {role: 'user', content: question},
    {role: 'assistant', content: reply.answer}
  ]);
  loadHistory().catch(error => {
    if (version === authVersion && selectedSession === id) notice('同步失败：' + error.message);
  });
};
