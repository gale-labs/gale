# gale

<p align="center">
  <strong>High-Performance Local AI Relay Aggregator and Multi-Protocol Gateway built with C++23 and mcpp</strong><br>
  Single Endpoint · Failover · Header Gate · Circuit Recovery · Wire Passthrough · Secret References · Headless CLI & Native Desktop Console
</p>

<p align="center">
  <strong>English</strong> | <a href="README.md">简体中文</a>
</p>

---

## Screenshots

| Overview (Live Telemetry & Traffic Trend) | Relays / Providers |
|---|---|
| ![Gale Overview](docs/assets/overview.png) | ![Gale Providers](docs/assets/providers.png) |

| Plugin Marketplace (Dynamic Index, China Mirror & Auto-Update) |
|---|
| ![Gale Plugins](docs/assets/plugins.png) |

---

## What is gale?

`gale` is a local AI gateway for individual developers. It provides a single local endpoint (default `http://127.0.0.1:8787`) while dispatching requests across upstream relays and official APIs. It is a single-user tool: one `server.api_key` protects both model and management endpoints, with no accounts, permission groups or quota distribution.

Point clients, editor extensions or SDKs that support a custom API address and a matching protocol to `gale` to centralize model aliases, upstream candidates, limits and failover. Client versions and vendor extensions still need scenario-specific testing. Prices come from your configured rates, not an automatically synchronized bill.

```text
┌──────────────┐        ┌──────────────────────────────────────────────┐        ┌─────────────────────┐
│ Client       │  ───▶  │  gale :8787                            │  ───▶  │ Relay A (Official)  │
│ (Cursor/     │  ◀───  │                                              │  ◀───  │                     │
│  Claude/     │        │  Multi-Protocol Gateway · Header Gate Safety │        ├─────────────────────┤
│  OpenAI SDK) │        │  SSE Forwarding · Model Rates · Telemetry   │  ───▶  │ Relay B (Low-Cost)  │
└──────────────┘        └──────────────────────────────────────────────┘  ◀───  └─────────────────────┘
```

---

## Installation

`gale` ships in two shapes, sharing the same config and core:

| Shape | For | What it looks like |
|---|---|---|
| **Desktop app** | Everyday personal use | Double-click → gateway starts + the native console window opens → icon in the system tray |
| **Command-line gateway** | Servers, scripts, containers | `gale serve` runs in the foreground, for systemd, Docker, or another program to drive |

