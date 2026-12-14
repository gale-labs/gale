# WorkBuddy AI 直连插件 / WorkBuddy AI direct provider

本插件直接连接国际版上游，不需要本地面板。它实现聊天报文转换，包含实验性轮询登录，真实账号签发尚未验证。仅当服务商已授权你的应用调用对应模型接口时使用。示例中的域名和路径来自现有适配器，未核实为面向第三方开放的推理 API。

## 配置

1. 安装本目录并启用插件。侧栏的 **WorkBuddy** 页面可设置默认系统提示词、探测模型列表和用量统计开关。
2. 在 **中转站 → 从插件添加** 选择 **WorkBuddy AI**。保留预设地址，留空 API Key 和自定义请求头，使用登录按钮打开授权地址。
3. 预设模型为 `global:deepseek-v4.1-flash`。插件向国际版发送时去掉 `global:`，客户端看到的模型名保持不变。模型探测返回本地填写的列表，留空则沿用中转站的模型列表。探测成功不代表账号有访问权限。

## 行为与验证

- 上游路径为 `/v2/chat/completions`。已有系统消息优先，首条开发者消息转为系统消息。缺少系统消息时才补默认提示词。
- 上游始终请求流式输出。非流式调用合并正文、思考内容、工具调用和用量，缺少结束原因时报告失败。客户端显式设置的 `stream_options.include_usage` 优先。
- 在仓库根目录运行 `python3 scripts/test_workbuddy_provider.py /path/to/gale`，使用临时配置和本机模拟上游，不会调用真实账号。

## English

This standalone adapter targets the international service. It needs no local panel. Polling sign-in is experimental and has not been verified with a real account. Only use it with provider authorization for the inference endpoint. The existing endpoint has not been verified as a public API for third-party clients.

Enable the plugin and add **WorkBuddy AI** under **Providers → Add from plugin**. Keep the preset URL, leave the API key and custom headers empty, and use the sign-in button. The **WorkBuddy** page controls the fallback system prompt, local model list and usage reporting. A local probe does not verify account access. The preset strips the `global:` prefix upstream and keeps the client-facing model name.

The adapter requests SSE upstream and assembles buffered replies, including reasoning, tool calls and usage. To run the loopback integration test, use `python3 scripts/test_workbuddy_provider.py /path/to/gale` from the repository root.

## 登录排查 / Sign-in troubleshooting

每次使用 Gale 新生成的地址，保持登录框打开，只让一个客户端轮询。若浏览器显示成功但 Gale 一直等待，在 Chrome 网络面板勾选“保留日志”，检查本次 `/login/started` 之后的两个请求。

1. `GET /console/validate/refresh-token` 校验网页会话。
2. `GET /console/auth/login` 由网页发出。仅在本机核对 `state` 与初始链接一致，并检查响应是否重定向或返回非零业务码。若这一步成功但仍是 `11217`，记录时间和请求 ID 供服务商排查。不要分享完整链接、Cookie、令牌或 HAR。

Use a fresh Gale link and one poller. Keep the dialog open. In Chrome Network, preserve the log and check the two browser requests above after `/login/started`. Verify the state locally and check for redirects or business errors. If binding succeeds but polling still returns `11217`, record the time and request IDs for support. Never share full URLs, cookies, tokens or HAR files.
