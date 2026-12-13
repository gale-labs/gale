# 用 AI Agent 把 Magpie 插件迁到 Gale

**安装成功不等于能运行。** Gale 可以下载 npm 包、GitHub 仓库或安装 ZIP，但不会为 OpenCode 插件提供 OpenCode 的运行时，也不会接管应用的登录会话。先判断你要的是请求改写、模型推理，还是某个应用的 Agent 会话。

## 交给 AI Agent

在 Gale 仓库打开编码 Agent。可直接粘贴下方提示词，也可在支持项目 Skill 的 Agent 中调用 `$magpie-to-gale` 并附上同样的输入。Skill 位于 [`.agents/skills/magpie-to-gale/SKILL.md`](../../.agents/skills/magpie-to-gale/SKILL.md)。在别的项目里用时，只需复制该 Skill 目录，并让 Agent 能读取目标 Gale 仓库；不需要复制任何账号凭据。

```text
请把 [Magpie 仓库地址或 npm 包名] 的 [版本或提交] 迁到 [Gale 仓库路径]。
必须保留：[例如：模型别名、响应还原；或正式 API 的模型发现、普通聊天、流式聊天]。

先只读检查源码、入口、许可证和依赖，列出「原行为 / Gale 做法 / 保留、替换或阻塞」。
能用 Gale 内置路由或中转站就只交付配置；否则做成独立插件，不改 Gale 核心。
列出旧选项 → 新选项 → 默认值；把密钥与普通参数分开，不读取我现有的凭据或配置。
鉴权只走服务商公开且允许第三方使用的推理接口。不复刻私有登录、读取桌面令牌、
冒充客户端或绕开额度；如果缺公开接口或宿主不支持授权流程，请说明原因，停止该部分。
用临时配置和本地模拟上游验证，给出安装命令、测试结果及未验证项。
不要发起真实登录、调用计费接口或发布插件。
```

## 怎么判断迁不迁

| 原插件在做什么 | 在 Gale 里怎么处理 |
| --- | --- |
| 改写模型、提示词或事件 | 先看内置路由是否够用。复杂改写可移植为网关钩子，参考 [中间件示例](../../examples/plugins/alias.middleware.js)。 |
| 调用公开、已兼容 OpenAI 或其他 Gale 内置协议的模型服务 | 直接配置中转站；不必为了预设地址单独写 Provider。 |
| 调用公开但非标准的推理接口 | 用 [Provider 示例](../../examples/plugins/example-provider/) 做请求和响应转换。模型列表只有来源可验证时才声明。 |
| 通过第三方 OAuth 调用公开推理接口 | 先核对授权、回调、令牌和推理接口。只有符合 Gale 支持的公共客户端 PKCE 流程时，才使用 [OAuth 示例](../../examples/plugins/example-oauth-provider/)；不是所有 OAuth 都能靠配置适配。 |
| 按桌面应用身份拿订阅模型，或使用带工具调用的应用会话 | 不当成普通模型供应商。没有可用的公开推理接口就标记阻塞；如果有公开 Agent API，把它作为单独集成设计。 |

包入口、钩子签名和配置表单以 [Gale 插件文档](plugins.md) 为准。仅仅把 `package.json` 的入口改名，不能替代宿主 API。迁移表里标明哪些普通参数保留、哪些改名、哪些删除，以及用户是否需要手动填值。普通参数走 `options`，界面可用 `ui.fields`；API Key 在中转站配置中引用环境变量，OAuth 令牌交给 Gale 宿主，不放入插件清单或日志。

## 验收时别碰真实配置

1. 在临时目录设置 `GALE_CONFIG`（配置文件路径）和 `GALE_STATE_DIR`（状态目录），并用独立回环端口启动 Gale。示例：`gale --help` 查看目标版本参数；`gale serve --port 0` 可让系统分配端口。多开时注意 CLI 管理命令应使用同一份配置及该进程的实际端口。
2. 用 `gale plugin add ./ported-plugin --id ported-plugin` 安装，检查包清单默认是 `enabled: false`。先审查源码，再在测试实例中 `gale plugin reload`、`gale plugin options ported-plugin '<JSON对象>'`、`gale plugin on ported-plugin`。Provider 插件启用后才能选择预设，启用并不会自动新增中转站。
3. 请求本地模拟上游，核对到达上游的实际报文与下游收到的结果。中间件至少验证「匹配时改写、不匹配时原样通过」。Provider 至少验证模型发现、普通聊天、声明支持时的 SSE 和失败行为。脚本和文档里只使用假密钥、回环地址或保留示例域名。
4. 在交付物里区分「安装通过」「模拟通过」和「真实登录、模型列表、推理通过」。前两个不能代替第三个。对需真实授权或计费的验证，由操作者审查代码和权限后决定是否执行。

## 可跑通的对照：模型别名中间件

先在临时 Gale 配置中为模拟上游建一个名为 `test-model` 的路由。下面这个固定版本已有 Gale 兼容的入口，不需要重写：

```sh
gale plugin add @magpie-community/middleware-model-map@0.1.2
gale plugin reload
gale plugin options middleware-model-map '{"mapping":{"legacy-coder":"test-model"}}'
gale plugin on middleware-model-map
```

实测：发 `legacy-coder` 时，模拟上游收到 `test-model`，客户端响应仍显示 `legacy-coder`；直接发 `test-model` 则不改写。若只需一个固定别名，还是优先用 Gale 的内置路由。

## WorkBuddy：一个应停止直迁的案例

以 [`@magpie-community/opencode-workbuddy-auth@0.2.70`](https://www.npmjs.com/package/@magpie-community/opencode-workbuddy-auth/v/0.2.70) 为例。Gale 从 npm 下载包后，在临时配置中报 `Plugin package has no JavaScript entry`：该版本声明的是 OpenCode 入口，并未声明 Gale 能识别的插件入口。静态检查也发现实现依赖 Node 的文件系统等 API，因此只补一份 Gale 清单也不够。未执行该包，也未使用真实账号。

[WorkBuddy 官方开放平台](https://open.workbuddy.cn/docs/openapi) 确实支持第三方应用 OAuth，但换票需要注册应用的 `client_secret`；其公开能力包括本地助理、云端任务和 ACP，不是面向第三方的个人订阅模型列表与通用推理 API。[企业版托管 Agent 的接入文档](https://cloud.tencent.com/document/product/1831/140759) 描述的也是会话和 ACP。不能把这些接口当成原插件所需的模型供应商。

如果目标是调用腾讯云公开模型，使用 [TokenHub](https://cloud.tencent.com/document/product/1823/130079) 或适用的 [Coding Plan](https://cloud.tencent.com/document/product/1823/130092) API Key，按所选套餐的接口在 Gale 添加普通中转站；它们不是 WorkBuddy 应用登录的替代凭据。
