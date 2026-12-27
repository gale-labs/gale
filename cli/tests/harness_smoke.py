#!/usr/bin/env python3
"""Verify persistent harness merging against isolated user configuration."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import tomllib


def main():
    gale = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        config = root / "gale.json"
        config.write_text(json.dumps({"server": {"host": "127.0.0.1", "port": 8765,
                                                "api_key": "${GALE_API_KEY}"}}))
        before = config.read_bytes()
        env = dict(os.environ, GALE_API_KEY="must-not-be-written",
                   HOME=str(root), USERPROFILE=str(root),
                   XDG_CONFIG_HOME=str(root / "xdg"), PI_CODING_AGENT_DIR=str(root / "pi"),
                   CODEX_HOME=str(root / "codex"), CLAUDE_CONFIG_DIR=str(root / "claude"))
        env.pop("OPENCODE_CONFIG", None)

        def run(client, model="deepseek-flash", extra=(), expected=0):
            result = subprocess.run([str(gale), "--config", str(config), "--json", "harness", client,
                                     "--model", model, *extra], env=env, capture_output=True,
                                    text=True, check=False)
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
                       '{"env":{"EXISTING":"keep"},"permissions":{"deny":["Bash"]}}'),
            "opencode": (root / "xdg" / "opencode" / "opencode.jsonc",
                         '{// original comment\n"model":"other/original","providers":'
                         '{"other":{"name":"Other"}},}'),
        }
        for client, (path, existing) in fixtures.items():
            path.parent.mkdir(parents=True)
            path.write_text(existing, encoding="utf-8")
            dry = run(client, extra=("--dry-run",))
            assert dry["would_change"] and not dry["changed"] and path.read_text() == existing
            result = run(client)
            assert Path(result["file"]) == path and result["changed"]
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
                assert "ANTHROPIC_AUTH_TOKEN" not in doc["env"]
            else:
                doc = json.loads(contents)
                assert doc["model"] == "other/original" and "other" in doc["providers"]
                provider = doc["providers"]["gale"]
                assert provider["env"] == ["GALE_API_KEY"]
                assert provider["settings"]["baseURL"] == "http://127.0.0.1:8765/v1"
                assert "deepseek-flash" in provider["models"]
            again = run(client)
            assert not again["changed"] and not again["backup"], again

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
    print("PASS: persistent Pi, Codex, Claude Code and OpenCode configuration merge")


if __name__ == "__main__":
    main()
