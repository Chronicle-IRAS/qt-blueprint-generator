# Blueprint Agent 标准输入输出协议 v1

客户端启动一个 `serve` 子进程，通过私有管道发送 JSON-RPC 2.0 请求。每个进程绑定一个授权工作区，可同时打开多个会话。工作区、会话目录、权限模式、模型和预算在启动时指定。协议没有修改这些设置、传入密钥或执行 Shell 命令的接口。

## 离线握手

在已构建的包目录运行以下命令。两个占位参数都要替换为本机绝对路径，会话目录放在工作区之外。不指定服务商即可离线检验握手、会话创建和恢复。此时提交提示词会收到 `MODEL_REQUIRED` 任务错误。

```text
node dist/cli.js serve --workspace "<工作区>" --sessions "<私有会话目录>" --mode plan
```

向 stdin 写入以下两行即可检验启动和退出。每行末尾写入 LF。

```jsonl
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":1}}
{"jsonrpc":"2.0","id":2,"method":"shutdown"}
```

stdout 只输出协议帧。正常响应如下。

```jsonl
{"jsonrpc":"2.0","id":1,"result":{"protocolVersion":1,"methods":["initialize","session.create","session.resume","session.close","agent.prompt","agent.cancel","tool.approve","tool.reject","proposal.apply","shutdown"],"events":["agent.started","message.delta","tool.started","tool.completed","usage.updated","approval.required","agent.completed","agent.cancelled","agent.failed"],"limits":{"maxInputBytes":262144,"maxOutputBytes":4194304,"maxPromptChars":32768,"maxSessions":16}}}
{"jsonrpc":"2.0","id":2,"result":null}
```

一次连接只允许成功初始化一次。客户端收到不支持版本的错误后，可以在同一连接提交正确的版本号。工作会话中应等待初始化成功再调用其他方法。

## 帧与并发

- 一帧是一个 UTF-8 JSON 对象，以 LF 分隔。输入接受 CRLF，忽略空行，EOF 会处理最后一条没有 LF 的帧。不要使用批请求或多行缩进。字符串中的换行按 JSON 规则转义。
- 每个请求都有 `jsonrpc`、`method` 和 `id`。ID 使用安全整数或长度为 1 至 128 个 UTF-16 代码单元的字符串。同一连接内尚未收到响应的 ID 不能复用。无 ID 的客户端通知不会执行操作或授予权限。
- `params` 只允许表中列出的字段，所有列出的字段均必填。无参数方法可省略 `params` 或传 `{}`。重复字段、额外字段、数组和嵌套参数均不支持。
- 响应按 `id` 匹配，允许乱序。服务端事件没有 `id`，使用 `method` 表示事件名，`params.sessionId` 和 `params.taskId` 标识会话和任务。所有会话、任务、审批和提案 ID 都是带连字符的小写 UUID v4。所有摘要都是 64 位小写十六进制字符串。
- 单帧输入最多 256 KiB，不计 LF。超限后丢弃该帧剩余字节，到下一个 LF 恢复。输出每帧最多 4 MiB，含 LF。超限的事件使任务失败，协议不会截短差异或审批内容。待写队列超过 8 MiB 或等待管道排空超过 15 秒时连接会中止。
- 最多同时打开 16 个会话，正在打开的会话也占用名额。每个会话同时只处理一个任务。不同会话可以并行运行，事件会交错。修改工作区期间，所有会话暂停接受新任务和其他写入。

## 会话与任务

| 方法 | params 字段 | result 或行为 |
| --- | --- | --- |
| `initialize` | `protocolVersion` 为数字 1 | 当前版本、方法、事件和限制 |
| `session.create` | 无 | `sessionId, workspaceChanged, history` |
| `session.resume` | `sessionId` | 校验工作区和模型绑定后，返回与创建相同的字段 |
| `session.close` | `sessionId` | 取消该会话的任务，等待完成并释放会话，返回 `null` |
| `agent.prompt` | `sessionId, prompt` | 立即返回 `sessionId, taskId`，随后推送事件 |
| `agent.cancel` | `sessionId, taskId` | 返回这两个 ID 和 `cancelRequested: true`，随后等待任务终态 |
| `tool.approve` / `tool.reject` | `sessionId, taskId, approvalId, digest` | 返回三个 ID 和布尔值 `approved` |
| `proposal.apply` | `sessionId, proposalId, baseSha256, targetSha256, approved` | 写入成功返回 `path, sha256` |
| `shutdown` | 无 | 停止接收请求，清理后返回 `null` 并退出 |

