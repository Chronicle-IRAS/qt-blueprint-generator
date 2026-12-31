# Blueprint Agent 命令行调试

在 `tools/blueprint-agent` 使用 Node.js 24.18.1。安装锁定依赖并执行 `npm run build` 后，可直接在 PowerShell 运行以下命令。示例使用包内计数器和独立的临时会话目录。切换工程时请使用两个互不包含的绝对路径。

## 离线检查

```powershell
$project = (Resolve-Path -LiteralPath 'test/fixtures/counter').Path
$sessions = Join-Path ([System.IO.Path]::GetTempPath()) ("blueprint-sessions-" + [guid]::NewGuid())
node dist/cli.js --help
node dist/cli.js inspect --workspace "$project"
node dist/cli.js serve --workspace "$project" --sessions "$sessions"
```

`inspect` 只输出一行 JSON，包含可见文件数、目录、蓝图及模块路径样本、状态摘要和截断标记。它不创建会话，不读取模型密钥，也不向外部发送工程数据。

`serve` 通过标准输入输出收发逐行 JSON-RPC 消息。标准错误留给诊断。省略服务商时可以创建、恢复、关闭离线会话，模型请求返回 `MODEL_REQUIRED`。例如，按行发送以下消息可检查协议并关闭服务。

```jsonl
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":1}}
{"jsonrpc":"2.0","id":2,"method":"shutdown"}
```

如需自动演练分析计数器、预览差异、审批写入和重启恢复，请按[离线计数器场景](scenarios.md)运行测试。测试会自行启动本地模拟服务，无需另行配置端点。

## 终端对话

以下示例假设测试者已在本机运行**不会转发请求**的 Chat Completions 模拟服务，并且没有向子进程传入 `BLUEPRINT_AGENT_API_KEY`。程序不会启动模拟服务。

```powershell
node dist/cli.js prompt --workspace "$project" --sessions "$sessions" --provider openai-compatible --endpoint http://127.0.0.1:8080/v1/chat/completions --model local-test --stream off --max-requests 3
```

1. 记下启动时的 `sessionId`。输入一行任务文字，按回车提交。要继续上次对话，用相同配置启动并追加 `--resume <sessionId>`。
2. 每次请求都会列出目标来源、服务商、模型、权限模式 `mode`、审批截止时间 `expiresAt`（Unix 毫秒）和发送范围 `scope`。检查消息计数、工具结果、涉及的路径、遗漏项、字节数和输出上限。摘要不会逐字展示正文。若上下文被裁剪或列表不完整，会显示 `WARNING: Incomplete scope`。无法确认时直接回车拒绝。
3. 每次审批前，终端都会清空当前输入行。请照抄当前 `Type` 提示里的 `yes`、一个空格和紧随其后的 8 位小写十六进制字符，再按回车。确认码来自本次审批摘要，请勿从 `scope.requestSha256` 截取。只按回车、只输入 `yes` 或输入错误确认词都会拒绝请求。即使请求内容相同，也要按新的提示重新审批。标准输入、输出或错误流被重定向时拒绝启动 `prompt`。使用 `serve` 接入进程间通信。
4. 工具完成时显示名称、失败状态和可用的差异预览。任务结束后显示最终回复、实际返回的模型名（若有）、请求与工具次数及用量。若任一请求缺少用量，`estimated` 为 `true`。终端调试不会应用提案。
5. 在任务输入处键入 `/exit` 关闭会话。Ctrl+C 取消当前操作并退出。取消后已经到达服务商的请求仍可能产生费用。

## 启动选项

每个选项只出现一次，名称与值用空格分隔。除 `--resume` 以外的会话与模型设置也适用于 `serve`。模型、端点和凭据均由启动者决定，RPC 不接受这些覆盖项。

| 选项 | 含义 |
| --- | --- |
| `--mode ask\|plan\|agent` | 默认为 `plan`。仅 `agent` 模式允许通过独立 RPC 审批已预览的提案。 |
| `--sessions DIR` | 私有绝对目录，默认在用户主目录下的 `.blueprint-agent/sessions`。 |
| `--provider openai-compatible\|deepseek` | 必须同时指定完整的 `--endpoint` 和 `--model`。 |
| `--stream on\|off`、`--tools on\|off`、`--stream-usage on\|off` | 分别控制 SSE、工具调用和流式用量参数，默认开启。 |
| `--thinking on\|off` | 仅 DeepSeek 可用，省略时采用服务默认值。 |
| `--max-tokens-field max_tokens\|max_completion_tokens` | 默认使用前者，后者仅可用于 OpenAI 兼容端点。 |
| `--max-requests N`、`--max-steps N`、`--max-repeat N` | 单个任务的请求、工具调用和相同调用次数上限。 |
| `--max-tokens N`、`--max-output-tokens N`、`--max-context-chars N` | 任务总 Token、单次输出 Token 和上下文字符数上限。 |
| `--timeout-ms N` | 包含审批时间的任务时限，同时限制单次模型请求。所有限额须为正整数。 |

非回环端点要求 HTTPS。仅从进程环境变量 `BLUEPRINT_AGENT_API_KEY` 读取模型密钥，不自动采用其他 SDK 的环境变量。禁止在命令行、URL、工程、会话或 JSON-RPC 消息中放入密钥。HTTP 仅允许不带密钥的字面量回环地址 `127.0.0.1` 和 `[::1]`。

本模块仅使用临时测试工程和隔离的模拟模型验证。没有调用或验收真实付费服务。另见[模型适配](providers.md)、[审批范围](permissions.md)和[会话恢复](session.md)。
