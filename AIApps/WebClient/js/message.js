import {$} from './ui.js';

const markdown = window.markdownit?.({html: false, breaks: true});
if (markdown) markdown.disable('image');

function writeMessage(content, role, text) {
  if (role === 'user' || !markdown) content.textContent = text;
  else content.innerHTML = markdown.render(text);
}

function messageElement(role, text) {
  const isUser = role === 'user';
  const article = document.createElement('article');
  article.className = 'message ' + (isUser ? 'from-user' : 'from-assistant');
  const label = document.createElement('div');
  label.className = 'message-role';
  label.textContent = isUser ? '你' : '✦  AI CHAT';
  const content = document.createElement('div');
  content.className = 'message-content' + (isUser ? '' : ' markdown');
  writeMessage(content, role, text);
  article.append(label, content);
  return article;
}

export function renderPending(pendingReply) {
  const container = $('messages');
  const scroller = $('conversation');
  const follow = scroller.scrollTop + scroller.clientHeight >= scroller.scrollHeight - 64;
  let assistant = container.querySelector('.pending-assistant');
  if (pendingReply) {
    if (!assistant) {
      const user = messageElement('user', pendingReply.question);
      user.classList.add('pending-user');
      assistant = messageElement('assistant', '');
      assistant.classList.add('pending-assistant');
      container.append(user, assistant);
    }
    const content = assistant.querySelector('.message-content');
    if (pendingReply.answer) writeMessage(content, 'assistant', pendingReply.answer);
    else content.textContent = '等待回复…';
  } else {
    container.querySelector('.pending-user')?.remove();
    assistant?.remove();
  }
  $('emptyState').hidden = container.childElementCount > 0;
  container.hidden = container.childElementCount === 0;
  if (follow) scroller.scrollTop = scroller.scrollHeight;
}

export function renderHistory(messages, pendingReply) {
  const scroller = $('conversation');
  const stickToBottom = scroller.scrollTop + scroller.clientHeight >= scroller.scrollHeight - 64;
  const previousScroll = scroller.scrollTop;
  const entries = document.createDocumentFragment();
  for (const message of messages) entries.append(messageElement(message.role, message.content));
  $('messages').replaceChildren(entries);
  renderPending(pendingReply);
  scroller.scrollTop = stickToBottom ? scroller.scrollHeight : previousScroll;
}