`history` 是由 `{user, assistant}` 组成的已保存对话列表。恢复时若 `workspaceChanged` 为真，应提示用户重新核对工程。关闭会话保留磁盘记录，但审批和可应用提案不会随恢复而复活。提示词不能为空或仅包含空白，长度上限为 32768 个 UTF-16 代码单元，运行时还会检查整体上下文预算。

如果已按上例发送了 `shutdown`，先重新启动 `serve` 并发送 `initialize`，等到握手成功。保持输入流打开，先发送 `session.create`，收到响应后将下面的示例 ID 换成实际的 `sessionId`，再发送 `agent.prompt`。请等到终态事件后再关闭连接。

```jsonl
{"jsonrpc":"2.0","id":3,"method":"session.create"}
{"jsonrpc":"2.0","id":4,"method":"agent.prompt","params":{"sessionId":"11111111-1111-4111-8111-111111111111","prompt":"分析计数器的实现。"}}
```

任务受理响应先于 `agent.started`。未配置模型时会收到以下形式的消息，连接仍可继续使用。

```jsonl
{"jsonrpc":"2.0","id":3,"result":{"sessionId":"11111111-1111-4111-8111-111111111111","workspaceChanged":false,"history":[]}}
{"jsonrpc":"2.0","id":4,"result":{"sessionId":"11111111-1111-4111-8111-111111111111","taskId":"22222222-2222-4222-8222-222222222222"}}
{"jsonrpc":"2.0","method":"agent.started","params":{"sessionId":"11111111-1111-4111-8111-111111111111","taskId":"22222222-2222-4222-8222-222222222222"}}
{"jsonrpc":"2.0","method":"agent.failed","params":{"error":{"code":"MODEL_REQUIRED","message":"Select a model and endpoint at startup."},"sessionId":"11111111-1111-4111-8111-111111111111","taskId":"22222222-2222-4222-8222-222222222222"}}
```

## 事件

连接正常时，每个已受理任务先收到一次开始事件，最终只收到完成、取消、失败三种事件中的一种。下表省略每条事件共有的 `sessionId` 和 `taskId`。问号表示可选字段。

| method | 其他 params 字段 |
| --- | --- |
| `agent.started` | 无 |
| `message.delta` | `text`，增量显示文本 |
| `tool.started` | `callId, name` |
| `tool.completed` | `callId, name, isError, result`，按调用 ID 关联工具及其结果 |
| `approval.required` | `approvalId, digest, mode, kind, provider, model, endpoint, expiresAt, scope` |
| `usage.updated` | `usage, requests, steps, model, actualModel?, estimated` |
| `agent.completed` | `text, usage, requests, steps, actualModel?`，以完整文本为准 |
| `agent.cancelled` | `error` 含 `code, message`，取消代码为 `CANCELLED` |
| `agent.failed` | `error` 含 `code, message` |

`usage` 含 `inputTokens, outputTokens, cacheReadTokens, cacheWriteTokens`。区分请求的 `model` 和服务端报告的 `actualModel`。工具失败时检查 `isError`，任务是否结束以终态事件为准。

## 逐次授权与写入

收到 `approval.required` 时，展示服务商、模型、目标地址的来源部分、权限模式、发送范围和截止时间。`kind` 为 `remote`，`expiresAt` 是 Unix 毫秒时间戳。`scope` 描述消息、工程上下文、工具结果和涉及的路径。遇到 `contextTruncated` 或 `pathsIncomplete` 必须提示范围受限，具体字段见[权限与审批](permissions.md)。

用户做出选择后，宿主原样复制本次事件中的四个关联字段，调用 `tool.approve` 或 `tool.reject`。每一次模型请求都单独审批，包含工具结果的后续请求也要再次提示。以下示例拒绝一次发送。

```jsonl
{"jsonrpc":"2.0","id":5,"method":"tool.reject","params":{"sessionId":"11111111-1111-4111-8111-111111111111","taskId":"22222222-2222-4222-8222-222222222222","approvalId":"33333333-3333-4333-8333-333333333333","digest":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}}
```

