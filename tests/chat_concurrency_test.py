#!/usr/bin/env python3
"""验证并发发送同一会话时的历史完整性；使用隔离的内存存储和模拟模型。"""
import argparse
import concurrent.futures
import http.client
import json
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
env.update(AI_USER_STORE='memory', AI_CHAT_STORE='memory',
           AI_MODEL_CONFIG_DIR=model_directory.name,
           AI_MQ_ENABLED='0', AI_CHAT_ASYNC='0', AI_HTTP_WORKERS='16', AI_HTTP_QUEUE_LIMIT='128')
for key in ('MCP_SERVER_URL', 'DASHSCOPE_API_KEY', 'BAILIAN_RAG_URL', 'BAILIAN_RAG_INDEX_ID'):
    env.pop(key, None)

def request(method, path, body=None, cookie=None):
    conn = http.client.HTTPConnection('127.0.0.1', args.port, timeout=20)
    headers = {}
    if body is not None:
        body = json.dumps(body).encode()
        headers['Content-Type'] = 'application/json'
    if cookie:
        headers['Cookie'] = cookie
    try:
        conn.request(method, path, body, headers)
        response = conn.getresponse()
        return response.status, json.loads(response.read()), response.getheader('Set-Cookie')
    finally:
        conn.close()

# 不连接也不终止已有服务，测试前要求端口空闲。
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
        return request('POST', '/chat/send', {'sessionId': sid, 'question': 'question-%02d' % i}, cookie)[0]
    with concurrent.futures.ThreadPoolExecutor(max_workers=16) as pool:
        results = list(pool.map(send, range(40)))
    assert all(status == 200 for status in results), results
    status, result, _ = request('POST', '/chat/history', {'sessionId': sid}, cookie)
    assert status == 200
    messages = result['messages']
    assert len(messages) == 80, '并发发送后消息数量不正确'
    status, history, _ = request('GET', f'/chat/sessions/{sid}/history', cookie='theme=dark; ' + cookie)
    assert status == 200 and history == result, '路径参数与请求体查询出的历史不一致'
    status, listed, _ = request('GET', '/chat/sessions', cookie=cookie)
    assert status == 200 and listed['sessionIds'] == [sid]
    assert listed['sessions'] == [{'id': sid, 'title': messages[0]['content']}]
    questions = set()
    for i in range(0, len(messages), 2):
        question, answer = messages[i:i+2]
        assert question['role'] == 'user' and answer['role'] == 'assistant'
        assert question['content'] in answer['content'], '回答和问题不匹配'
        questions.add(question['content'])
    assert questions == {'question-%02d' % i for i in range(40)}, '问题重复或丢失'
    print('40 个并发请求，同一会话 80 条消息顺序正确且无丢失：PASS', flush=True)
finally:
    if process.poll() is None:
        process.terminate()
        process.wait(timeout=10)
