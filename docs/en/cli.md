# Command-Line Interface (CLI) Manual

The `gale` command-line executable provides complete service lifecycle management, real-time health monitoring, log streaming, relay/route administration, and diagnostic checks.

---

## Table of Contents

- [Global Options](#global-options)
- [Subcommands Overview](#subcommands-overview)
- [Foreground Server (`serve`)](#foreground-server-serve)
- [Status Dashboard (`status`)](#status-dashboard-status)
- [Log Streaming (`logs`)](#log-streaming-logs)
- [System Diagnostics (`doctor`)](#system-diagnostics-doctor)
- [Model Discovery (`models`)](#model-discovery-models)
- [Provider Management (`providers`)](#provider-management-providers)
- [Route Management (`routes`)](#route-management-routes)
- [Configuration Utility (`config`)](#configuration-utility-config)

---

## Global Options

Global options may be placed either before or after subcommands:

```bash
gale [OPTIONS] <SUBCOMMAND>
```

| Option | Short | Description |
|---|:---:|---|
| `--config <path>` | | Path to configuration file (defaults to `$GALE_CONFIG` or OS default) |
| `--lang <auto\|zh\|en>` | `-l` | Language for terminal output (defaults to system locale) |
| `--json` | | Emit machine-readable JSON (ideal for scripts and CI/CD pipelines) |
| `--no-color` | | Suppress ANSI color escape sequences |
| `--quiet` | `-q` | Quiet mode; suppress non-essential output |
| `--version` | `-V` | Print version and exit |
| `--help` | `-h` | Print help message |

---

## Subcommands Overview

| Subcommand | Description |
|---|---|
| [`serve`](#foreground-server-serve) | Run the proxy server in the foreground |
| [`status`](#status-dashboard-status) | Display live status dashboard or JSON snapshot of the running instance |
| [`logs`](#log-streaming-logs) | Stream or inspect recent request logs from the in-memory ring buffer |
| [`doctor`](#system-diagnostics-doctor) | Run deep diagnostics on config, environment variables, and upstream networks |
| [`models`](#model-discovery-models) | Display available models and their candidate upstream chains |
| [`providers`](#provider-management-providers) | List, add, remove, test, enable, or disable upstream providers |
| [`routes`](#route-management-routes) | List, add, remove, enable, or disable model routing rules |
| [`config`](#configuration-utility-config) | Show path, display file contents, initialize seed config, validate, migrate, or export/import the whole config |
| [`bench`](#benchmark-bench) | The same question to every relay that serves a model, compared |
| [`replay`](#replay-replay) | Send a saved request body to one relay, or to the policy's first choice |

---

## Foreground Server (`serve`)

Starts the HTTP proxy service:

```bash
gale serve [OPTIONS]
```

### Options
- `--host <ip>`: Temporarily override `server.host` for this run (e.g. `0.0.0.0`);
- `--port <port>`: Temporarily override `server.port` for this run (e.g. `9000`);
- `--tls-cert <path>` / `--tls-key <path>`: Override the absolute HTTPS certificate chain and unencrypted private key paths; both must be valid.
- `--persist` / `--no-persist`: Whether this run persists counters and the request log to the state directory (untouched from the file when neither is given);
- `--force`: Start even if `validate()` reports configuration errors;
- `--print-config`: Print the parsed configuration structure before listening;
- `--check`: Load and validate configuration, then exit without binding.

> If an instance already answers on the target port, `serve` refuses to start and names it together with its pid (why: see the [Environment Variables Reference](environment.md)) — two instances sharing one port have their requests split by the kernel, which makes both the counters and the routing unexplainable.

**Examples**:
```bash
# Start on default port 8787
gale serve

# Start on custom port and host
gale serve --port 8080 --host 0.0.0.0

# One-off run that leaves no telemetry behind
gale serve --no-persist
```

---

## Status Dashboard (`status`)

Queries the running instance's administrative endpoint and renders a health dashboard:

```bash
gale status [OPTIONS]
```

### Options
- `--json`: Output the complete snapshot plus `reachable` / `url` management fields. Use the desktop console (`gale-desktop`) for a live dashboard; CLI has no `--live` / `--interval` flags.

**Information displayed**:
- Uptime, Active Requests, Success Rate, Average Latency;
- Per-provider health matrix (Circuit state, consecutive failures, total requests);
- Route topology summary.

---

## Log Streaming (`logs`)

Fetches recent request records from the in-memory ring buffer:

```bash
gale logs [OPTIONS]
```

### Options
- `-f, --follow`: Stream new logs continuously until Ctrl-C;
- `--limit <n>`: Maximum number of entries to retrieve (default 50);
- `--since <id>`: Fetch entries strictly newer than sequence ID `id`;
- `--level <info|warn|error>`: Filter output by minimum severity level.

**Example**:
```bash
# Follow warning and error logs in real-time
gale logs --follow --level warn
```

---

## System Diagnostics (`doctor`)

Runs comprehensive diagnostics on your setup and prints an actionable report:

```bash
gale doctor
```

**Checks performed**:
1. **Config Syntax**: Validates JSON format, ensures provider IDs are unique and URLs valid;
2. **Environment Variables**: Verifies that `${VAR}` references exist in the environment;
3. **Upstream Connectivity**: Sends network probes to enabled providers to measure TLS latency;
4. **Model Verification**: Probes upstreams to ensure advertised models respond correctly;
5. **Security**: Warns if binding to non-loopback addresses without `server.api_key`.

---

## Model Discovery (`models`)

Lists all logical models aggregated by `gale`:

```bash
gale models [OPTIONS]
```

### Options
- `-a, --all`: Include unrouted physical models advertised by providers in pass-through mode.

## Route Explanation (`explain`)

Inspect the running instance's candidate order and reasons for a model without sending an upstream request:

```bash
gale explain <model>
gale --json explain <model>
```

The result includes candidate relays, upstream model names, weights, breaker state and the active routing policy. The preview does not advance weighted round-robin state; without a conversation identifier, session affinity is not applied.

---

## Provider Management (`providers`)

Manage upstream providers defined in the configuration file:

### 1. List Providers
```bash
gale providers list
```

### 2. Test Provider Connectivity
```bash
gale providers test <provider-id>
```

### 3. Add a New Provider
```bash
gale providers add <id> \
  --base-url https://api.deepseek.com/v1 \
  --name "DeepSeek Official" \
  --key-env DEEPSEEK_API_KEY \
  --priority 10 \
  --model deepseek-chat \
  --model deepseek-reasoner
```
**Key options**:
- `--key <literal>`: Store literal plaintext key;
- `--key-env <VAR>`: Store secure placeholder `${VAR}`;
- `--key-stdin`: Interactively prompt for the key from terminal stdin;
- `--protocol <openai|anthropic|gemini|openai_responses|azure|vertex|bedrock|ollama>`: Upstream protocol dialect;
- `--api-version <v>`: Azure's `api-version` query value, or Vertex's API version segment;
- `--region <r>`: Bedrock's AWS region (**required**), or Vertex's location;
- `--project <p>` / `--credentials-file <path>`: Vertex's project id and service-account JSON path (**both required**);
- `--aws-access-key <k>` / `--aws-secret-key <k>` / `--aws-session-token <t>`: Bedrock's SigV4 credentials (the first two are **required**). `${VAR}` references work and are resolved only at signing time;
- `--max-concurrent <n>` / `--rpm <n>`: **relay-side** protection, bounding what gale itself sends to this relay (0 is unlimited). A full relay is skipped for this request and the next candidate tried, rather than being judged as failing;
- `--price-in <n>` / `--price-out <n>`: Default input and output price in USD per million tokens (0 = unpriced / excluded);
- `--model-price <model=in:out|model=price>`: Per-model price override (repeatable), e.g. `--model-price gpt-4o=2.5:10.0 --model-price gpt-4o-mini=0.15:0.60`. Unspecified models fall back to default prices;
- `--group <name>`: Logical group tag(s) for group-based routing and failover (repeatable).

> The protocol-specific fields are not optional decoration: the validator checks Vertex's `project`/`credentials_file` and Bedrock's `region`/AWS credentials and refuses the config without them. A request that cannot be signed reaches the relay as a 401, and that message points the operator in the wrong direction.

### 4. Manage Provider Groups
```bash
gale providers groups <provider-id> --add primary --add fast
gale providers groups <provider-id> --remove fast
gale providers groups <provider-id> --clear
```

### 5. Enable / Disable a Provider
```bash
gale providers enable <provider-id>
gale providers disable <provider-id>
```

### 6. Remove a Provider
```bash
gale providers remove <provider-id>
```

---

## Route Management (`routes`)

Manage explicit model-to-provider mappings:

### 1. List Routes
```bash
gale routes list
```

### 2. Add or Update a Route
```bash
# Route gpt-4o to openai-official, falling back to backup-relay
gale routes add gpt-4o \
  --target openai-official:gpt-4o-2024-08-06 \
  --target backup-relay

# Wildcard model pattern, group target (@group), route forwarding (route:<name>), and policy overrides
gale routes add "claude-*" \
  --policy round_robin \
  --target "@anthropic-pool:claude-*|fastest" \
  --target "azure-ai:claude-*-azure" \
  --target "route:claude-fallback"
```

### 3. Enable / Disable a Route
```bash
gale routes enable gpt-4o
gale routes disable gpt-4o
```

### 4. Remove a Route
```bash
gale routes remove gpt-4o
```

---

## Configuration Utility (`config`)

Inspect and validate the configuration file:

```bash
# Print resolved path to configuration file
gale config path

# Print raw configuration file contents
gale config show

# Generate seed template configuration
gale config init
# Overwrite existing file:
gale config init --force

# Validate configuration and print all errors/warnings
gale config validate

# Rewrite an older config onto this build's schema. Loading already migrates in
# memory; this is what writes the migrated form back to disk.
gale config migrate

# Export the whole config (secrets stay as the references they are, never
# expanded). Omit the file, or use `-`, to write to standard output.
gale config export backup.json
gale config export - > backup.json

# Load a whole config, or merge only the relays and routes it names
gale config load backup.json
gale config load new-relays.json --merge
# Validate and report without writing anything
gale config load backup.json --dry-run
```

**On schema migration**: the `schema` field records the config structure version.
Loading migrates an older document in memory and `config migrate` writes the
migrated form back to disk, reporting every change it made: schema 1 -> 2 folds
`openai_compatible` / `openai_chat` into `openai`, and schema 2 -> 3 drops the
distribution-era fields (`clients`, `server.language`, `server.ui_scale`,
`providers[].groups`) with a note naming each one. In the other direction, a
config from a **newer** gale is refused rather than loaded minus the fields
this build has never heard of — losing them on the next save is the real silent
damage.

---

## Benchmark (`bench`)

Asks every relay that can serve a model the *same* question, which is how "which
one is faster, and which one is dearer" gets an answer:

```bash
gale bench --model gpt-4o
gale bench --model gpt-4o --runs 3 --json
```

| Option | Meaning |
|---|---|
| `--model` | Model to compare (required); candidates follow the routing policy |
| `--prompt` | What to send (default: a one-line question) |
| `--runs` | Requests per relay (default 1) |
| `--timeout` | Per-request timeout in seconds (default 30) |
| `--max-tokens` | `max_tokens` to ask for (default 16) |
| `--json` | Machine-readable output (global flag) |

> **These are real requests and they cost real money**: `--runs` of them to every
> usable relay. The table gives status, average and best latency, tokens and the
> estimated cost, and ends with the fastest and — when prices are written down —
> the cheapest. A relay with no price shows `—` for cost.

**Scripting it**: use `--json` and read the JSON from stdout; the cost warning
goes to stderr. When capturing output with Python, pass
`subprocess.run(..., capture_output=True, text=True, encoding="utf-8")` so that
Windows does not decode with the local code page and fail on characters such as
`→` in the table.

## Replay (`replay`)

Sends a saved request body again, which answers "what happens to *this* request":
by default to whichever relay the routing policy would try first, or to one you
name.

```bash
# See who the policy would pick, and what happens
gale replay --file request.json

# A specific relay, printing the answer
gale replay --file request.json --provider openai-official --show
```

Reading the body from a file is deliberate: a logged body has been truncated and
had credentials masked, so replaying it would send a *different* request than the
one that was logged — worse than not replaying it at all.

| Option | Meaning |
|---|---|
| `--file` | Request body JSON (`chat`, `responses`, `anthropic`, or `gemini`, required) |
| `--protocol` | Request protocol: `auto`, `chat`, `responses`, `anthropic`, or `gemini` (default `auto`) |
| `--provider` | Send it to this relay instead of the policy's first choice |
| `--model` | Override the model in the body |
| `--timeout` | Per-request timeout (default: the relay's own) |
| `--show` | Print the answer body (kept in `--protocol` format) |
| `--json` | Machine-readable output (global flag) |


## Configure coding harnesses

In the desktop app, open **Overview → Client setup → Configure CLI clients**. Pick an advertised model or enter a concrete ID manually. For Pi and OpenCode, choose **All models** when several are available. Confirm the client file path, choose **Check file** to preview, then **Apply to file**. Restart the client to load the settings.

Run a command once to add a Gale model to the client configuration. Then start the client as usual.

```bash
gale harness pi --model deepseek-flash
gale harness codex --model gpt-5.2
gale harness claude --model claude-sonnet-4-6
gale harness opencode --model deepseek-flash

# Preview and import all models at once (also supported for Pi)
gale harness opencode --all-models --dry-run
gale harness opencode --all-models
```

**Autofill from models.dev** is optional for Pi and OpenCode (including v1). Turn it on before **Check file** to preview the match count and the fields to add. In the CLI, remove `--dry-run` after checking the preview:

```bash
gale harness pi --model gpt-4o --models-dev --dry-run
gale harness opencode --all-models --models-dev --dry-run
```

Gale fills supported details such as display name, context and output limits, reasoning, input modalities and reference pricing without changing the model ID. It can upgrade an untouched Gale model template. For customized entries it fills missing fields only. Unmatched new models use the normal defaults. Claude Code and Codex only set a default model and do not use the catalog.

When requested, Gale downloads `https://models.dev/api.json` and matches exact IDs locally. No relay URLs, keys or model lists are sent to models.dev. Qualified IDs such as `openai/gpt-4o` work; for duplicate bare IDs Gale prefers a recognized native provider and skips unresolved ambiguities. It does not guess custom aliases. The public catalog is cached in memory for an hour. Set `GALE_MODELS_DEV_FILE` to a downloaded `api.json` for offline use. If loading fails, no file is written; retry without autofill to use defaults.

For Pi and OpenCode, choose either `--all-models` or `--model`. The CLI reads enabled route names from the selected Gale configuration; the desktop reads `/v1/models`. Both skip wildcard patterns and duplicates, add missing models without removing existing entries, and write the batch once. If no concrete models are available, nothing is written. For wildcard-only routes, specify an actual matching ID with `--model`. In `--json` output, `models` lists the selected IDs. `model` remains the single ID or an empty string in batch mode.

Pi preserves existing models in `models.json` and adds `gale/<model-id>`. OpenCode adds the same entry to its model picker. Codex selects Gale as its active provider and sets the requested model. Claude Code updates its gateway URL and default model and enables gateway model discovery. Use `--file` to select a different configuration or `--dry-run` to check before writing. OpenCode JSONC is supported. Existing v1 `provider` files retain that format. Pass `--legacy` to create a v1 file.

Existing files are backed up before replacement. Writing may reformat the file and remove comments. The backup retains the original text. When gateway authentication is enabled, set `GALE_API_KEY` in the client environment. Claude Code uses `ANTHROPIC_AUTH_TOKEN`. Set it to the Gale key and clear conflicting Anthropic credentials. The command never writes the actual key.

For a temporary setup, choose OpenAI, Claude Code or cURL in the desktop **Client setup** card and copy the address or snippet without editing any client files. When authentication is enabled, set `GALE_API_KEY` in the current shell first. The Claude Code snippet uses it to set `ANTHROPIC_AUTH_TOKEN`. If no concrete route is available, replace `MODEL_ID` with an actual model name.

### Restore a client configuration

Choose the client and file in the same dialog, select **Restore backup…**, pick a snapshot (newest modification time first), check the destination and choose **Confirm restore**. This replaces the entire file, including manual edits. Gale backs up the current file first so you can undo the restore. After several changes, the latest backup may not be the original version.

```bash
gale harness pi --restore --dry-run       # Show source and destination without writing
gale harness pi --restore                 # Restore the latest backup
gale harness pi --restore --from /path/to/models.json.gale-backup-012345abcdef
```

CLI restore works offline for all four clients without a model. Pass `--file` again for a custom destination. Only matching Gale backups in the same directory are accepted. A newly created file has no prior version and is never automatically deleted. Backups may contain existing client credentials; keep them private.
