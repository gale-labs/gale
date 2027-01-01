# gale

<p align="center">
  <strong>基于 C++23 与 mcpp 构建的本地高性能 AI 中转站聚合器与多协议网关</strong><br>
  单本地端点 · 故障转移 · 响应头闸门 · 熔断恢复 · 同形报文透传 · 环境变量密钥 · 无头 CLI 与原生桌面控制台
</p>

<p align="center">
  <a href="README_en.md">English</a> | <strong>简体中文</strong>
</p>

---

## 界面预览

| 概览（实时遥测与流量趋势） | 中转站管理 |
|---|---|
| ![Gale Overview](docs/assets/overview.png) | ![Gale Providers](docs/assets/providers.png) |

| 插件市场（动态索引、国内镜像与在线更新） |
|---|
| ![Gale Plugins](docs/assets/plugins.png) |

---

## 什么是 gale？

`gale` 是一个面向个人开发者的本地 AI 网关。它对外提供统一的本地端点（默认 `http://127.0.0.1:8787`），对内根据你配置的策略将请求分发至各个上游模型中转站与官方 API。它是单用户工具：同一把 `server.api_key` 保护模型与管理接口，不提供账户、权限组或配额分发。

将支持自定义 API 地址、且协议匹配的 AI 客户端、编程扩展或 Python/Node.js SDK 指向 `gale`，即可集中配置模型别名、候选上游、限流与故障转移策略。具体客户端和厂商扩展仍需按场景验证；价格来自你填写的价目表，不会自动获取官方账单。

```text
┌──────────────┐        ┌──────────────────────────────────────────────┐        ┌─────────────────────┐
│ 客户端        │  ───▶  │  gale :8787                            │  ───▶  │ 中转站 A (优先/官方) │
│ (Cursor/     │  ◀───  │                                              │  ◀───  │                     │
│  Claude/     │        │  多协议适配 · 响应头闸门 · 熔断自愈保护        │        ├─────────────────────┤
│  OpenAI SDK) │        │  流式转发 · 模型价目表 · 请求遥测           │  ───▶  │ 中转站 B (低价/备用) │
└──────────────┘        └──────────────────────────────────────────────┘  ◀───  └─────────────────────┘
```

---

## 安装

`gale` 有两种形态，共用同一份配置和同一套核心：

| 形态 | 适合谁 | 长什么样 |
|---|---|---|
| **桌面应用** | 日常自己用 | 双击图标 → 自动起网关 + 打开原生控制台窗口 → 驻留系统托盘 |
| **命令行网关** | 服务器 / 脚本 / 容器 | `gale serve` 前台运行，供 systemd、Docker 或其他程序调用 |

