// 后端每行发送一个 JSON 事件。一次读取可能只有半行，也可能包含多行。
export async function readReply(body, onDelta) {
  const reader = body.getReader();
  const decoder = new TextDecoder();
  let buffer = '';
  try {
    while (true) {
      const {done, value} = await reader.read();
      if (done) throw new Error('回复中断，请重试');
      buffer += decoder.decode(value, {stream: true});
      let newline;
      while ((newline = buffer.indexOf('\n')) !== -1) {
        const line = buffer.slice(0, newline);
        buffer = buffer.slice(newline + 1);
        if (!line) continue;
        const event = JSON.parse(line);
        if (event.type === 'error') throw new Error(event.error || '回复失败');
        if (event.type === 'done' && typeof event.answer === 'string') return event;
        if (event.type === 'delta' && typeof event.text === 'string') onDelta(event);
      }
    }
  } finally {
    reader.releaseLock();
  }
}
