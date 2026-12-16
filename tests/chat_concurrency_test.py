#!/usr/bin/env python3
"""验证并发发送同一会话时的历史完整性；使用隔离的内存存储和模拟模型。"""
import argparse
import concurrent.futures
from functools import partial
import chat_api
import os
import socket
import subprocess
import tempfile
import time

parser = argparse.ArgumentParser()
parser.add_argument('--server', default='./build/ai_http_server')
parser.add_argument('--port', type=int, default=8080)
args = parser.parse_args()
model_directory = tempfile.TemporaryDirectory(prefix='ai-chat-concurrency-')
env = os.environ.copy()
env.update(AI_HTTP_PORT=str(args.port), AI_USER_STORE='memory', AI_CHAT_STORE='memory',
           AI_MODEL_CONFIG_DIR=model_directory.name,
           AI_MQ_ENABLED='0', AI_CHAT_ASYNC='0', AI_HTTP_WORKERS='16', AI_HTTP_QUEUE_LIMIT='128')
for key in ('MCP_SERVER_URL', 'DASHSCOPE_API_KEY', 'BAILIAN_RAG_URL', 'BAILIAN_RAG_INDEX_ID'):
    env.pop(key, None)

request = partial(chat_api.request, args.port)

with socket.socket() as probe:
    probe.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    probe.bind(('127.0.0.1', args.port))
process = subprocess.Popen([args.server], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
try:
    for _ in range(100):
        if process.poll() is not None:
            raise RuntimeError('服务器启动失败，请确认服务器监听端口与 --port 一致')
        try:
            with socket.create_connection(('127.0.0.1', args.port), timeout=.2):
                break
        except OSError:
            time.sleep(.05)
    else:
        raise RuntimeError('服务器未就绪')
    credentials = {'username': 'concurrencytest', 'password': 'password1234'}
    assert request('POST', '/register', credentials)[0] == 201
    status, _, cookie = request('POST', '/login', credentials)
    assert status == 200 and cookie
    cookie = cookie.split(';')[0]
    status, session, _ = request('POST', '/chat/sessions', {}, cookie)
    assert status == 200
    sid = session['sessionId']
    assert session['title'] == '新对话'
    def send(i):
        status, event, _ = request('POST', '/chat/stream', {'sessionId': sid, 'question': 'question-%02d' % i}, cookie)
        assert status == 200 and event['type'] == 'done'
        return event['sessionId']
    with concurrent.futures.ThreadPoolExecutor(max_workers=16) as pool:
        results = list(pool.map(send, range(40)))
    assert results == [sid] * 40
    path = f'/chat/sessions/{sid}/history'
    status, result, _ = request('GET', path + '?limit=100', cookie='theme=dark; ' + cookie)
    assert status == 200 and not result['hasMore']
    messages = result['messages']
    assert len(messages) == 80, '并发发送后消息数量不正确'
    status, listed, _ = request('GET', '/chat/sessions', cookie=cookie)
    assert status == 200 and not listed['hasMore']
    assert listed['sessions'] == [{'id': sid, 'title': messages[0]['content']}]
    questions = set()
    for i in range(0, len(messages), 2):
        question, answer = messages[i:i+2]
        assert question['role'] == 'user' and answer['role'] == 'assistant'
        assert question['content'] in answer['content'], '回答和问题不匹配'
        questions.add(question['content'])
    assert questions == {'question-%02d' % i for i in range(40)}, '问题重复或丢失'
    def get_history(query):
        status, page, _ = request('GET', path + '?' + query, cookie=cookie)
        assert status == 200, page
        return page

    latest = get_history('limit=20')
    assert latest['firstId'] == 61 and latest['messages'] == messages[-20:] and latest['hasMore']
    assert get_history('page=2&limit=20')['messages'] == messages[-40:-20]
    assert get_history('beforeId=61&limit=20')['messages'] == messages[-40:-20]
    assert get_history('afterId=0&limit=1')['messages'] == messages[:1]
    assert get_history('page=500&limit=1')['messages'] == []
    cursor = f"afterId={latest['lastId']}&checkpoint={latest['checkpoint']}"
    unchanged = get_history(cursor)
    assert unchanged['messages'] == [] and not unchanged['reset']
    send(40)
    more = get_history(cursor + '&limit=1')
    assert more['hasMore'] and more['messages'] == [{'role': 'user', 'content': 'question-40'}]
    assert len(get_history(cursor)['messages']) == 2
    for query in ['page=0', 'limit=-1', 'limit=101', 'limit=', 'limit=1&limit=2',
                  'limit=10x', 'page=99999999999999999999', 'beforeId=0', 'afterId=3&page=2',
                  'beforeId=2&afterId=3', 'afterId=2&checkpoint=bad']:
        assert request('GET', path + '?' + query, cookie=cookie)[0] == 400, query

    for _ in range(11):
        newest = request('POST', '/chat/sessions', {}, cookie)[1]['sessionId']
    assert request('GET', '/chat/sessions?limit=1&sort=desc', cookie=cookie)[1]['sessions'][0]['id'] == newest
    assert request('GET', '/chat/sessions?page=10&limit=1', cookie=cookie)[1]['sessions'][0]['id'] == '10'
    assert request('GET', '/chat/sessions?keyword=question%2D', cookie=cookie)[1] == listed
    assert request('GET', '/chat/sessions?sort=bad', cookie=cookie)[0] == 400
    other = {'username': 'otheruser', 'password': 'password1234'}
    assert request('POST', '/register', other)[0] == 201
    another = request('POST', '/login', other)[2].split(';')[0]
    assert request('GET', '/chat/sessions', cookie=another)[1]['sessions'] == []
    for method, target in [('GET', path), ('DELETE', path), ('DELETE', f'/chat/sessions/{sid}')]:
        assert request(method, target, cookie=another)[0] == 404
    assert request('DELETE', path, cookie=cookie)[0] == 200
    assert get_history(cursor)['reset'] and not get_history('limit=1')['messages']
    send(41)
    old = get_history('limit=2')
    assert request('DELETE', path, cookie=cookie)[0] == 200
    send(42)
    replaced = get_history('afterId=2&checkpoint=' + old['checkpoint'])
    assert replaced['reset'] and replaced['messages'][0]['content'] == 'question-42'
    assert request('DELETE', f'/chat/sessions/{sid}', cookie=cookie)[0] == 200
    assert request('GET', path, cookie=cookie)[0] == 404
    for removed in ('send', 'history', 'clear', 'delete'):
        assert request('POST', '/chat/' + removed, {'sessionId': newest}, cookie)[0] == 404
    print('40 个并发请求，同一会话 80 条消息顺序正确且无丢失：PASS', flush=True)
finally:
    if process.poll() is None:
        process.terminate()
        process.wait(timeout=10)
