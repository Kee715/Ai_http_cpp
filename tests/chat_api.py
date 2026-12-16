"""Small HTTP client for the real server; verify NDJSON framing before returning its terminal event."""
import http.client
import json


def request(port, method, path, body=None, cookie=None):
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=20)
    headers = {}
    if body is not None:
        body = json.dumps(body).encode()
        headers["Content-Type"] = "application/json"
    if cookie:
        headers["Cookie"] = cookie
    try:
        conn.request(method, path, body, headers)
        response = conn.getresponse()
        if path == "/chat/stream" and response.status == 200:
            assert response.getheader("Content-Type").startswith("application/x-ndjson")
            assert response.getheader("Transfer-Encoding") == "chunked"
            events = [json.loads(line) for line in response]
            assert events and events[-1]["type"] in ("done", "error")
            assert all(item["type"] == "delta" for item in events[:-1])
            data = events[-1]
            if data["type"] == "done":
                assert len(events) > 1
                assert "".join(item["text"] for item in events[:-1]) == data["answer"]
        else:
            data = json.loads(response.read())
        return response.status, data, response.getheader("Set-Cookie")
    finally:
        conn.close()