**桌面应用**：到 [GitHub Releases](https://github.com/gale-labs/gale/releases) 下载对应平台的文件。

| 平台 | 文件 |
|---|---|
| macOS (Apple Silicon, 14+) | `gale-<版本>-macos-arm64-app.zip` |
| Windows (x86_64) | `gale-<版本>-windows-x86_64-setup.exe` |
| Linux (x86_64) | 推荐 `gale-<版本>-linux-x86_64.tar.xz`（若提供）；兼容保留 `gale-<版本>-linux-x86_64.tar.gz` 与旧版下载名 |

macOS 未做公证，首次打开前执行 `xattr -dr com.apple.quarantine /Applications/gale.app`。
Linux 归档要整目录保留（`gale-desktop` 依赖 `lib/desktop/` 下的 loader 与共享库），CLI 要求 glibc 2.38+，托盘需要 StatusNotifierWatcher；没有托盘时关窗即退出进程。

**命令行网关**：

```bash
# Linux / macOS，装到当前用户目录（去掉 --prefix 则装到 /usr/local）
curl -fsSL https://raw.githubusercontent.com/gale-labs/gale/main/scripts/install.sh | bash -s -- --prefix ~/.local

# Docker
docker pull ghcr.io/gale-labs/gale:latest && docker compose up -d

# 从源码编译
mcpp build --workspace --release
```

**关掉窗口不等于关掉网关**：窗口只是隐藏，网关继续服务；要真正停止，用托盘菜单的 **退出**。桌面应用不会自己注册开机自启，需要时显式执行 `gale-desktop --autostart`，它只写用户级位置（Linux `~/.config/autostart`、macOS `~/Library/LaunchAgents`、Windows 启动文件夹），可手工删除、无需提权。

Windows 命令行安装、systemd / launchd 服务、Nginx 反向代理、升级与卸载等其余方式见[部署与运维指南](docs/zh/deployment.md)；桌面应用的启动参数与托盘行为见 [`desktop/README.md`](desktop/README.md)。

---

## 3 步极速上手

### 第 1 步：启动网关

**装了桌面应用**：双击图标即可。网关会在同一进程内启动，控制台窗口直接打开，图标进入托盘。

**装的命令行版本**：
```bash
gale serve
```
> 网关默认监听 `http://127.0.0.1:8787`。**仅当配置文件不存在时**，桌面应用会在监听前显示密钥引导页（包括 `--quiet` 启动）。交互式 `gale serve` 会隐藏密钥输入，直接回车可跳过。命令行使用 `--quiet` 或非交互启动时不提示，默认不设密钥。Linux/macOS 配置默认位于 `~/.config/gale/config.json`，Windows 位于 `%APPDATA%\gale\config.json`。

> **本地网关密钥**只保护 gale 的模型接口与管理接口，不是上游中转站 API Key。在引导界面点击「生成密钥」后，先点「复制密钥」留存，再点「保存并启动」；保存后会以明文写入 `config.json` 的 `server.api_key`。引导界面不能输入 `${VAR}` 引用（密钥不能以 `$` 开头），需要环境变量引用时请手工编辑配置文件。跳过则保持未设置，本机模型与管理接口将不鉴权，请只在可信环境这样做。

### 第 2 步：在桌面控制台里配置中转站

装了桌面应用，控制台窗口已经开着。只用 CLI 的话，配置可以全部用命令完成（见本节末尾）。

在原生控制台中，你可以：
- **界面化增删中转站**：输入上游名称、Base URL、API Key（支持环境变量占位符 `${KEY}`）、协议类型（OpenAI / Anthropic / Gemini / Azure / Vertex / Bedrock / Ollama）；
- **配置计费与模型定价**：可设定全局默认输入/输出单价，更支持**为每个模型单独指定单价**；
- **管理路由与映射**：指定请求模型（如 `gpt-4o`）优先使用哪个站，并在失败时自动切到备用站；
- **一键连通性探测**：即时测试各个上游中转站的连通性与可用模型。

> *偏好命令行的用户也可以完全通过 CLI 完成配置：`gale providers add <id> --base-url <url> --key-env <VAR>`。*

Token 数以 `K/M/B/T` 简写（`B` 为十亿）。在总览、模型表、中转站指标或日志中，悬停或键盘聚焦带点状下划线的数字即可查看总计、输入与输出的千分位完整值；点击可固定展开，手机上点按查看。每行的复制按钮提供不带逗号的整数。按 Esc、关闭按钮或点击外部收起浮层；键盘可用 Tab 或下方向键进入浮层操作。

### 第 3 步：发送测试请求
```bash
# 输入本地网关密钥（隐藏输入，不写入 shell 历史）；若启动时跳过了密钥，可去掉 Authorization 行
read -rs -p "Gateway key: " GALE_API_KEY && echo
curl http://127.0.0.1:8787/v1/chat/completions \
  -H "Content-Type: application/json" \
  -H "Authorization: Bearer $GALE_API_KEY" \
  -d '{"model":"gpt-4o","messages":[{"role":"user","content":"Hello!"}]}'
```
看到模型应答，说明网关已成功调度并完成了中转！

---

## 常用客户端与 AI 工具接入指南

**Pi、Codex、Claude Code、OpenCode**：在桌面端打开 **概览 → 客户端接入 → 配置编程客户端**，选择模型，检查文件后写入。Pi 和 OpenCode 支持一次添加全部具体模型。CLI 可用 `gale harness pi --all-models --dry-run` 预览，去掉 `--dry-run` 写入。已有文件会先备份，网关密钥需在客户端环境中单独设置。详见[配置编程客户端](docs/zh/cli.md#配置编程客户端)。

下表是支持自定义地址时的接入参考，不是所有客户端版本均通过实测的保证。设置了 `server.api_key` 时必须填写它；只有本地访问密钥为空时才可填任意占位符。

| 客户端 / 工具 | 端点类型 | Base URL / 接口地址 | API Key 说明 |
|---|---|---|---|
| **Cursor** | OpenAI 兼容 | `http://127.0.0.1:8787/v1` | 填任意字符或 `server.api_key` |
| **VS Code (Continue)** | OpenAI / Anthropic | `http://127.0.0.1:8787/v1` | 填任意字符或 `server.api_key` |
| **VS Code (Cline / Roo Code)** | OpenAI Compatible | `http://127.0.0.1:8787/v1` | 填任意字符或 `server.api_key` |
| **支持自定义地址的 Anthropic SDK / 工具** | 原生 Anthropic | `http://127.0.0.1:8787` | `/v1/messages`；依客户端支持配置 |
| **NextChat / Chatbox** | OpenAI 兼容 | `http://127.0.0.1:8787` | 填任意字符或 `server.api_key` |
| **沉浸式翻译 / Cherry Studio** | OpenAI 兼容 | `http://127.0.0.1:8787/v1` | 填任意字符或 `server.api_key` |
| **Python / Node.js SDK** | OpenAI 官方库 | `http://127.0.0.1:8787/v1` | 参见下文代码示例 |

### Python OpenAI SDK 示例
```python
from openai import OpenAI

client = OpenAI(
    base_url="http://127.0.0.1:8787/v1",
    api_key="none",  # 若 server.api_key 为空则可填任意非空字符串
)

response = client.chat.completions.create(
    model="gpt-4o",
    messages=[{"role": "user", "content": "你好！"}],
    stream=True,
)
for chunk in response:
    print(chunk.choices[0].delta.content or "", end="")
```

### Continue (VS Code 扩展) `config.yaml` 示例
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

## 灵活计费与按模型价格管理

在大模型调用中，不同中转站、同一中转站下的不同模型（如 `gpt-4o` 与 `gpt-4o-mini`，或 `claude-3-5-sonnet` 与 `claude-3-5-haiku`）价格往往差异极大。

`gale` 提供了细粒度的**全局兜底定价**与**特定模型独立定价**机制：
- **全局默认单价**：在中转站上配置 `price_in_per_million` 与 `price_out_per_million`，作为该中转站所有模型的基准单价；
- **按模型单独定价 (`model_prices`)**：可为该站下的特定模型单独设置输入/输出单价；未单独配置的模型自动回退到全局默认单价；
- **最便宜路由策略 (`routing_policy: "cheapest"`)**：根据当前模型在各候选中转站的已配置单价排序，不自动获取账单；会话亲和优先。
- **平均分流策略 (`routing_policy: "round_robin"`)**：平级中转站轮换首选；显式配置的同站模型回退链保持连续。`providers[].models` 仅是目录，不会隐式更换模型。
- **可视化设置**：在桌面应用的「中转站」页为模型填写单价，结合上游报告的用量查看费用估算；未上报/未填价的部分不计入。

---

## 核心特性深析

- **响应头闸门 (Header Gate)**：向客户端提交响应前发生超时、网络故障、429 或可重试 5xx 时尝试后续候选；一旦响应开始下发，不再切换上游，避免拼接两个回答。
- **多协议网关与同形报文透传**：**入站**支持 OpenAI、Claude Messages、Google Gemini 与 OpenAI Responses；**出口**支持 `openai`、`azure`、`anthropic`、`gemini`、`vertex`、`bedrock`、`ollama`、`openai_responses`。同报文形态不做协议转换，但路由/校验仍解析请求、SSE 使用有界队列；不是全链路零解析或零拷贝。
- **本地应答缓存**：对**非流式**请求提供本地精准匹配缓存（TTL + LRU 淘汰），命中直接从内存秒返，不消耗上游 token，真金白银省钱。
- **中转站侧频控与熔断保护**：支持每中转站设置在途并发上限与 RPM 限制。达到上限的节点自动跳过尝试下一个，避免打崩上游；连续失败自动熔断并在冷却后探针探测自愈。
- **密钥引用与脱敏**：支持 `${OPENAI_API_KEY}` 引用，保存保留原始引用，管理接口隐藏已保存的专用凭据。允许用户直接保存明文密钥，因此不承诺所有配置/日志“零泄露”。上游重定向默认拒绝，请填写最终 Base URL。
- **双前端协同**：
  - **CLI 命令行**：支持前台运行、`tail -f` 风格实时日志跟踪、状态看板与环境体检 (`doctor`)；
  - **桌面控制台**：基于 HuxerUI 的原生窗口，概览、中转站、路由、日志、插件与设置全在其中；进程内直连网关，不经浏览器。

---

## 常用 CLI 命令速查

```bash
gale serve                 # 启动前台网关代理服务（默认端口 8787）
gale status                # 查看当前网关状态与健康看板
gale logs -f               # 实时跟踪请求日志（类似 tail -f）
gale doctor                # 运行环境、网络连通性与配置深度体检
gale models                # 查看聚合后对外提供的所有模型与路由拓扑
gale providers list        # 列出所有已配置的上游中转站
gale providers add <id>    # 添加新中转站（支持 --model-price 等参数）
gale routes add <model>    # 配置显式模型路由与候选链路
gale bench --model gpt-4o  # 对比各中转站在同一模型上的真实延迟与费用
gale config validate       # 深度校验配置文件的正确性与安全性
```

### 桌面应用（托盘版）

`desktop/` 是 gale 的桌面形态：网关在**同一进程内**启动，控制台是 HuxerUI 原生窗口，程序驻留系统托盘。托盘菜单只有 **显示窗口** 与 **退出** 两项；关窗只是隐藏，**退出**才停止网关。

```bash
mcpp build -p desktop
./target/*/*/bin/desktop/gale-desktop
```

自启动是可选的，默认不写入，需要时显式执行 `gale-desktop --autostart`（`--no-autostart` 移除，`--autostart-status` 查询）。参数、跨平台实现与限制见 [`desktop/README.md`](desktop/README.md)。

---

## 详细专题文档导航

| 专题文档 | 内容概述 |
|---|---|
| [**配置文件与密钥管理**](docs/zh/configuration.md) | 完整 JSON 字段表、多模型定价、安全占位符语法与热重载 |
| [**部署与运维指南**](docs/zh/deployment.md) | 一键脚本参数、systemd 系统/用户服务、macOS launchd、Docker 与 Nginx 反代 |
| [**路由与故障转移机制**](docs/zh/routing-failover.md) | 候选链推导、响应头闸门原理、会话粘性、熔断器状态机 |
| [**接口与协议规范**](docs/zh/protocols-api.md) | 各种客户端端点、上游协议适配、同协议直通与 Admin API |
| [**插件**](docs/zh/plugins.md) | Magpie 风格的 JavaScript 中间件、Provider 预设与插件管理 |
| [**命令行工具 (CLI) 手册**](docs/zh/cli.md) | 所有 CLI 子命令参数、实时看板监控与脚本自动化 |
| [**环境变量参考手册**](docs/zh/environment.md) | 系统环境变量完整列表及跨平台路径解析 |

---

## 贡献与源码构建

Gale 使用 C++23。虚拟工作区包含三个成员：`core`（库）、`cli`（命令行）、`desktop`（桌面应用）。

- [xlings](https://github.com/openxlings/xlings) 是包管理器，用于安装编译工具链和依赖包。Windows CI 也用它安装 mcpp。
- [mcpp](https://github.com/mcpp-community/mcpp) 是 C++ 构建工具，负责解析工作区依赖、编译和运行测试。

直接使用发布版无需安装这两个工具。

```bash
# 全量构建（三者都构建）
mcpp build --workspace

# 只构建无界面部分，跳过图形依赖
mcpp build -p core -p cli

# 运行全套单元测试
mcpp test -p core
mcpp test -p cli
mcpp test -p desktop
```

> `desktop` 依赖 HuxerUI，会连带编译 GLFW / OpenGL / freetype / libpng / glib。只改核心逻辑时用 `-p core -p cli` 能省下几分钟。

## 开源许可

感谢 [LINUX DO 社区](https://linux.do/) 对 Gale 项目的关注与支持。

本项目采用 [Apache-2.0 License](LICENSE) 协议开源。
第三方依赖及其许可证详见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。