**Desktop app**: download the file for your platform from [GitHub Releases](https://github.com/gale-labs/gale/releases).

| Platform | File |
|---|---|
| macOS (Apple Silicon, 14+) | `gale-<version>-macos-arm64-app.zip` |
| Windows (x86_64) | `gale-<version>-windows-x86_64-setup.exe` |
| Linux (x86_64) | Prefer `gale-<version>-linux-x86_64.tar.xz` (if provided); `gale-<version>-linux-x86_64.tar.gz` and legacy download names stay available for compatibility |

macOS builds are not notarized; run `xattr -dr com.apple.quarantine /Applications/gale.app` once before the first launch. On Linux keep the whole extracted directory (`gale-desktop` uses the loader and shared libraries under `lib/desktop/`); the CLI requires glibc 2.38+, and the tray needs a StatusNotifierWatcher — with no tray, closing the window exits the process.

**Command-line gateway**:

```bash
# Linux / macOS, installs into your home directory (drop --prefix to use /usr/local)
curl -fsSL https://raw.githubusercontent.com/gale-labs/gale/main/scripts/install.sh | bash -s -- --prefix ~/.local

# Docker
docker pull ghcr.io/gale-labs/gale:latest && docker compose up -d

# From source
mcpp build --workspace --release
```

**Closing the window does not stop the gateway**: the window hides and the gateway keeps serving. To really stop it, use **Quit** in the tray menu. The app never registers itself at login; ask explicitly with `gale-desktop --autostart`, which writes only user-scoped locations (Linux `~/.config/autostart`, macOS `~/Library/LaunchAgents`, Windows Startup folder) and needs no elevation.

Windows CLI install, systemd / launchd services, Nginx reverse proxy, upgrades and uninstall are covered in the [deployment guide](docs/en/deployment.md); launch flags and tray behaviour in [`desktop/README.md`](desktop/README.md).

---

## Quickstart in 3 Steps

### Step 1: Start the Gateway

**With the desktop app**: just double-click it. The gateway starts in the same process, the console window opens, and the icon appears in the tray.

**With the command-line build**:
```bash
gale serve
```
> The gateway listens on `http://127.0.0.1:8787` by default. **If the config file is missing**, the desktop app shows key setup before listening, even with `--quiet`. Interactive `gale serve` hides your input; press Enter to skip. The CLI skips the prompt and leaves the key unset for `--quiet` or non-interactive first runs. The default config path is `~/.config/gale/config.json` on Linux/macOS and `%APPDATA%\gale\config.json` on Windows.

> The **local gateway key** protects only gale's model and management endpoints; it is not an upstream provider API key. In the setup page, click "Generate key", then "Copy key" to keep it before clicking "Save and start"; saving stores it in plaintext as `server.api_key` in `config.json`. The setup page cannot take a `${VAR}` reference (keys must not start with `$`); edit the config file by hand to use one. Skipping leaves it unset, so local model and management endpoints are unauthenticated; do that only in a trusted environment.

### Step 2: Configure Providers in the Desktop Console

With the desktop app the console window is already open. If you only run the CLI, everything below is available as commands (see the note at the end of this section).

In the native console you can:
- **Add Providers visually**: Configure provider name, Base URL, API Key (supports `${VAR}` placeholders), and protocol (`openai`, `anthropic`, `gemini`, `azure`, `vertex`, `bedrock`, `ollama`);
- **Set Default & Per-Model Pricing**: Configure general input/output prices and **override prices for specific models**;
- **Manage Routes & Aliasing**: Define primary and fallback chains for client models (e.g. `gpt-4o`);
- **One-Click Connectivity Probing**: Test upstream latency and check advertised model availability.

> *Command-line enthusiasts can also configure everything via CLI: `gale providers add <id> --base-url <url> --key-env <VAR>`.*

Token counts use `K/M/B/T` abbreviations (`B` means billion). Hover or focus a dotted-underlined count in the overview, model table, relay metrics or logs to see the full total, input and output counts with thousands separators. Click to keep the panel open, or tap on mobile. Each row's copy button copies an integer without commas. Use Escape, the close button or an outside click to dismiss; Tab or Arrow Down enters the panel from the count.

### Step 3: Send a Test Request
```bash
# Enter your local gateway key (hidden input, not written to shell history); omit Authorization if you skipped the key
read -rs -p "Gateway key: " GALE_API_KEY && echo
curl http://127.0.0.1:8787/v1/chat/completions \
  -H "Content-Type: application/json" \
  -H "Authorization: Bearer $GALE_API_KEY" \
  -d '{"model":"gpt-4o","messages":[{"role":"user","content":"Hello!"}]}'
```
Receiving a response confirms that `gale` successfully routed and dispatched your request!

---

## Client & AI Tool Integration Guide

**Pi, Codex, Claude Code, OpenCode**: open **Overview → Client setup → Configure CLI clients** in the desktop app, choose a model, preview the changes and apply them. Pi and OpenCode can add all concrete models at once. Preview with `gale harness pi --all-models --dry-run` or omit `--dry-run` to write. Gale backs up existing files; set the gateway key separately in the client environment. See [Configure coding harnesses](docs/en/cli.md#configure-coding-harnesses).

These are integration references for clients that support custom endpoints, not a guarantee for every client version. A configured `server.api_key` must be supplied; arbitrary placeholder strings work only while that local key is empty.

| Client / Tool | Endpoint Dialect | Base URL / Server Address | API Key Notes |
|---|---|---|---|
| **Cursor** | OpenAI Compatible | `http://127.0.0.1:8787/v1` | Any string or `server.api_key` |
| **VS Code (Continue)** | OpenAI / Anthropic | `http://127.0.0.1:8787/v1` | Any string or `server.api_key` |
| **VS Code (Cline / Roo Code)** | OpenAI Compatible | `http://127.0.0.1:8787/v1` | Any string or `server.api_key` |
| **Anthropic SDK / custom-endpoint tools** | Native Anthropic | `http://127.0.0.1:8787` | `/v1/messages`, subject to client support |
| **NextChat / Chatbox** | OpenAI Compatible | `http://127.0.0.1:8787` | Any string or `server.api_key` |
| **Immersive Translate / Cherry Studio** | OpenAI Compatible | `http://127.0.0.1:8787/v1` | Any string or `server.api_key` |
| **Python / Node.js SDK** | OpenAI Official SDK | `http://127.0.0.1:8787/v1` | See code snippet below |

### Python OpenAI SDK Example
```python
from openai import OpenAI

client = OpenAI(
    base_url="http://127.0.0.1:8787/v1",
    api_key="none",  # Any non-empty string if server.api_key is unconfigured
)

response = client.chat.completions.create(
    model="gpt-4o",
    messages=[{"role": "user", "content": "Hello!"}],
    stream=True,
)
for chunk in response:
    print(chunk.choices[0].delta.content or "", end="")
```

### Continue (VS Code Extension) `config.yaml` Example
```yaml
models:
  - name: GPT-4o
    provider: openai
    model: gpt-4o
    apiBase: http://127.0.0.1:8787/v1
    apiKey: none
  - name: Claude 3.5 Sonnet
    provider: anthropic
    model: claude-3-5-sonnet
    apiBase: http://127.0.0.1:8787
    apiKey: none
```

---

## Flexible Cost Estimation & Per-Model Pricing

Pricing often differs significantly across providers and among different models on the same provider (e.g. `gpt-4o` vs `gpt-4o-mini`, or `claude-3-5-sonnet` vs `claude-3-5-haiku`).

`gale` provides fine-grained **provider default rates** alongside **per-model price overrides**:
- **Provider Default Pricing**: Set `price_in_per_million` and `price_out_per_million` on a provider as baseline prices;
- **Per-Model Overrides (`model_prices`)**: Override input/output rates for specific models; unlisted models fall back to the provider default;
- **Cheapest Routing Policy (`routing_policy: "cheapest"`)**: Orders candidates by their configured rates for this model, not a synchronized bill; session affinity still takes precedence;
- **Balanced Round-Robin (`routing_policy: "round_robin"`)**: Rotates the first relay; explicitly authored same-provider model fallbacks stay together. `providers[].models` is a directory and never implicitly replaces the requested model.
- **Visual Management**: Configure model rates in the desktop app's relays page and estimate spend from reported usage; unreported or unpriced portions are not included.

---

## Key Architectural Capabilities

- **Header Gate Streaming Safety**: Connection failures, timeouts, 429s and retryable 5xx errors can try the next candidate before a response is committed. After commitment, the upstream is never switched, avoiding interleaved answers.
- **Multi-Protocol Gateway & Wire Passthrough**: Four inbound protocols and eight outbound protocols, including `openai_responses`. Matching wire shapes avoid protocol translation, but request validation/routing still parses JSON and streaming uses bounded queues; this is not end-to-end zero parsing or zero copying.
- **Local Response Cache**: Exact-match caching for **non-streaming** requests (TTL + LRU eviction). Cache hits are served directly from memory with `X-Gale-Cache: hit` without upstream roundtrips, saving real API spend.
- **Relay-Side Rate Limiting & Auto-Breaker**: Set per-relay concurrency and rolling RPM limits. Saturated relays are skipped without penalizing health; failing relays trip into cooldown and auto-recover via single-request probes.
- **Secret References & Redaction**: Store `${OPENAI_API_KEY}` references; saves preserve them and management responses hide dedicated stored credentials. Literal keys remain a supported user choice, so this is not an absolute zero-leak guarantee. Upstream redirects are refused; configure the final Base URL.
- **Two Frontends in Harmony**:
  - **CLI**: Foreground server, `tail -f` live log streaming, status dashboards, and health diagnostics (`doctor`);
  - **Desktop Console**: A native HuxerUI window covering overview, providers, routes, logs, plugins and settings; it talks to the gateway in-process, with no browser in the path.

---

## Common CLI Commands

```bash
gale serve                 # Start foreground proxy gateway (default :8787)
gale status                # View current status and health dashboard
gale logs -f               # Stream live request logs in real time
gale doctor                # Run end-to-end environment, network, and config health checks
gale models                # Inspect all exposed models and routing topology
gale providers list        # List all configured upstream providers
gale providers add <id>    # Add a new provider (supports --model-price)
gale routes add <model>    # Configure explicit model routing and fallback chains
gale bench --model gpt-4o  # Benchmark latency and cost across relays
gale config validate       # Deep validation of configuration syntax and security
```

---

## Documentation Directory

| Topic | Description |
|---|---|
| [**Configuration & Secrets**](docs/en/configuration.md) | Complete JSON schema, per-model pricing, secret placeholders, and hot reload |
| [**Deployment & Operations**](docs/en/deployment.md) | Installer script flags, systemd system/user services, macOS launchd, Docker & Nginx |
| [**Routing & Failover**](docs/en/routing-failover.md) | Candidate resolution, Header Gate streaming logic, session affinity, circuit breaker |
| [**Protocols & API Reference**](docs/en/protocols-api.md) | Inbound endpoints, upstream protocol adapters, fast-path streaming, and Admin APIs |
| [**Plugins**](docs/en/plugins.md) | Magpie-style JavaScript middleware, provider presets, and plugin management |
| [**CLI Manual**](docs/en/cli.md) | Full CLI subcommand reference, live dashboard, and automation scripts |
| [**Environment Variables**](docs/en/environment.md) | Full environment variable reference and cross-platform path resolution |

---

## Building and Contributing

Gale uses C++23. The virtual workspace has three members: `core` (library), `cli` (command line), `desktop` (desktop app).

- [xlings](https://github.com/openxlings/xlings) is the package manager that installs the toolchain and dependency packages. Windows CI also uses it to install mcpp.
- [mcpp](https://github.com/mcpp-community/mcpp) is the C++ build tool that resolves workspace dependencies, compiles and runs tests.

Using a release build does not require installing either tool.

```bash
# Full build (all three)
mcpp build --workspace

# Headless only — skips the graphics dependencies
mcpp build -p core -p cli

# Run the test suites
mcpp test -p core
mcpp test -p cli
mcpp test -p desktop
```

> `desktop` depends on HuxerUI, which brings in GLFW / OpenGL / freetype / libpng / glib. Use `-p core -p cli` when you are only touching core logic; it saves several minutes.

## License

Thanks to the [LINUX DO community](https://linux.do/) for its interest in and support for Gale.

Licensed under the [Apache-2.0 License](LICENSE).
Third-party notices and licenses are documented in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
