#!/usr/bin/env python3
"""Exercise protocol configuration, key reuse and model discovery validation."""
import argparse
import http.client
import json
import os
import socket
import subprocess
import tempfile
import time
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument("--server", default="./build-qt/ai_http_server")
parser.add_argument("--port", type=int, default=18083)
args = parser.parse_args()

def request(method, path, body=None, cookie=None):
    connection = http.client.HTTPConnection("127.0.0.1", args.port, timeout=20)
    headers = {}
    if body is not None:
        body = json.dumps(body).encode()
        headers["Content-Type"] = "application/json"
    if cookie:
        headers["Cookie"] = cookie
    try:
        connection.request(method, path, body, headers)
        response = connection.getresponse()
        return response.status, json.loads(response.read()), response.getheader("Set-Cookie")
    finally:
        connection.close()

with socket.socket() as probe:
    probe.bind(("127.0.0.1", args.port))
with tempfile.TemporaryDirectory(prefix="ai-model-api-") as directory:
    env = os.environ.copy()
    env.update(AI_HTTP_PORT=str(args.port), AI_MODE="deepseek", AI_USER_STORE="memory",
               AI_CHAT_STORE="memory", AI_MQ_ENABLED="0", AI_CHAT_ASYNC="0",
               AI_MODEL_CONFIG_DIR=directory)
    process = subprocess.Popen([args.server], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        for attempt in range(100):
            if process.poll() is not None:
                raise RuntimeError("server failed to start")
            try:
                if request("GET", "/health")[0] == 200:
                    break
            except OSError:
                time.sleep(.05)
        else:
            raise RuntimeError("server not ready")
        assert request("POST", "/model/models", {})[0] == 401
        credentials = {"username": "modelapitest", "password": "test-password-2026"}
        assert request("POST", "/register", credentials)[0] == 201
        status, _, cookie = request("POST", "/login", credentials)
        assert status == 200 and cookie
        cookie = cookie.split(";")[0]
        assert request("GET", "/model/settings", cookie=cookie)[1] == {
            "mode": "mock", "source": "default", "model": "",
        }
        status, session, _ = request("POST", "/chat/sessions", {}, cookie)
        assert status == 200
        question = {"sessionId": session["sessionId"], "question": "hello"}
        status, answer, _ = request("POST", "/chat/send", question, cookie)
        assert status == 200 and answer["answer"].startswith("[模拟AI]")
        secret = "fixture-secret-never-return"
        connection = {"baseUrl": "https://api.example.com/v1", "model": "fixture-model", "apiKey": secret}
        assert request("POST", "/model/custom", connection, cookie)[0] == 200
        assert request("GET", "/model/settings", cookie=cookie)[1] == {
            "mode": "custom", "source": "user", "model": "fixture-model",
        }
        status, config, _ = request("GET", "/model/custom", cookie=cookie)
        assert status == 200 and config["protocol"] == "openai_chat_completions"
        assert "apiKey" not in config and secret not in json.dumps(config)
        changed = dict(connection, protocol="anthropic_messages", apiKey="")
        assert request("POST", "/model/custom", changed, cookie)[0] == 400
        changed["apiKey"] = secret
        assert request("POST", "/model/custom", changed, cookie)[0] == 200
        changed.update(apiKey="", model="another-model")
        assert request("POST", "/model/custom", changed, cookie)[0] == 200
        assert request("GET", "/model/custom", cookie=cookie)[1]["protocol"] == "anthropic_messages"
        assert request("GET", "/model/settings", cookie=cookie)[1]["model"] == "another-model"
        path = Path(directory) / "user-modelapitest.json"
        original = path.read_text()
        assert secret not in original
        modified = json.loads(original)
        modified["protocol"] = "openai_chat_completions"
        path.write_text(json.dumps(modified))
        assert request("GET", "/model/custom", cookie=cookie)[0] == 503
        assert request("POST", "/chat/send", question, cookie)[0] == 503
        path.write_text(original)
        assert request("GET", "/model/custom", cookie=cookie)[0] == 200
        for invalid in [
            {"baseUrl": "https://127.0.0.1/v1", "apiKey": secret},
            {"baseUrl": "http://api.example.com/v1", "apiKey": secret},
            {"baseUrl": connection["baseUrl"], "apiKey": secret, "protocol": "unknown"},
            {"baseUrl": connection["baseUrl"], "apiKey": "invalid\r\nheader"},
            {"baseUrl": "https://other.example.com/v1", "apiKey": "", "protocol": "anthropic_messages"},
        ]:
            assert request("POST", "/model/models", invalid, cookie)[0] == 400, invalid
        status, result, _ = request("POST", "/model/models",
            {"baseUrl": "https://localhost.localdomain/v1", "apiKey": secret}, cookie)
        assert status == 502 and secret not in json.dumps(result)
        assert request("GET", "/health")[0] == 200
        unreachable = dict(connection, baseUrl="https://localhost.localdomain/v1")
        assert request("POST", "/model/custom", unreachable, cookie)[0] == 200
        assert request("POST", "/chat/send", question, cookie)[0] == 502
        assert request("POST", "/model/custom/clear", {}, cookie)[0] == 200
        assert not request("GET", "/model/custom", cookie=cookie)[1]["configured"]
        assert request("GET", "/model/settings", cookie=cookie)[1]["mode"] == "mock"
        status, answer, _ = request("POST", "/chat/send", question, cookie)
        assert status == 200 and answer["answer"].startswith("[模拟AI]")
        print("PASS: automatic model selection, mock fallback, key protection and model discovery validation")
    finally:
        process.terminate()
        process.wait(timeout=10)
