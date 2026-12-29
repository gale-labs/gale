# Plugins

`gale plugin list` shows active hooks, call counts, mean runtime latency, hook failure counts, last runtime error, and distinguishes load errors from disabled plugins. These counters describe the currently loaded instance and reset on reload. In the desktop console, use **Refresh status** to fetch current diagnostics without reloading plugins.

The `model-map` options editor supports **Preview mapping** for unsaved rules, including exact names, regular expressions, captures, chains and cycles (up to 16 steps). It follows the pinned marketplace version; locally modified plugin code may behave differently. Preview runs locally in the desktop app with the pinned rules and sends no inference request.

OAuth plugins display their local credential state. “Credential available locally” does not verify upstream acceptance. An expired refreshable token is refreshed on next use; an expired token without refresh credentials requires sign-in again. Reading status does not refresh or expose tokens.

The gale plugin system takes inspiration from [Magpie](https://github.com/yetone/magpie): gateway middleware and upstream providers are separate, and the console separates Installed from Discover. Middleware accepts Magpie's `magpie.middleware` / `magpie.gateway` manifest entries and common hooks. This is not full Magpie or OpenCode plugin compatibility.

## Plugin marketplace

Find [WorkBuddy AI](https://github.com/gale-labs/gale-plugins/blob/main/docs/workbuddy-provider.md) under **Plugins → Discover** or run `gale plugin install workbuddy-provider`. Enable it, then open **WorkBuddy** in the sidebar to sign in and select models.

Open **Plugins → Discover** to search, filter, inspect versions and sources, and confirm installation. The [gale-plugins](https://github.com/gale-labs/gale-plugins) `dist` branch publishes the catalog and packages; Gale itself does not embed marketplace plugins. Accessing the market and downloading packages requires a connection. Installed plugins can load offline, and a previously downloaded package can be installed with `gale plugin add <local directory>`.

The server downloads community scripts over HTTPS only when you confirm installation. It pins each source revision and checks its SHA-256. The marketplace does not accept arbitrary URLs, run npm lifecycle scripts, auto-update plugins, or overwrite existing IDs. Installs are disabled by default; configure and enable them under Installed. The gateway remains single-user and does not implement the Magpie or OpenCode subscription Provider ABI.

```bash
gale plugin market
gale plugin install model-map
```

Both commands use the running proxy's catalog; point the CLI at the same configuration file.

## Develop and share plugins

Start with [alias.middleware.js](../../examples/plugins/alias.middleware.js) for request and response hooks, or [example-provider](../../examples/plugins/example-provider/) for a nonstandard chat API. The provider example declares its entry point and relay preset in `gale.json`; `index.mjs` implements model listing, request encoding, response decoding, and streaming. For personal use, an upstream that already speaks a built-in protocol can be configured as a relay without writing a protocol plugin.

1. Keep `gale.json`, JavaScript ES modules, a README, and a license in your repository. Document the required gale version, how to obtain credentials, supported endpoints, how models are discovered, and what was tested against the live service. Use relative package imports, not Node.js or Bun APIs.
2. Run `gale plugin add ./my-provider --id my-provider` and then `gale plugin reload` against a running proxy with the same config. Installs are disabled by default. Review the source before enabling it, then run `gale provider add --from-plugin <plugin-id> --preset <preset-id>` to select a provider preset.
3. Test model discovery, buffered replies, SSE, and failures with a local mock upstream, then test the live service using a supported interface. Options are plain configuration, not a place for API keys or subscription tokens. Gale manages ordinary API keys in the relay config and OAuth credentials in the host. Scripts cannot directly access credentials, the network, or files.
4. Publish a versioned source package for others to unpack and install. To request inclusion in Discover, open a PR in [gale](https://github.com/gale-labs/gale) with pinned source, a license, descriptions in English and Chinese, and verification results. The catalog currently ships with gale builds. It does not crawl users' repositories or offer self-service publishing.

For comparison, Magpie keeps its [community source in `packages/`](https://github.com/magpie-community/plugins/tree/main/packages), a [market index in `registry.json`](https://github.com/magpie-community/plugins/blob/main/registry.json), and release packages on npm and [the `dist` branch](https://github.com/magpie-community/plugins/tree/dist), with SHA-512 verification for the latter. Its marketplace also searches npm and independent GitHub repositories tagged `magpie-plugin`. These are references for authoring, review, and publishing, not runtime compatibility.

## Provider authorization and management actions

Start from the [OAuth Provider example](../../examples/plugins/example-oauth-provider/). It uses reserved `.test` domains and does not connect to a live provider. For the default flow, the service must allow public third-party OAuth clients and support authorization code flow with PKCE S256 and Bearer tokens. The `login` object accepts:

| Field | Purpose |
|---|---|
| `type` | `oauth2_pkce`. |
| `authorize_url`, `token_url` | Fixed HTTPS authorization and token endpoints. |
| `client_id`, `scope` | Registered public client ID and optional scopes. Client secrets are not supported. |
| `redirect_uri` | Registered HTTP loopback callback with an explicit port and path. The user pastes the full URL after authorization; gale does not bind the callback port. |
| `base_url`, `chat_path` | Fixed HTTPS upstream and chat path. Every provider preset must use the same `base_url`, and `encode` must return the declared `chat_path`. An optional top-level `models_path` can probe the model list. |
| `mode` | Defaults to PKCE with a callback. For `"poll"`, keep `type: "oauth2_pkce"`, omit `authorize_url` and `redirect_uri`, and optionally omit `client_id`. |
| `state_url` | Required for polling. A fixed HTTPS endpoint that starts sign-in. The optional HTTPS `account_url` is reserved and currently unused. |
| `refresh_mode` | Optional. Empty is the standard refresh request (`grant_type=refresh_token` in the form body). `header` means the service reads the refresh token from a header, and requires `refresh_header`. `none` never renews; the access token is used until it expires. |
| `refresh_header` | The header name for `refresh_mode: "header"`. Letters, digits and hyphens only. |
| `refresh_extra` | Optional fixed form fields the refresh request needs, at most 16 string pairs. Constants only, never a credential. |

Install and enable the plugin, then choose **Log in** or **Reconnect** in its native console row. The login dialog shows the authorization address and a **Copy address** button. In the default flow, after authorizing in an external browser, paste the callback URL into the dialog and choose **Complete**. Check the authorization, token, and upstream endpoints before proceeding. After signing in, add the relay through **Providers → Add from plugin**. Keep the declared URL and leave custom keys and headers empty. By default, plugin credentials stay in memory. The host refreshes it near expiration when the service supplies a refresh token. Changing the login declaration, disabling or removing the plugin, or stopping the proxy invalidates the stored credential. **Cancel login** abandons the pending authorization without storing a credential.

**Polling sign-in (`login.mode: "poll"`)**. The host sends `POST {}` to `state_url` and reads `state` and an HTTPS `authUrl`. Open that address in a browser, approve access and leave the dialog open. No callback is needed. The desktop checks every three seconds for up to five minutes. Each check sends `GET token_url?state=…` from the host. HTTP 202, 204, code `11217`, or a 200 JSON object without an error or `accessToken` means pending. Other nonzero codes fail. Responses can be bare objects or wrapped in `{"code":0,"data":{…}}`. Success requires `accessToken` and an expiry (`expiresAt` in Unix milliseconds takes precedence over `expiresIn` in seconds). The `refreshToken` is optional. Refresh responses still use standard OAuth fields.

On Linux, WorkBuddy saves each login in the system keyring by configuration path and relay ID. This requires Secret Service and `/usr/bin/secret-tool`. Restarting the gateway or reloading plugins restores only logins with matching OAuth declarations. The `.gale-keyring/` directory beside the config contains only random identifiers. Deleting a relay or uninstalling the plugin removes its identifier and requests keyring deletion. If the keyring is unavailable, an old item may require manual cleanup. Signing in creates a managed relay and loads the model catalog. New accounts start with no selected models. Refreshing or signing in again preserves the selection, even when empty. Use the WorkBuddy page to add or remove models, or choose **Refresh models** to retry a failed fetch without signing in again.

Set `ui.page: true` and provide `ui.title` to add a sidebar page when the plugin is enabled. This page edits and saves the same plugin options. Plugins with provider presets can also declare `ui.management: true` for account controls, sign-in and usage above the options. See the [management API](protocols-api.md).

In `ui`, `actions` can declare a `key`, `label`, `method` (`GET` or `POST`), a fixed relative `path`, and optional `results` containing a `key` and `label` for each top-level field. The native plugin row draws one button per declared action. Actions do not submit form data; a `POST` button first changes to **Confirm**, then sends an empty JSON object. The host returns only declared numeric or boolean values, not the raw upstream body. Paths cannot contain query parameters or escapes, and redirects are disabled. Neither console input nor plugin code can select the action destination. This API does not implement WorkBuddy's private login, device flows, client impersonation, or account pools.

## ZCode / GLM Coding Plan (API key)

Open **Plugins → Discover**, install and enable `zcode-coding-plan`, then use **Relays → Add from plugin** and select **Z.ai** (international) or **BigModel** (China). Enter your Coding Plan API key in the relay, save, and configure the models and routes you need. The presets start with GLM-5.4 and GLM-5.3-Flash; availability depends on your plan. Do not put the key in plugin options.

The presets use [ZCode's documented Coding Plan endpoints](https://zcode.z.ai/en/docs/configuration), for coding only, with no fallback to the general billed API. They do not run Magpie's OpenCode plugin package or provide ZCode browser login, Start Plan, or automatic check-in.

## Codex subscription login (experimental)

With `codex-subscription`, gale handles browser OAuth, refreshes tokens on demand, discovers models, and makes Responses requests directly. **There is no CLIProxyAPI, Magpie, Codex CLI, or other gateway dependency.**

1. Install and enable `codex-subscription`. Alternatively, download the directory from [gale-plugins](https://github.com/gale-labs/gale-plugins/tree/main/packages/codex-subscription) and install it locally through the CLI.
2. In Plugins, choose **Log in** or **Reconnect**. The native login dialog shows and can copy the authorization address. After authorizing in an external browser, paste the full `http://localhost:1455/auth/callback?...` address into the dialog and select **Complete**. Gale does not bind the callback port: the address is usable even if the browser says the page cannot be reached. Do not share that URL. Choose **Cancel login** in the dialog to abandon the pending authorization.
3. Under **Providers → Add from plugin**, select Codex / ChatGPT Subscription. Keep the fixed upstream URL and leave the API key and custom headers empty. Save the relay, discover models, and select the ones you want to advertise.

Subscription tokens live only in gale's process memory. Restarting requires a new login. Tokens do not reach JavaScript, the management UI, or the config file. Signing in does not send inference requests or change routes. Model tool calls are returned to the client, not executed on the gateway.

**Sources and verification:** The plugin architecture follows Magpie. OAuth / PKCE and Responses behavior draw on [Pi 1.6.1](https://github.com/earendil-works/pi), [OpenCode `e1d864a`](https://github.com/anomalyco/opencode/blob/e1d864a24dec1507160e430597eae53487358c21/packages/core/src/plugin/provider/openai.ts), and [CLIProxyAPI `dbe641f`](https://github.com/router-for-me/CLIProxyAPI/blob/dbe641f286a489ecb39e3c041c554371e6add864/internal/runtime/executor/codex_executor_stream.go); model discovery follows [Magpie `3cc0813`](https://github.com/yetone/magpie/blob/3cc08138e8bd591cd9f3b1966677d58864f13825/internal/provider/codex_models.go). These are source references, not runtime dependencies. **No subscription account was available during development. Tests use simulated tokens and Responses events; live sign-in, model discovery, and inference are unverified.** The subscription endpoint is not the public OpenAI API and may change.

## Context compactor (marketplace middleware)

`context-compactor` counts the model turns in a request and, once the budget is crossed, collapses the older part of the conversation into one digest message before the request reaches the relay. It exists to get around an upstream's per-session turn limit without abandoning the session. It calls no model and touches no network: the digest is built from excerpts of the dropped messages, so the compression is lossy but deterministic and never rewrites the originals.

| Option | Default | Meaning |
|---|---|---|
| `max_turns` | 40 | Compact only after this many assistant turns. |
| `keep_recent` | 8 | Recent messages kept verbatim. |
| `digest_chars` | 160 | Character cap per digest line. |
| `digest_budget` | 12000 | Character cap for the whole digest. |

All four ingress shapes are handled: OpenAI/Anthropic `messages`, Responses `input`, and Gemini `contents`. System and developer instructions plus the last `keep_recent` messages stay untouched, and a `tool_calls` entry is never separated from its result. A Responses request carrying `previous_response_id` is left alone, because its history lives upstream and a rewrite would detach it from its own chain.

The plugin is the extraction-only mode: free, instant, but it forgets file paths and tool results. Gale also has a **server-level model-backed mode** (`server.compact_after_turns` plus `server.compaction_model`) that makes one extra model call to write a factual summary, keeping those details. It falls back to extraction on timeout, and the extra call's tokens and cost are recorded against the summarizer relay. See [configuration](configuration.md).

Configure it under **Plugins → Installed**. The budget is global: every session through this gateway is measured the same way, not counted per conversation.

## JavaScript plugins

Gale bundles QuickJS-ng on Linux, macOS, and Windows. In **Plugins → Installed → Install plugin**, enter a source or pick a local file or directory. The same sources work with `gale plugin add <source>`:

- Public npm package name, including scoped packages and an optional `@version`. The default is `latest`.
- Public HTTPS GitHub repository URL. It uses the default branch unless you add `#ref` with a simple branch or tag name, or a commit SHA. For a plugin in a monorepo, use a GitHub `/tree/<commit-sha>/<directory>` link.
- Local ZIP file, UTF-8 `.js` / `.mjs` file, or unpacked plugin directory. A ZIP can contain files at the root or inside a single enclosing folder.

Installation does not execute package scripts, resolve npm dependencies, or overwrite existing plugin IDs. Review the code and enable the plugin manually. Archive downloads and local ZIPs are capped at 16 MiB (32 MiB for GitHub); the installed JavaScript and root plugin manifests are limited to 512 KiB per file, 128 files, and 4 MiB total.

```bash
gale plugin add @magpie-community/middleware-model-map
gale plugin add 'https://github.com/owner/plugin#v1.0.0'
gale plugin add ./plugin.zip
gale plugin add ./examples/plugins/alias.middleware.js
# Run gale serve in another terminal using the same configuration.
gale plugin reload
gale plugin options alias '{"mapping":{"fast":"gpt-4o"}}'
gale plugin on alias
gale plugin list
gale plugin off alias
gale plugin remove alias
```

In **Plugins → Installed**, select the trash icon and confirm to delete the installed files and plugin settings. Disable any relays still using the plugin and apply the configuration first. Removal does not delete relays or routes, or delist the plugin from the marketplace. Removing `codex-subscription` clears its subscription credentials from process memory.

Plugins live in `plugins/<id>/` next to the configuration file. The desktop console can reload, toggle, and edit installed plugins. New requests see changes; in-flight requests keep their plugin snapshot. Package entry points come from `entry` in `gale.json` or `magpie.middleware` / `magpie.gateway` in `package.json`. Relative ES module imports inside the package are supported. CommonJS, Node/Bun APIs and bare package imports are not. Not every Magpie/OpenCode plugin is compatible.

## Manifest versions and capabilities

`api_version` in `gale.json` is optional and defaults to integer `1`; only integer `1` or `2` is accepted. A non-integer, another number, or another type rejects plugin installation, update, and load. The plugin-list API version is separate: the top-level `api_version` of `GET /__gale/plugins` is fixed at `2`, while each entry's `api_version` is the effective version of that plugin's manifest.

The plugin list adds `capabilities` and an optional `login_provider`. The array lists only currently enabled and valid capabilities: `provider`, `stream`, `models` (when a `models` hook or valid `models_path` is present), `login`, `actions`, `strategies`, and `ui`. A manually installed plugin with an unsupported API version reports `api_version: null`, a non-empty `error`, and an empty `capabilities` array. `login_provider` is the plugin ID that can be passed directly to `POST /__gale/plugins/login/start`. Existing fields remain available. A minimal v2 manifest can look like this:

```json
{
  "api_version": 2,
  "entry": "index.mjs",
  "providers": [{ "id": "demo", "base_url": "https://api.example.test" }],
  "models_path": "/v1/models"
}
```

### Configuration forms and page panels

Plugins can declare a `ui` object in `gale.json`. For example:

```json
{
  "ui": {
    "title": { "en": "Model map", "zh": "模型映射" },
    "page": true,
    "panels": ["routes"],
    "fields": [
      { "key": "mapping", "type": "string-map", "label": "Model mappings" },
      { "key": "keep_upstream_name", "type": "boolean", "label": "Keep upstream name" }
    ]
  }
}
```

`page: true` opens a dedicated configuration view within Plugins; otherwise the editor opens in a dialog. Panel slots are `routes`, `providers`, and `settings`, and appear only for enabled plugins that loaded successfully. Supported field types are `text`, `number`, `boolean`, and `string-map`. Titles and labels accept plain text or an object with `en` and optional `zh`. Forms, panels, and Advanced JSON save the same `options` object. Undeclared fields can still be edited through JSON. Do not put credentials in plugin options. The host renders the UI; plugins cannot inject scripts or replace built-in pages.

**When to use `model-map`:** Prefer built-in routes for static aliases, wildcard mappings, and per-relay failover. Use `model-map` when an old client name should be normalized before route lookup and restored in responses. For example, `legacy-coder` can resolve to the existing `coding` route while the client still sees `legacy-coder`. The plugin supports regex rules but does not advertise aliases through `/v1/models`. Use a route when the alias should be discoverable. Gale provides an options form and routing panel for the unmodified `model-map` script.

| Export | Behavior |
|---|---|
| `onRequest(body, ctx)` | Receives the client's JSON after authentication and before routing. Return an object to replace it, use `ctx.reject(status, message)`, or call `ctx.setHeader(name, value)` to add literal non-credential request headers. |
| `onCandidate(candidate, ctx)` | Runs per relay before concurrency admission and before charging `max_attempts` (also checks `onAccount` as a Magpie alias). Receives safe relay metadata (`id`, `name`, `model`, `protocol`, `priority`, `weight`, `healthy`, `latency_ms`) and returns `{skip: true, reason?}` to veto that relay cleanly without affecting circuit breakers. |
| `onProvider(body, ctx)` | Rewrites the body and/or calls `ctx.setHeader(name, value)` for one attempt without changing the selected model or stream mode. Changes do not carry over to another attempt. |
| `onResponse(body, ctx)` | Can rewrite the buffered JSON reply after conversion to the client's protocol. |
| `onEvent(event, ctx)` | Can replace a JSON SSE object, drop it with `null`, or preserve it with `undefined`. Export `events` to filter by event name. |
| `strategies` | `name: (pool, seats, options) => order`, or an object with `order`. Select `plugin-id/strategy-name` in routing settings. Returns a permutation of **zero-based** indices within a failover tier. |
| `onUsage(row, options)` | Observes status, latency and token metadata from a bounded background queue; no request bodies. A full queue drops rows. |

Hooks may be exported either as named ES module exports or on a `export default { ... }` object (named exports take precedence). `ctx` includes `protocol` (`chat`, `responses`, `anthropic`, or `gemini`), `model`, `path`, `stream`, `options`, `caller` (`{agent, user_agent}` classification hint), allowlisted non-credential ingress `headers` (`user-agent`, `anthropic-version`, `anthropic-beta`, `openai-beta`, `accept-language`, `x-stainless-*`), and a request-scoped `state`. Attempt and response hooks also receive `provider`, `status` or `event`. Staged `ctx.setHeader(name, value)` values forbid credential/framing headers (`Authorization`, `X-Api-Key`, `X-Goog-Api-Key`, `X-Amz-*`, `Cookie`, `Host`, `Content-Length`, `X-Forwarded-*`), refuse `${VAR}` / `$VAR` secret references, stay strictly literal (never expanded by host config), and remain subordinate to host authentication and operator `provider.headers`. Gateway hooks fail open on errors or timeouts, and a timed-out plugin session is bypassed for the remainder of that request. Chat requests with active JavaScript plugins bypass the response cache. Plugins can inspect prompts and responses passed to their hooks, so **only enable trusted plugins**.

### JavaScript providers

A plugin can declare one or more presets in the `providers` array in `gale.json`. Each has an `id` and `base_url`, with optional `name`, `models`, and `supports_stream`. Presets cannot set keys, headers, or the protocol name. After enabling the plugin, run `gale provider add --from-plugin <plugin-id> --preset <preset-id>`, review the endpoint, supply credentials, and save. Enabling a plugin does not create any providers by itself.

With the proxy running on the same config and a server implementing the [example protocol](../../examples/plugins/example-provider/) at `127.0.0.1:9000`, the CLI equivalent is:

```bash
gale plugin add ./examples/plugins/example-provider
gale plugin reload
gale plugin on example-provider
gale providers add my-demo --from-plugin example-provider/demo
```

`--from-plugin` reads the preset from the running proxy and writes an ordinary provider entry to the config file. Reload configuration in the console or restart the proxy to apply it. Override preset values with `--base-url`, `--name`, or `--model`, and supply keys with `--key-env` or `--key-stdin`. Manual configurations can still select `plugin:js-example-provider`.

Provider hooks receive `request_id`, `kind`, `ingress_protocol`, `model`, `stream`, `provider`, `upstream_model`, and `chat_path` on their first argument:

| Export | Input and return value |
|---|---|
| `encode(ctx, env)` | Receives the request, with `ctx.body` already set to the upstream model. Return `{path: "/generate", body: {...}, headers?: {...}}`; the path must stay on the configured upstream. `headers` can add per-request values (a session id, `Accept`), but never a credential or a transport framing header (`Authorization`, `X-Api-Key`, `Cookie`, `Host`, `Content-Length` are refused): names and values must be single-line printable ASCII, at most 32 headers. `env` supplies `options`, `state`, `random_id`, `ids` (8 fresh 32-character hex strings) and `now` (Unix seconds) — a module scope gets no entropy and no clock from QuickJS, so a protocol needing per-request values reads them here. |
| `decode(ctx)` | Receives the successful upstream response's `status` and JSON `body`. Return an OpenAI Chat completion object, which the proxy converts back to the client's protocol. For a buffered client receiving `text/event-stream` from the upstream, `ctx.body` is null and `ctx.sse` holds the complete SSE text. The decoder must assemble the completion and reject truncated streams. |
| `stream(ctx)` | Optional; required for streaming. Receives the SSE `event` and `data` string, previous `state` if set, and `eof`. Return `null` or an object with optional `chunk` (an OpenAI Chat chunk) and `state` (a JSON value to pass to the next event). The proxy emits the stream terminator after successful completion. A conversion failure aborts a committed stream without trying another provider. |
| `models(provider, ctx)` | Optional. Return an array of model IDs for the admin probe. `provider.provider` is the configured relay ID and `provider.model_ids` lists the configured models. Alternatively, set `models_path` in the manifest to probe an OpenAI-style model list. The plugin-list `models` capability appears when a `models` hook or valid `models_path` is present. |

Plugin protocols support chat, including requests translated from Responses, Anthropic, or Gemini. They do not handle embeddings, legacy `/v1/completions`, image, or audio requests. Gale sends HTTP requests and retains ownership of circuit breakers and stream commitment. CLI direct probes, `bench`, and `replay` do not run plugins. The Codex subscription plugin uses a dedicated `codexRequest` hook to shape Responses requests; generic OAuth plugins use the manifest above. Neither exposes credentials to JavaScript.
