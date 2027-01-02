# 命令行工具 (CLI) 手册

`gale` 命令行工具提供服务前台运行、实时健康状态查看、日志跟踪跟踪、上游中转站与路由规则管理，以及环境体检等完整功能。

---

## 目录

- [全局选项 (Global Options)](#全局选项-global-options)
- [子命令概览](#子命令概览)
- [服务运行 (`serve`)](#服务运行-serve)
- [状态监控 (`status`)](#状态监控-status)
- [日志跟踪 (`logs`)](#日志跟踪-logs)
- [环境体检 (`doctor`)](#环境体检-doctor)
- [模型列表 (`models`)](#模型列表-models)
- [中转站管理 (`providers`)](#中转站管理-providers)
- [路由管理 (`routes`)](#路由管理-routes)
- [配置工具 (`config`)](#配置工具-config)

---

## 全局选项 (Global Options)

全局选项位于子命令之前或之后均可解析：

```bash
gale [OPTIONS] <SUBCOMMAND>
```

| 选项 | 简写 | 说明 |
|---|:---:|---|
| `--config <path>` | | 指定配置文件路径（默认读取 `$GALE_CONFIG` 或系统默认配置路径） |
| `--lang <auto\|zh\|en>` | `-l` | 指定输出语言（默认跟随系统） |
| `--json` | | 以标准机器可读的 JSON 格式输出结果（适合自动化脚本与监控采集） |
| `--no-color` | | 强制禁用控制台 ANSI 彩色输出 |
| `--quiet` | `-q` | 静默模式，仅输出关键信息与错误 |
| `--version` | `-V` | 输出版本号并退出 |
| `--help` | `-h` | 打印命令帮助信息 |

---

## 子命令概览

| 子命令 | 说明 |
|---|---|
| [`serve`](#服务运行-serve) | 在前台启动代理服务 |
| [`status`](#状态监控-status) | 查看当前正在运行的 gale 实例状态看板 |
| [`logs`](#日志跟踪-logs) | 跟踪查看代理请求历史与实时日志流 |
| [`doctor`](#环境体检-doctor) | 对配置文件、环境变量和上游连通性进行全面体检 |
| [`models`](#模型列表-models) | 查看当前支持的逻辑模型及各自的候选上游链路 |
| [`providers`](#中转站管理-providers) | 列出、添加、测试、启用或禁用上游中转站 |
| [`routes`](#路由管理-routes) | 列出、添加、删除、启用或禁用模型路由规则 |
| [`config`](#配置工具-config) | 查看路径、打印内容、生成模板、校验、迁移或整体导入导出配置文件 |
| [`bench`](#基准对比-bench) | 同一个问题发给所有可服务该模型的中转站，对比延迟与花费 |
| [`replay`](#请求重放-replay) | 把保存的请求体发给指定中转站或策略首选站重放 |

---

## 服务运行 (`serve`)

在前台启动 HTTP 代理服务：

```bash
gale serve [OPTIONS]
```

### 选项
- `--host <ip>`：临时覆盖配置文件中的监听地址（例如 `0.0.0.0`）；
- `--port <port>`：临时覆盖监听端口（例如 `9000`）；
- `--tls-cert <path>` / `--tls-key <path>`：临时覆盖 HTTPS 证书链与未加密私钥绝对路径；两项必须同时有效。
- `--persist` / `--no-persist`：本次运行是否将计数器与请求日志持久化到状态目录（不指定则沿用配置文件）；
- `--force`：即使配置校验存在错误也强制启动；
- `--print-config`：启动前在控制台打印解析后的配置结构；
- `--check`：仅加载并校验配置，不绑定端口直接退出。

> 若目标端口上已有实例在监听，`serve` 会拒绝启动并报出占用者与 pid（原因见[环境变量参考](environment.md)）：两个实例共享同一端口时，请求会被内核随机分流，统计数据与路由配置都将变得不可解释。

**示例**：
```bash
# 启动在默认 8787 端口
gale serve

# 启动并绑定指定端口
gale serve --port 8080 --host 0.0.0.0

# 一次性运行，不在磁盘留下任何遥测
gale serve --no-persist
```

---

## 状态监控 (`status`)

查询并展示当前正在运行的代理实例的运行快照：

```bash
gale status [OPTIONS]
```

### 选项
- `--json`：输出完整状态快照，并附 `reachable` / `url` 管理字段。动态看板请使用桌面控制台 `gale-desktop`；CLI 没有 `--live` / `--interval`。

**控制台展示信息**：
- 运行时间 (Uptime)、活动请求数 (Active Requests)；
- 累计请求数、成功率、平均响应延迟；
- 中转站健康状态矩阵（熔断状态、连续失败数、累计请求数）；
- 路由表拓扑概览。

---

## 日志跟踪 (`logs`)

从运行中的服务内存环形缓冲区拉取最近的请求日志：

```bash
gale logs [OPTIONS]
```

### 选项
- `-f, --follow`：持续轮询并实时输出新产生的日志（类似 `tail -f`）；
- `--limit <n>`：最多拉取的日志条数（默认 50 条）；
- `--since <id>`：拉取指定序号之后的增量日志；
- `--level <info|warn|error>`：按日志级别过滤输出。

**示例**：
```bash
# 实时跟踪警告和错误日志
gale logs --follow --level warn
```

---

## 环境体检 (`doctor`)

对整个系统的运行环境与配置进行深度体检，输出诊断报告：

```bash
gale doctor
```

**体检项包括**：
1. **配置文件语法**：格式是否合法、各节点 ID 是否唯一、URL 是否有效；
2. **环境变量展开**：检查配置中引用的 `${VAR}` 在当前环境中是否存在对应值；
3. **上游连通性与延迟**：主动向各个已启用的中转站发送网络探测，测量 TLS 握手与响应时间；
4. **模型支持扫描**：自动探测上游中转站声明的模型是否可用；
5. **安全合规检查**：公网监听时是否开启了 API Key 鉴权保护。

---

## 模型列表 (`models`)

列出当前聚合器对外提供的所有逻辑模型：

```bash
gale models [OPTIONS]
```

### 选项
- `-a, --all`：当开启自动透传时，额外输出各中转站声明的所有物理模型。

输出表格展示：
- 模型逻辑名称 (Model ID)；
- 路由来源（显式路由 / 自动透传）；
- 优先尝试的候选站与兜底故障转移链路。

## 路由解释 (`explain`)

查看运行中实例对指定模型采用的候选顺序和排序依据，不会发送上游请求：

```bash
gale explain <model>
gale --json explain <model>
```

结果包含候选中转站、上游模型名、权重、熔断状态和当前路由策略。预览不会推进加权轮询状态；未提供具体会话，因此不包含会话亲和调整。

---

## 中转站管理 (`providers`)

管理配置文件中的上游中转站：

### 1. 列出所有中转站
```bash
gale providers list
```

### 2. 测试中转站连通性
```bash
gale providers test <provider-id>
```

### 3. 添加新中转站
```bash
gale providers add <id> \
  --base-url https://api.deepseek.com/v1 \
  --name "DeepSeek 官方" \
  --key-env DEEPSEEK_API_KEY \
  --priority 10 \
  --model deepseek-chat \
  --model deepseek-reasoner
```
**关键参数**：
- `--key <literal>`：直接存入明文静态密钥；
- `--key-env <VAR>`：以安全占位符 `${VAR}` 格式写入配置文件；
- `--key-stdin`：从终端标准输入安全交互式读取密钥；
- `--protocol <openai|anthropic|gemini|openai_responses|azure|vertex|bedrock|ollama>`：指定上游协议规范；
- `--api-version <v>`：Azure 的 `api-version` 查询值，或 Vertex 的 API 版本段；
- `--region <r>`：Bedrock 的 AWS 区域（**必填**），或 Vertex 的位置；
- `--project <p>` / `--credentials-file <path>`：Vertex 的项目 ID 与 service-account JSON 路径（都**必填**）；
- `--aws-access-key <k>` / `--aws-secret-key <k>` / `--aws-session-token <t>`：Bedrock 的 SigV4 凭据（前两项**必填**），支持 `${VAR}` 引用且只在签名瞬间解析；
- `--max-concurrent <n>` / `--rpm <n>`：**中转站侧**保护上限，约束的是 gale 自己往这个站发多少（0 表示不限）。满站会被跳过并尝试下一个候选，而不是判定为故障；
- `--price-in <n>` / `--price-out <n>`：该中转站默认的输入 / 输出每百万 token 单价（美元，0 表示不填/不计入）；
- `--model-price <model=in:out|model=price>`：为特定模型单独设置差异化单价（可重复指定），例如 `--model-price gpt-4o=2.5:10.0 --model-price gpt-4o-mini=0.15:0.60`。未单独配置的模型回退到默认单价；
- `--group <name>`：为中转站打上逻辑分组标签（可重复指定，多对多标签），供路由规则中的 `@group` 按组选站与故障转移。

> 协议专属字段不是"填了也无所谓"：校验器会检查 Vertex 的 `project`/`credentials_file` 与 Bedrock 的 `region`/AWS 凭据，缺失时直接报错——一个签不出名的请求到上游只会变成 401，而那时的报错信息指向错误的方向。

### 4. 管理中转站分组
```bash
gale providers groups <provider-id> --add primary --add fast
gale providers groups <provider-id> --remove fast
gale providers groups <provider-id> --clear
```

### 5. 启用 / 禁用中转站
```bash
gale providers enable <provider-id>
gale providers disable <provider-id>
```

### 6. 删除中转站
```bash
gale providers remove <provider-id>
```

---

## 路由管理 (`routes`)

管理模型名称到中转站候选链的显式映射规则：

### 1. 列出所有路由
```bash
gale routes list
```

### 2. 添加或更新路由
```bash
# 将 gpt-4o 路由到 openai-official，并以 backup-relay 兜底
gale routes add gpt-4o \
  --target openai-official:gpt-4o-2024-08-06 \
  --target backup-relay

# 支持通配符、* 模型捕获映射、按分组（@group）、转发到另一条路由（route:<name>）及局部策略覆盖
gale routes add "claude-*" \
  --policy round_robin \
  --target "@anthropic-pool:claude-*|fastest" \
  --target "azure-ai:claude-*-azure" \
  --target "route:claude-fallback"
```

### 3. 启用 / 禁用路由
```bash
gale routes enable gpt-4o
gale routes disable gpt-4o
```

### 4. 删除路由
```bash
gale routes remove gpt-4o
```

---

## 配置工具 (`config`)

管理与验证配置文件本身：

```bash
# 输出当前解析出的配置文件绝对路径
gale config path

# 在控制台打印当前磁盘上的配置文件原始内容
gale config show

# 在默认路径生成包含示例的初始配置文件
gale config init
# 若文件已存在，使用 --force 强制覆盖：
gale config init --force

# 校验当前配置文件合法性并输出诊断清单
gale config validate

# 把旧版 schema 的配置改写到当前 schema（加载时已在内存中迁移，这条命令是把它写回磁盘）
gale config migrate

# 导出整份配置（含引用形式的密钥，绝不解引用），省略文件或写 `-` 输出到标准输出
gale config export backup.json
gale config export - > backup.json

# 加载整份配置，或只把文件里点名的中转站/路由合并进当前配置
gale config load backup.json
gale config load new-relays.json --merge
# 只校验并报告，不写入
gale config load backup.json --dry-run
```

**关于 schema 迁移**：`schema` 字段记录配置结构版本。加载时会把旧版文档迁移到当前版本，并在 `config migrate` 里逐条报告改了什么：schema 1→2 把 `openai_compatible` / `openai_chat` 归一为 `openai`；schema 2→3 移除分发时代的字段（`clients`、`server.language`、`server.ui_scale`、`providers[].groups`），并逐条说明丢弃了什么。反过来，**来自更新版本 gale 的配置会被拒绝加载**，而不是"读进来、丢掉不认识的字段、下次保存时写没"——后者才是真正的静默损坏。

**关于 `--merge`**：按 id 合并。文件里点名的中转站和路由会替换同名的既有条目，其余保持不动。这正是"把我手上这份配置里再加三个中转站"这种操作，整文件替换表达不了。

---

## 基准对比 (`bench`)

把**同一个问题**发给所有可服务该模型的中转站，用来回答"哪家更快、哪家更贵"：

```bash
gale bench --model gpt-4o
gale bench --model gpt-4o --runs 3 --json
```

| 选项 | 说明 |
|---|---|
| `--model` | 要对比的模型（必填）；候选按路由策略顺序展开 |
| `--prompt` | 发送的内容（默认一句话短问） |
| `--runs` | 每个中转站发几次（默认 1） |
| `--timeout` | 单次超时（秒，默认 30） |
| `--max-tokens` | 请求的 `max_tokens`（默认 16） |
| `--json` | 以 JSON 输出（全局标志） |

> ⚠️ **这会真的发请求并真的花钱**：每个可用中转站各发 `--runs` 次。表格给出 状态 / 平均延迟 / 最快一次 / token 数 / 估算花费，并在末尾给出"最快"与（已填价目表时）"最便宜"。未填价格的中转站花费列显示 `—`。

**脚本调用**：使用 `--json`，从标准输出读取 JSON，费用警告写入标准错误。用 Python 捕获输出时，建议指定 `subprocess.run(..., capture_output=True, text=True, encoding="utf-8")`，避免 Windows 按本地代码页解码时无法识别表格中的 `→` 等字符。

## 请求重放 (`replay`)

把一份保存好的请求体重新发出去，用来回答"**这一个**请求会发生什么"——默认走**路由策略的首选站**，也可以指定站：

```bash
# 看策略会把它发给谁、结果如何
gale replay --file request.json

# 指定中转站，并打印回答正文
gale replay --file request.json --provider openai-official --show
```

请求体从文件读取是刻意的：日志里的报文已被截断并脱敏，拿它重放会发出**与原请求不同**的请求，比不重放更糟。

| 选项 | 说明 |
|---|---|
| `--file` | 请求体文件（`chat` / `responses` / `anthropic` / `gemini` JSON，必填） |
| `--protocol` | 请求协议：`auto`、`chat`、`responses`、`anthropic` 或 `gemini`（默认 `auto`） |
| `--provider` | 指定中转站；省略则用路由策略的首选 |
| `--model` | 覆盖请求体里的模型名 |
| `--timeout` | 单次超时（秒，默认用中转站自己的配置） |
| `--show` | 打印回答正文（保留或转换回 `--protocol` 形状） |
| `--json` | 以 JSON 输出（全局标志） |


## 配置编程客户端

桌面端打开**概览 → 客户端接入 → 配置编程客户端**。从网关模型列表选择一个模型，或手动输入具体 ID。Pi 和 OpenCode 有多个可选模型时，还可以打开**全部模型**。确认客户端配置文件路径，点**检查文件**预览，再点**写入文件**。重启客户端加载配置。

运行一次命令，把 Gale 模型加入客户端持久配置。之后按原来的方式启动客户端即可。

```bash
gale harness pi --model deepseek-flash
gale harness codex --model gpt-5.2
gale harness claude --model claude-sonnet-4-6
gale harness opencode --model deepseek-flash

# 先预览，再一次导入全部模型（Pi 也支持）
gale harness opencode --all-models --dry-run
gale harness opencode --all-models
```

Pi 和 OpenCode 的 `--all-models` 与 `--model` 二选一。CLI 读取当前 Gale 配置中已启用的路由名，桌面端读取 `/v1/models`。两者都跳过通配符、去重，只补充模型，不删除已有选项。整批只写一次文件；没有具体模型时不写入。只有通配路由时，请用 `--model` 指定能匹配该路由的实际 ID。`--json` 的 `models` 列出所选 ID，单模型模式还会填充 `model`，批量模式下 `model` 为空字符串。

Pi 在 `models.json` 中保留已有模型并加入 `gale/<模型 ID>`，OpenCode 在模型选择器中加入同名目标。Codex 把 Gale 设为当前中转站并选择指定模型。Claude Code 更新网关地址和默认模型，并启用网关模型发现。用 `--file` 指定其他配置文件，或用 `--dry-run` 先检查。支持 OpenCode 的 JSONC 文件，已含 v1 `provider` 的配置会沿用 v1，创建 v1 文件可传 `--legacy`。

现有文件会先备份。写回可能整理格式或去掉注释，原文保存在备份中。启用网关鉴权时，在客户端环境中设置 `GALE_API_KEY`。Claude Code 使用 `ANTHROPIC_AUTH_TOKEN`，请确保它是 Gale 的密钥，且没有同时设置其他 Anthropic 凭据。命令不会写入真实密钥。

如果只想临时接入，可在桌面端的**客户端接入**卡片切换 OpenAI、Claude Code 或 cURL，复制地址或示例，不改客户端文件。启用鉴权时，先在当前终端设置 `GALE_API_KEY`；Claude Code 示例会用它设置 `ANTHROPIC_AUTH_TOKEN`。没有具体路由时，将示例中的 `MODEL_ID` 换成实际模型名。

### 从 models.dev 补全模型信息

配置 Pi 或 OpenCode 时，打开**从 models.dev 自动填充**，再点**检查文件**。预览会显示匹配数量和将要补充的字段。CLI 使用 `--models-dev`：

```bash
gale harness pi --model gpt-4o --models-dev --dry-run
gale harness opencode --all-models --models-dev --dry-run
```

核对后去掉 `--dry-run` 写入。Gale 按客户端格式补充显示名、上下文窗口、最大输出、推理与输入能力、参考价格等，不改变模型 ID。完全未改动的 Gale 默认模型模板可直接升级；已有自定义条目只补缺失字段。未匹配的新模型沿用普通导入的默认值。OpenCode v1 也支持；Claude Code 和 Codex 只设置默认模型，不使用目录。

此功能默认关闭。开启后从 `https://models.dev/api.json` 下载公开目录，在本机按 ID 精确匹配，不向 models.dev 发送中转站地址、密钥或模型列表。支持 `openai/gpt-4o` 等带厂商前缀的 ID；同名模型优先采用可识别的原厂条目，无法区分时跳过，不猜测自定义别名。进程内缓存一小时。离线使用可把 `GALE_MODELS_DEV_FILE` 指向已下载的 `api.json`。目录加载失败时不会写入文件，可关闭自动填充后重试。

### 恢复客户端配置

在同一个窗口选择客户端和配置文件，点**恢复备份…**，从列表里选备份（按修改时间从新到旧），核对目标路径后点**确认恢复**。恢复会替换整个文件，包括接入后手动编辑的部分；Gale 会先备份当前版本，便于撤销。多次接入后，最近的备份不一定是最初的版本。

```bash
gale harness pi --restore --dry-run       # 只看来源和目标，不写文件
gale harness pi --restore                 # 恢复最近的备份
gale harness pi --restore --from /path/to/models.json.gale-backup-012345abcdef
```

四种客户端均可离线使用 CLI 恢复，无需指定模型。自定义配置路径时仍需传 `--file`。只能使用同目录内匹配该文件名的 Gale 备份。首次接入新建的文件没有旧版本，不会被自动删除。备份可能含原客户端凭据，请勿公开分享。