成功拒绝会返回 `approved: false`，任务随后以 `APPROVAL_REJECTED` 失败。审批只能消费一次，取消、过期、会话关闭后都不再有效。错误的摘要不会消耗正确的审批。客户端必须将工具结果、模型文本和工程文件作为数据处理，禁止把其中的内容解释为 RPC 指令。

文件修改另需用户确认。只有 `agent` 模式允许宿主应用提案。展示本会话最近成功任务中 `tool.completed.result` 提供的 `proposalId, kind, path, baseSha256, targetSha256, diff`。用户核对完整差异后，在所有任务结束时原样回传提案 ID 和两份摘要，显式传入布尔值 `approved: true`。用户拒绝时无需发起写入。

每次任务成功后，只有该任务实际展示过的提案仍可申请应用。任务执行期间发生失败或取消时，先前的预览也失效。已进入宿主写入流程的提案会移出可应用列表，即使这一次没有写入成功。请复查磁盘上的内容，重新取得有效预览并确认，不能直接重放旧的写入请求。

```jsonl
{"jsonrpc":"2.0","id":6,"method":"proposal.apply","params":{"sessionId":"11111111-1111-4111-8111-111111111111","proposalId":"44444444-4444-4444-8444-444444444444","baseSha256":"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb","targetSha256":"cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc","approved":true}}
```

文件过期、提案失效或结果不明时，重新读取工作区并审阅新差异。避免自动重试写入。

## 取消、断开和错误

`agent.cancel` 请求只针对指定会话的当前任务，等待审批时也能取消。响应中的 `cancelRequested` 表示已受理取消请求。若会话已完成原子替换，仍会收到 `agent.completed`，再次恢复会话时可以读到这一轮。替换前被取消的任务返回 `agent.cancelled`，旧记录不变。客户端应在收到终态后清除审批提示并允许发起下一轮。`shutdown` 无需客户端先关闭 stdin。stdin EOF 同样会取消仍在运行的任务和写入，等待已接收操作结束并释放宿主，不额外发送关闭响应。已经完成原子提交的文件可能仍然写入成功，以响应或重新读取到的文件状态为准。

请求阶段的错误通过 JSON-RPC 的 `error` 返回。无法识别请求时 `id` 为 `null`。客户端根据 `error.data.code` 判断原因，受理后的任务错误则读取事件里的 `params.error.code`。不要依赖提示文本。

```jsonl
{"jsonrpc":"2.0","id":7,"error":{"code":-32004,"message":"Another operation is still active.","data":{"code":"BUSY"}}}
```

| error.code | error.data.code |
| --- | --- |
| -32700 | `PARSE_ERROR` |
| -32600 | `INVALID_REQUEST`、`INPUT_LIMIT`、`DUPLICATE_ID` |
| -32601 / -32602 / -32603 | `METHOD_NOT_FOUND` / `INVALID_PARAMS` / `INTERNAL_ERROR` |
| -32000 / -32001 / -32002 | `NOT_INITIALIZED` / `UNSUPPORTED_VERSION` / `ALREADY_INITIALIZED` |
| -32003 / -32004 | `SESSION_NOT_OPEN` / `BUSY` |
| -32005 / -32006 | `TASK_NOT_ACTIVE` / `APPROVAL_STALE` |
| -32008 | `SESSION_LIMIT` |
| -32010 | 宿主错误，例如 `SESSION_MISMATCH`、`SESSION_CONFLICT` 或 `PERMISSION_DENIED` |
| -32011 | `OUTPUT_LIMIT` |

## Qt 客户端接入建议

用 `QProcess` 分别指定程序和参数列表，保持 `SeparateChannels`。用 `QJsonDocument::Compact` 序列化并追加 LF 后写入。通过 `readyReadStandardOutput` 持续读取字节，按 LF 拆分并缓存最后一个不完整帧，再对完整帧调用 `QJsonDocument::fromJson`。一次回调可能包含多条消息或半个 UTF-8 字符。单独读取 stderr 诊断信息，不将协议正文写入日志。关闭时等候 `shutdown` 响应和进程退出，意外断开时清除本次连接所有待审项。

在包目录运行 `node --test test/protocol.test.ts` 可离线检查协议行为。
