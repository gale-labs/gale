"""Exercise the shipped WorkBuddy module through Gale using only loopback fixtures."""
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
from http.client import HTTPConnection
from http.server import BaseHTTPRequestHandler, HTTPServer

MODEL = "global:deepseek-v4.1-flash"
SOURCE = Path(__file__).resolve().parents[1] / "examples/plugins/workbuddy-provider"


class Upstream(BaseHTTPRequestHandler):
    def reply(self, content, mime="application/json"):
        payload = content.encode()
        self.send_response(200)
        self.send_header("Content-Type", mime)
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        assert "__diag" not in body
        assert self.headers["Authorization"] == "Bearer upstream-test"
        assert body["stream_options"]["include_usage"]
        assert self.path == "/v2/chat/completions" and body["stream"]
        assert body["model"] == MODEL.split(":")[1]
        assert body["messages"][0] == {"role": "system", "content": "fixture"}
        assert "text/event-stream" in self.headers["Accept"]
        for key in ("X-Conversation-ID", "X-Conversation-Request-ID", "X-Conversation-Message-ID", "X-Request-ID"):
            value = self.headers[key]
            assert len(value) == 32 and value not in self.server.ids, key
            self.server.ids.add(value)
        frames = [
            {"choices": [{"delta": {"reasoning_content": "think", "content": "he"}}]},
            {"choices": [{"delta": {"content": "llo", "tool_calls": [
                {"index": 0, "id": "call", "function": {"name": "test", "arguments": "{"}}]}}]},
            {"choices": [{"delta": {"tool_calls": [
                {"index": 0, "function": {"arguments": "}"}}]}, "finish_reason": "tool_calls"}]},
            {"choices": [], "usage": {"completion_tokens": 3}},
        ]
        truncated = body["messages"][-1]["content"] == "truncate"
        data = "".join("data: " + json.dumps(frame) + "\r\n\r\n"
                       for frame in (frames[:1] if truncated else frames))
        self.reply(": heartbeat\r\n\r\n" + data + ("" if truncated else "data: [DONE]\n\n"),
                   "text/event-stream; charset=utf-8")


def check(binary, root, upstream):
    plugin = root / "plugins" / SOURCE.name
    shutil.copytree(SOURCE, plugin)
    manifest = plugin / "gale.json"
    spec = json.loads(manifest.read_text())
    # This HTTP fixture tests the adapter with a synthetic key. OAuth only
    # accepts the declared HTTPS origin, so omit it in the temporary copy.
    assert spec["login"]["mode"] == "poll"
    del spec["login"]
    spec["enabled"] = True
    spec["options"]["system_prompt"] = "fixture"
    manifest.write_text(json.dumps(spec))
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    base = f"http://127.0.0.1:{upstream.server_port}"
    providers = [dict(id=p["id"], base_url=base, api_key="${GALE_TEST_KEY}", models=p["models"],
                      protocol="plugin:js-workbuddy-provider") for p in spec["providers"]]
    routes = [dict(model=p["id"], targets=[dict(provider=p["id"], model=MODEL)]) for p in providers]
    config = root / "config.json"
    config.write_text(json.dumps(dict(server=dict(port=port, api_key="fixture"),
                                      providers=providers, routes=routes)))
    env = {k: v for k, v in os.environ.items() if not k.startswith("GALE_") and not k.lower().endswith("proxy")}
    env.update(GALE_TEST_KEY="upstream-test", GALE_CONFIG=str(config), GALE_STATE_DIR=str(root), HOME=str(root), XDG_CONFIG_HOME=str(root))
    process = subprocess.Popen([binary, "serve", "--port", str(port)], env=env, stdout=subprocess.DEVNULL)

    def post(path, body, expected=200):
        conn = HTTPConnection("127.0.0.1", port, timeout=8)
        conn.request("POST", path, json.dumps(body), {"Authorization": "Bearer fixture",
                                                    "Content-Type": "application/json"})
        response = conn.getresponse()
        data = response.read().decode()
        conn.close()
        assert response.status == expected, (response.status, data)
        return data

    try:
        for _ in range(100):
            try:
                with socket.create_connection(("127.0.0.1", port), timeout=1):
                    break
            except ConnectionRefusedError:
                assert process.poll() is None
                time.sleep(0.05)
        assert MODEL in post("/__gale/probe", {"provider": "workbuddy-ai"})
        path = "/v1/chat/completions"
        body = dict(model="workbuddy-ai", messages=[dict(role="user", content="hello")])
        result = json.loads(post(path, body))
        message = result["choices"][0]["message"]
        assert message["content"] == "hello" and message["reasoning_content"] == "think"
        assert message["tool_calls"][0]["function"] == {"name": "test", "arguments": "{}"}
        assert result["usage"]["completion_tokens"] == 3
        stream = post(path, dict(body, stream=True))
        assert stream.count("[DONE]") == 1 and "reasoning_content" in stream and "completion_tokens" in stream
        body["messages"][0]["content"] = "truncate"
        assert "all_relays_failed" in post(path, body, 503)
        print("PASS: configured models, direct SSE, buffered tools and usage, truncated response")
    finally:
        process.terminate()
        process.wait(timeout=10)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp, HTTPServer(("127.0.0.1", 0), Upstream) as server:
        server.ids = set()
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            check(sys.argv[1], Path(tmp), server)
        finally:
            server.shutdown()
