# Blueprint Agent Runtime

从一个已有工程开始，查看节点和手写实现，向用户展示局部差异，在宿主确认后更新指定文件。这里是独立的 TypeScript 运行时。可从命令行调试，或经标准输入输出接入 Qt 等客户端。它不要求常驻 HTTP 服务，Reader、qbg 和 MCP 均可继续独立运行。

Windows x64 可用[自带 Node.js 的独立运行包](docs/windows.md)，其中列出了构建、许可校验和隔离启动步骤。

## 离线试用

从完整仓库进入 `tools/blueprint-agent`，使用 Node.js 24.18.1 或更高的 24.x，以及 npm 11.16 或更新的 11.x。首次安装需要 npm 仓库或已填充的缓存。无需模型密钥。

```sh
npm ci --ignore-scripts
npm run typecheck
npm run build
npm test
```

这三个 npm 脚本分别先用本包的 TypeScript 从相邻的 [schema-contracts](../schema-contracts) 编译所需的 qbg 模块。无需在该目录安装依赖。生成的 `dist/` 和 `vendor/qbg/` 应放在同一级目录。测试直接执行 TypeScript，使用临时工程、内存替身和本机回环端点。

在 PowerShell 中检查[计数器样例](test/fixtures/counter)，应看到三个可见文件、一个蓝图和两个模块。

```powershell
$project = (Resolve-Path -LiteralPath test/fixtures/counter).Path
node dist/cli.js --help
node dist/cli.js inspect --workspace "$project"
```

指定与工作区互不包含、由本人独占的绝对目录保存会话。以下路径仅为示例，运行前请按本机路径调整。

```powershell
$sessions = 'E:\BlueprintAgentData\sessions'
node dist/cli.js serve --workspace "$project" --sessions "$sessions"
```

服务启动后逐行发送下面两条消息。第一条返回可用方法和事件，第二条正常关闭。进程通信使用 `node dist/cli.js serve`，避免 npm 自身的提示文字进入协议流。命令行也可用 `npm start -- --help` 查看参数。

```jsonl
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":1}}
{"jsonrpc":"2.0","id":2,"method":"shutdown"}
```

要看完整流程，按[计数器场景 A–F](docs/scenarios.md)运行跨进程测试。测试中的本机模型替身按预定顺序调用工具。它可以检查真实源码、审批、差异、写入和重启恢复。真实模型能否自行完成规划仍需另行验收。

## 接入与权限

- **启动和调试**　[命令行](docs/cli.md)说明离线检查、终端对话及恢复。未指定模型时不会请求模型服务。选用 [DeepSeek 或 OpenAI 兼容端点](docs/providers.md) 时需显式指定服务商、模型和完整端点。远程服务须使用 HTTPS。凭据仅由启动者通过进程环境变量 `BLUEPRINT_AGENT_API_KEY` 提供。
- **宿主集成**　[标准输入输出 JSON-RPC v1](docs/protocol.md)定义初始化、会话、提问、审批、取消和错误。启动参数限定授权工程和权限模式。[宿主](src/host.ts)持有会话并处理写入。每次向模型发送请求都需[独立审批](docs/permissions.md)，包括转发工具读取的内容。
- **修改工程**　`ask` 允许本地读取，默认的 `plan` 还允许产生提案。只有 `agent` 模式的宿主能显式批准[已展示的差异](docs/patches.md)。终端对话不会应用提案。工具不能运行任意命令或给自己授权。
- **数据保留**　[本地会话](docs/session.md)以明文保存有限的公开对话，回答可能包含代码。避免粘贴密钥，限制目录访问。发送前核对范围。文件过滤无法识别所有自定义秘密。

## 维护与扩展

[公共契约](src/contracts.ts)定义模型、工具、上下文与事件。[内核和注册示例](docs/runtime.md)说明如何接入 Pi 循环和扩展工具。宿主在每轮任务注入有限的工程索引，再由[工程工具](docs/project.md)按需查找文件、搜索和读取源码。[蓝图工具](docs/blueprint.md)复用 qbg 目录、语义校验及内存编辑。模型收到的所有工程内容均视为不可信数据。

[工作区](docs/workspace.md)检查路径、链接、敏感文件和保护清单。Windows 依赖系统 Windows PowerShell 读取文件属性。审批后仍会复核快照。请避免其他进程在替换的最后时刻同时改名或替换目录。

请求、工具调用、重复次数、上下文和 Token 分别有上限。取消前送达的请求仍可能计费。估算无法代替服务商账单或账户限额。本阶段未接入完整 Qt 工作台，也未开放自主构建和循环修复。后续可先按协议接入审批与差异界面，再单独评估真实服务商的兼容性和成本。

## 依赖及分发

仓库采用 [MIT 许可](../../LICENSE)。执行循环依赖 [Pi Agent Core 与 pi-ai 1.12.0](https://github.com/earendil-works/pi/tree/v1.12.0)，工具参数另用 [Ajv](https://github.com/ajv-validator/ajv) 严格检查。上述直接运行依赖均为 MIT。未引入 Pi Coding Agent 或 TUI。

第三方依赖各自保留原许可。分发时须一并保留项目和各依赖要求的署名、许可文本和通知。随包提供 Node.js 时还要包含对应版本的 Node.js 许可与第三方声明。实际版本和依赖摘要以 [锁文件](package-lock.json) 为准。
