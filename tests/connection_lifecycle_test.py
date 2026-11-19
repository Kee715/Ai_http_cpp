#!/usr/bin/env python3
"""连接生命周期回归测试：需给定空闲端口和对应监听该端口的服务器可执行文件。"""
import argparse
import http.client
import os
import resource
import socket
import subprocess
import time
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument('--server', default='./build/ai_http_server')
parser.add_argument('--port', type=int, default=8080)
args = parser.parse_args()
env = os.environ.copy()
env.update(AI_MODE='mock', AI_USER_STORE='memory', AI_CHAT_STORE='memory',
           AI_MQ_ENABLED='0', AI_CHAT_ASYNC='0')
for name in ('MCP_SERVER_URL', 'DASHSCOPE_API_KEY', 'BAILIAN_RAG_URL', 'BAILIAN_RAG_INDEX_ID'):
    env.pop(name, None)

def set_limit():
    # 用较低的上限让描述符泄漏在少量请求内暴露。
    resource.setrlimit(resource.RLIMIT_NOFILE, (128, 128))

def connect():
    return socket.create_connection(('127.0.0.1', args.port), timeout=5)

def read_all(sock):
    data = b''
    while True:
        part = sock.recv(65536)
        if not part:
            return data
        data += part

def fd_count():
    return len(list(Path('/proc', str(process.pid), 'fd').iterdir()))

# 已有服务时不碰它，要求调用者选择空闲端口。
probe = socket.socket()
try:
    probe.bind(('127.0.0.1', args.port))
finally:
    probe.close()
process = subprocess.Popen([args.server], env=env, stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL, preexec_fn=set_limit)
try:
    for _ in range(100):
        if process.poll() is not None:
            raise RuntimeError('服务器启动失败')
        try:
            ready = connect()
            ready.close()
            break
        except OSError:
            time.sleep(.05)
    else:
        raise RuntimeError('服务器未就绪')
    time.sleep(.1)
    baseline = fd_count()
    for _ in range(625):
        conn = http.client.HTTPConnection('127.0.0.1', args.port, timeout=5)
        try:
            conn.request('GET', '/health')
            response = conn.getresponse()
            assert response.status == 200
            response.read()
        finally:
            conn.close()
    time.sleep(.2)
    assert fd_count() <= baseline + 5, '短连接 socket 没有回收'
    print('625 次短连接后描述符稳定：PASS', flush=True)

    conn = connect()
    conn.sendall(b'GET /health HTTP/1.1\r\nHost: localhost\r\n\r\n'
                 b'GET /health HTTP/1.1\r\nHost: localhost\r\n\r\n')
    conn.shutdown(socket.SHUT_WR)
    result = read_all(conn)
    conn.close()
    assert result.count(b'HTTP/1.1 ') == 1 and b'200 OK' in result
    print('管线化数据只处理一个请求，客户端半关闭可收到响应：PASS', flush=True)

    conn = connect()
    conn.sendall(b'BAD\r\n\r\n')
    conn.shutdown(socket.SHUT_WR)
    assert b'400 Bad Request' in read_all(conn)
    conn.close()
    time.sleep(.2)
    baseline = fd_count()
    conn = connect()
    conn.sendall(b'GET /health HTTP/1.1\r\nHost: localhost\r\n\r\n')
    assert b'200 OK' in read_all(conn)
    during = fd_count()
    assert during > baseline
    # 客户端保留 socket 不关闭，验证服务端超时清理。
    time.sleep(11)
    assert fd_count() <= baseline, '不关闭的客户端未被回收'
    conn.close()
    print('错误响应与不主动关闭的客户端能回收：PASS', flush=True)
finally:
    if process.poll() is None:
        process.terminate()
        process.wait(timeout=10)
