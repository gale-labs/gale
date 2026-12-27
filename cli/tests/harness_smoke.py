#!/usr/bin/env python3
"""Verify Gale's harness launchers with fake clients on POSIX."""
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
        config = root / "config.json"
        config.write_text(json.dumps({"server": {"host": "127.0.0.1", "port": 8765,
                                                 "api_key": "${GALE_API_KEY}"}}))
        before = config.read_bytes()
        fixture = """import json, os, pathlib, sys
args = sys.argv[1:]
name = pathlib.Path(sys.argv[0]).name
result = {"args": args, "has_token": os.environ["GALE_HARNESS_TOKEN"] == "test-key"}
if name == "pi":
    result["extension"] = pathlib.Path(args[1]).read_text()
elif name == "claude":
    result["url"] = os.environ["ANTHROPIC_BASE_URL"]
    result["auth"] = os.environ["ANTHROPIC_AUTH_TOKEN"] == "test-key"
    result["legacy_key_removed"] = "ANTHROPIC_API_KEY" not in os.environ
elif name == "opencode":
    result["config"] = json.loads(os.environ["OPENCODE_CONFIG_CONTENT"])
print(json.dumps(result))
sys.exit(17)
"""
        env = dict(os.environ, PATH=f"{root}{os.pathsep}{os.environ['PATH']}",
                   GALE_API_KEY="test-key", ANTHROPIC_API_KEY="unrelated-test-key")
        for name in ("pi", "codex", "claude", "opencode"):
            stub = root / name
            stub.write_text(f"#!{sys.executable}\n{fixture}")
            stub.chmod(0o700)
            launch = [str(gale), "--config", str(config), "harness", name,
                      "--model", "deepseek-flash", "--", "--client-option", "two words"]
            result = subprocess.run(launch, env=env, capture_output=True, text=True, check=False)
            assert result.returncode == 17, result.stderr
            reply = json.loads(result.stdout)
            args = reply["args"]
            assert args[-2:] == ["--client-option", "two words"], args
            assert reply["has_token"] and "test-key" not in result.stdout + result.stderr
            if name == "pi":
                assert '"baseUrl":"http://127.0.0.1:8765/v1"' in reply["extension"]
                assert '"apiKey":"$GALE_HARNESS_TOKEN"' in reply["extension"]
                assert not Path(args[1]).exists(), "temporary Pi extension leaked"
            elif name == "codex":
                provider = tomllib.loads(args[3])["model_providers"]["gale"]
                assert provider["base_url"] == "http://127.0.0.1:8765/v1"
                assert provider["wire_api"] == "responses"
            elif name == "claude":
                assert reply["url"] == "http://127.0.0.1:8765"
                assert reply["auth"] and reply["legacy_key_removed"]
            else:
                assert args[0] == "--standalone"
                assert reply["config"]["model"] == "gale/deepseek-flash"
                assert reply["config"]["providers"]["gale"]["settings"]["baseURL"] == "http://127.0.0.1:8765/v1"
            assert config.read_bytes() == before
        env.pop("GALE_API_KEY")
        result = subprocess.run(launch, env=env, capture_output=True, text=True, check=False)
        assert result.returncode == 3 and not result.stdout and "GALE_API_KEY" in result.stderr
    print("PASS: Pi, Codex, Claude Code and OpenCode harness launch")


if __name__ == "__main__":
    main()
