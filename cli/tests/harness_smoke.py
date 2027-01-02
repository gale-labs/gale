#!/usr/bin/env python3
"""Verify persistent harness merging against isolated user configuration."""
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import tomllib


def main():
    gale = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory() as scratch:
        # The CLI returns canonical paths, and macOS may give tempfile a /var alias.
        root = Path(scratch).resolve()
        config = root / "gale.json"
        config.write_text(json.dumps({"server": {"host": "127.0.0.1", "port": 8765,
                                                "api_key": "${GALE_API_KEY}"}}))
        before = config.read_bytes()
        env = dict(os.environ, GALE_API_KEY="must-not-be-written",
                   HOME=str(root), USERPROFILE=str(root),
                   XDG_CONFIG_HOME=str(root / "xdg"), PI_CODING_AGENT_DIR=str(root / "pi"),
                   CODEX_HOME=str(root / "codex"), CLAUDE_CONFIG_DIR=str(root / "claude"))
        env.pop("OPENCODE_CONFIG", None)
        catalog = root / "models-dev.json"
        env["GALE_MODELS_DEV_FILE"] = str(catalog)

        def run(client, model="deepseek-flash", extra=(), expected=0):
            selection = ("--model", model) if model is not None else ()
            result = subprocess.run([str(gale), "--config", str(config), "--json", "harness", client,
                                     *selection, *extra], env=env, capture_output=True,
                                    text=True, encoding="utf-8", check=False)
            if expected is None:
                assert result.returncode != 0, (result.stdout, result.stderr)
            else:
                assert result.returncode == expected, (result.stdout, result.stderr)
            assert "must-not-be-written" not in result.stdout + result.stderr
            return json.loads(result.stdout) if expected == 0 else result

        fixtures = {
            "pi": (root / "pi" / "models.json",
                   '{"providers":{"existing":{"baseUrl":"https://example.test"},'
                   '"gale":{"models":[{"id":"earlier","name":"Earlier"}]}}}'),
            "codex": (root / "codex" / "config.toml",
                      '# Keep this in the backup\nmodel = "old"\n'
                      '[model_providers.other]\nbase_url = "https://example.test"\n'
                      '[projects."/tmp/p"]\ntrust_level = "trusted"\n'),
            "claude": (root / "claude" / "settings.json",
                       '{"env":{"EXISTING":"keep","ANTHROPIC_AUTH_TOKEN":"sk-existing-secret"},'
                       '"permissions":{"deny":["Bash"]}}'),
            "opencode": (root / "xdg" / "opencode" / "opencode.jsonc",
                         '{// original comment\n"model":"other/original","providers":'
                         '{"other":{"name":"Other"}},}'),
        }
        for client, (path, existing) in fixtures.items():
            path.parent.mkdir(parents=True)
            path.write_text(existing, encoding="utf-8")
            dry = run(client, extra=("--dry-run",))
            assert dry["would_change"] and not dry["changed"] and path.read_text() == existing
            assert dry.get("settings") and isinstance(dry["settings"], list), dry
            settings_blob = json.dumps(dry["settings"])
            assert "must-not-be-written" not in settings_blob
            assert "sk-existing-secret" not in settings_blob
            result = run(client)
            assert Path(result["file"]) == path and result["changed"], (client, path, result)
            assert Path(result["backup"]).read_text() == existing
            contents = path.read_text()
            assert "must-not-be-written" not in contents
            if client == "pi":
                doc = json.loads(contents)
                assert "existing" in doc["providers"]
                provider = doc["providers"]["gale"]
                assert provider["baseUrl"] == "http://127.0.0.1:8765/v1"
                assert provider["apiKey"] == "$GALE_API_KEY"
                assert [item["id"] for item in provider["models"]] == ["earlier", "deepseek-flash"]
                run(client, model="second-model")
                models = json.loads(path.read_text())["providers"]["gale"]["models"]
                assert [entry["id"] for entry in models] == ["earlier", "deepseek-flash", "second-model"]
            elif client == "codex":
                doc = tomllib.loads(contents)
                assert doc["model"] == "deepseek-flash" and doc["model_provider"] == "gale"
                assert doc["projects"]["/tmp/p"]["trust_level"] == "trusted"
                assert "other" in doc["model_providers"]
                provider = doc["model_providers"]["gale"]
                assert provider["wire_api"] == "responses" and provider["env_key"] == "GALE_API_KEY"
            elif client == "claude":
                doc = json.loads(contents)
                assert doc["permissions"]["deny"] == ["Bash"] and doc["env"]["EXISTING"] == "keep"
                assert doc["env"]["ANTHROPIC_BASE_URL"] == "http://127.0.0.1:8765"
                assert doc["env"]["ANTHROPIC_MODEL"] == "deepseek-flash"
                assert doc["env"]["ANTHROPIC_AUTH_TOKEN"] == "sk-existing-secret"
            else:
                doc = json.loads(contents)
                assert doc["model"] == "other/original" and "other" in doc["providers"]
                provider = doc["providers"]["gale"]
                assert provider["env"] == ["GALE_API_KEY"]
                assert provider["settings"]["baseURL"] == "http://127.0.0.1:8765/v1"
                assert "deepseek-flash" in provider["models"]
            again = run(client)
            assert not again["changed"] and not again["backup"], again

        # With an explicit offline override a missing file fails closed. A
        # normal import, including all the cases above, never needs a catalog.
        enriched = root / "enriched.json"
        flags = ("--models-dev", "--file", str(enriched))
        run("pi", extra=flags, expected=3)
        assert not enriched.exists()
        run("pi", None, ("--restore", *flags), expected=None)
        for client in ("claude", "codex"):
            run(client, extra=flags, expected=None)
        catalog.write_text(json.dumps({"openai": {"models": {"gpt-4o": {
            "name": "GPT-4o", "limit": {"context": 128000, "output": 16384},
            "modalities": {"input": ["text", "image", "pdf"], "output": ["text"]},
            "reasoning": False, "tool_call": True,
            "cost": {"input": 2.5, "output": 10, "cache_read": 1.25},
            "headers": {"Authorization": "must-not-be-written"}}}}}))
        for fmt in ("pi", "opencode", "legacy"):
            client = "pi" if fmt == "pi" else "opencode"
            path = root / (fmt + "-catalog.json")
            plain = ("--file", str(path)) + (("--legacy",) if fmt == "legacy" else ())
            run(client, "gpt-4o", plain)  # upgrade a previous Gale default
            original = path.read_bytes()
            opts = (*plain, "--models-dev")
            preview = run(client, "gpt-4o", (*opts, "--dry-run"))
            assert preview["models_dev_matches"] == 1 and preview["would_change"]
            assert "128000" in str(preview["settings"]) and path.read_bytes() == original
            saved = run(client, "gpt-4o", opts)
            assert Path(saved["backup"]).read_bytes() == original
            assert "must-not-be-written" not in path.read_text()
            doc = json.loads(path.read_text())
            models = doc["provider" if fmt == "legacy" else "providers"]["gale"]["models"]
            model = models[0] if client == "pi" else models["gpt-4o"]
            assert model["name"] == "GPT-4o" and model["cost"]["input"] == 2.5
            if fmt == "pi":
                assert model["contextWindow"] == 128000 and model["maxTokens"] == 16384
                assert model["input"] == ["text", "image"] and model["cost"]["cacheRead"] == 1.25
            elif fmt == "legacy":
                assert model["tool_call"] and not model["reasoning"] and model["cost"]["cache_read"] == 1.25
            else:
                assert model["limit"]["output"] == 16384 and model["cost"]["cache"]["read"] == 1.25
                assert model["capabilities"]["tools"] and model["capabilities"]["reasoning"] == {"supported": False}
            assert not run(client, "gpt-4o", opts)["changed"]
            model["name"] = "Custom"
            model["cost"] = {"input": 0}
            path.write_text(json.dumps(doc))
            again = run(client, "gpt-4o", opts)
            assert "Custom" not in str(again["settings"])
            assert '"Custom"' in path.read_text() and '"input": 0' in path.read_text() and '"output": 10' in path.read_text()
            assert run(client, "unlisted", opts)["models_dev_matches"] == 0

        legacy = root / "legacy.json"
        run("opencode", extra=("--file", str(legacy), "--legacy"))
        assert json.loads(legacy.read_text())["provider"]["gale"]["options"]["apiKey"] == "{env:GALE_API_KEY}"
        invalid = root / "invalid.json"
        invalid.write_text('{"providers":[]}')
        run("pi", extra=("--file", str(invalid)), expected=3)
        assert invalid.read_text() == '{"providers":[]}'
        malformed_jsonc = root / "malformed.jsonc"
        malformed_jsonc.write_text('{"providers":{},"bad":[,]}')
        run("opencode", extra=("--file", str(malformed_jsonc)), expected=3)
        assert malformed_jsonc.read_text() == '{"providers":{},"bad":[,]}'
        run("pi", extra=("--file", str(config)), expected=3)
        assert config.read_bytes() == before

        # Existing comments are not a reason to rewrite a configured Codex file.
        codex = fixtures["codex"][0]
        commented = "# retained\n" + codex.read_text()
        codex.write_text(commented)
        assert not run("codex")["changed"] and codex.read_text() == commented

        batch = ("--all-models",)
        run("pi", model=None, extra=batch, expected=3)  # no routes yet
        config.write_text(json.dumps({**json.loads(before),
            "providers": [{"id": "mock", "base_url": "http://127.0.0.1:8767/v1",
                           "models": ["private-upstream-id"]}],
            "routes": [{"model": name, "enabled": name != "disabled",
                        "targets": [{"provider": "mock", "model": "private-upstream-id"}]}
                       for name in ("z/new", "disabled", "deepseek-flash", "wild-*")]}))
        run("pi", extra=batch, expected=None)  # mutually exclusive with --model
        run("opencode", model=None, expected=None)
        for client in ("claude", "codex"):
            run(client, model=None, extra=batch, expected=None)
        for client, path in (("pi", fixtures["pi"][0]), ("opencode", fixtures["opencode"][0]),
                             ("opencode", legacy)):
            original = path.read_bytes()
            backups = set(path.parent.glob(path.name + ".gale-backup-*"))
            flags = (*batch, "--file", str(path))
            dry = run(client, model=None, extra=(*flags, "--dry-run"))
            assert dry["models"] == ["deepseek-flash", "z/new"] and dry["would_change"], dry
            assert path.read_bytes() == original and not dry["changed"]
            saved = run(client, model=None, extra=flags)
            assert saved["settings"] == dry["settings"] and saved["changed"]
            assert Path(saved["backup"]).read_bytes() == original
            doc = json.loads(path.read_text())
            models = doc["provider" if path == legacy else "providers"]["gale"]["models"]
            if client == "pi":
                assert [m["id"] for m in models] == ["earlier", "deepseek-flash", "second-model", "z/new"]
            else:
                assert set(models) == set(dry["models"])
            assert not run(client, model=None, extra=flags)["changed"]
            assert set(path.parent.glob(path.name + ".gale-backup-*")) - backups == {Path(saved["backup"])}

        # Recovery must work with no running gateway, even if its config is unreadable.
        config.write_text("not JSON")
        for client, (path, _) in fixtures.items():
            configured = path.read_bytes()
            snapshots = set(path.parent.glob(path.name + ".gale-backup-*"))
            preview = run(client, None, ("--restore", "--dry-run"))
            source = Path(preview["restore_source"])
            assert source in snapshots and not preview["changed"] and not preview["settings"]
            assert path.read_bytes() == configured and "sk-existing-secret" not in json.dumps(preview)
            restored = run(client, None, ("--restore",))
            assert restored["changed"] and source.read_bytes() == path.read_bytes()
            undo = Path(restored["backup"])
            assert undo.read_bytes() == configured and undo not in snapshots
            same = run(client, None, ("--restore", "--from", str(source)))
            assert not same["changed"] and not same["backup"]
            run(client, None, ("--restore", "--from", str(undo)))
            assert path.read_bytes() == configured
        run("pi", None, ("--restore", "--from", str(undo)), expected=3)
        run("pi", None, ("--restore", "--file", str(config)), expected=3)
        run("pi", None, ("--restore", "--file", str(root / "missing.json")), expected=3)
        run("pi", extra=("--restore",), expected=None)
        run("pi", extra=("--from", str(undo)), expected=None)
        assert config.read_text() == "not JSON"

        seen_paths = []
        seen_bodies = []

        class MockRelay(BaseHTTPRequestHandler):
            def do_POST(self):
                length = int(self.headers.get("Content-Length", "0"))
                raw = self.rfile.read(length).decode("utf-8")
                seen_paths.append(self.path)
                seen_bodies.append(json.loads(raw))
                if ":generateContent" in self.path:
                    resp = {"candidates": [{"content": {"role": "model", "parts": [{"text": "gemini-ok"}]}, "finishReason": "STOP"}],
                            "usageMetadata": {"promptTokenCount": 5, "candidatesTokenCount": 2, "totalTokenCount": 7}}
                elif self.path.endswith("/v1/messages"):
                    resp = {"id": "msg_1", "type": "message", "role": "assistant", "model": "claude-sonnet-4-6",
                            "content": [{"type": "text", "text": "anthropic-ok"}], "stop_reason": "end_turn",
                            "usage": {"input_tokens": 6, "output_tokens": 3}}
                else:
                    resp = {"id": "chatcmpl-1", "object": "chat.completion", "model": "gpt-4o",
                            "choices": [{"index": 0, "message": {"role": "assistant", "content": "chat-ok"}, "finish_reason": "stop"}],
                            "usage": {"prompt_tokens": 4, "completion_tokens": 2, "total_tokens": 6}}
                encoded = json.dumps(resp).encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(encoded)))
                self.end_headers()
                self.wfile.write(encoded)

            def log_message(self, *_args):
                pass

        relay = HTTPServer(("127.0.0.1", 0), MockRelay)
        thread = threading.Thread(target=relay.serve_forever, daemon=True)
        thread.start()
        try:
            relay_url = f"http://127.0.0.1:{relay.server_port}/v1"
            replay_cfg = root / "replay-gale.json"
            replay_cfg.write_text(json.dumps({
                "server": {"host": "127.0.0.1", "port": 8766},
                "providers": [
                    {"id": "openai-stub", "base_url": relay_url, "protocol": "openai", "models": ["gpt-4o"]},
                    {"id": "anthropic-stub", "base_url": relay_url, "protocol": "anthropic", "models": ["claude-sonnet-4-6"]},
                    {"id": "gemini-stub", "base_url": relay_url, "protocol": "gemini", "models": ["gemini-2.5-flash"]},
                ],
                "routes": [],
            }))
            anthropic_req = root / "anthropic.json"
            anthropic_req.write_text(json.dumps({"model": "claude-sonnet-4-6", "max_tokens": 64,
                                                 "system": "Be terse", "messages": [{"role": "user", "content": "hi"}]}))
            out = subprocess.run([str(gale), "--config", str(replay_cfg), "replay", "--file", str(anthropic_req),
                                  "--provider", "openai-stub", "--show", "--json"],
                                 env=env, capture_output=True, text=True, encoding="utf-8", check=True)
            parsed = json.loads(out.stdout)
            assert parsed["protocol"] == "anthropic" and parsed["status"] == 200
            assert json.loads(parsed["body"])["type"] == "message"
            assert seen_paths[-1].endswith("/chat/completions") and seen_bodies[-1]["messages"][0]["role"] == "system"

            # OpenAI Chat payload carrying `max_tokens` (without `system`) must still auto-detect as `chat`.
            chat_with_max = root / "chat-max.json"
            chat_with_max.write_text(json.dumps({"model": "gpt-4o", "max_tokens": 32,
                                                 "messages": [{"role": "user", "content": "hi"}]}))
            out_chat = subprocess.run([str(gale), "--config", str(replay_cfg), "replay", "--file", str(chat_with_max),
                                       "--provider", "openai-stub", "--show", "--json"],
                                      env=env, capture_output=True, text=True, encoding="utf-8", check=True)
            assert json.loads(out_chat.stdout)["protocol"] == "chat"

            gemini_req = root / "gemini.json"
            gemini_req.write_text(json.dumps({"contents": [{"role": "user", "parts": [{"text": "ping"}]}]}))
            out_gem = subprocess.run([str(gale), "--config", str(replay_cfg), "replay", "--file", str(gemini_req),
                                      "--provider", "gemini-stub", "--model", "gemini-2.5-flash", "--show", "--json"],
                                     env=env, capture_output=True, text=True, encoding="utf-8", check=True)
            parsed_gem = json.loads(out_gem.stdout)
            assert parsed_gem["protocol"] == "gemini" and parsed_gem["status"] == 200
            assert seen_paths[-1].endswith("/v1beta/models/gemini-2.5-flash:generateContent")
            assert "model" not in seen_bodies[-1]
        finally:
            relay.shutdown()
            relay.server_close()

    print("PASS: Pi, Codex, Claude Code, OpenCode merge, offline restore, undo and multi-protocol replay")


if __name__ == "__main__":
    main()
