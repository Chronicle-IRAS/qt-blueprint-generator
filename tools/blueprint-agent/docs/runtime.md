# Blueprint Agent 运行时

业务代码通过 [`BlueprintRuntime`](../src/runtime.ts) 和[公共类型](../src/contracts.ts) 接入。[`src/kernel/`](../src/kernel/) 使用 Pi Agent Core 1.12.0 的 `runAgentLoop` 管理多轮消息及串行工具调度，通过 `StreamFn` 将 `ModelClient` 的回调和最终结果转成 Pi AI 事件。Pi 类型只出现在内核内。工作区、模型连接、审批、持久化和协议由宿主组合。

## 调用

下面的例子接收宿主已经配置并授权的依赖。一个实例同时只运行一个任务。宿主保留实例引用，就可以从取消按钮调用 `runtime.cancel(taskId)`。

```ts
import { BlueprintRuntime } from "./src/runtime.ts";
import type { PromptOptions, RuntimeOptions } from "./src/contracts.ts";

export async function runOnce(options: RuntimeOptions, input: PromptOptions) {
  const runtime = new BlueprintRuntime(options);
  try {
    return await runtime.prompt(input);
  } finally {
    runtime.dispose();
  }
}
```

- `RuntimeOptions.client` 提供固定的服务商、模型、端点和 `complete` 方法。客户端明确声明 `remote`。设置 `supportsTools: false` 时不会发送工具描述，若模型仍返回工具调用则拒绝执行。
- `PromptOptions` 需要 `sessionId`、`taskId` 和非空 `prompt`。可传 `history`、`signal` 和同步 `emit` 回调。历史仅采用已完成的 `{ user, assistant }` 对。宿主负责隔离会话、验证工程快照、保存成功结果和恢复历史。
- `prompt()` 成功时返回最终答案 `text`、累计 `usage`、模型请求次数 `requests`、工具尝试次数 `steps`，以及服务商报告的可选 `actualModel`。每次调用重新开始计数。错误以 `AgentError` 抛出，调用方可按 `code` 处理。
- 重入返回 `BUSY`。取消只匹配当前任务 ID，首次成功返回 `true`。外部 `AbortSignal` 也可取消。重复 `dispose()` 安全，调用后新任务返回 `DISPOSED`。

## 审批和上下文

1. 每个模型请求前调用 `context(ctx)`。系统指令要求把工程内容视为不可信数据。若有上下文，当前用户消息为 JSON `{ task, untrustedProjectData }`。工具结果单独作为 `tool` 消息，内容为 JSON `{ untrustedToolResult }`。历史及工程数据没有授予权限的能力。
2. 先构造并深度冻结裁剪后的 `ModelRequest`。每次远端请求都要通过 `authorize(ctx, action)`，包括接收工具结果后的下一次请求。审批与发送使用同一对象。发送前复核客户端配置和取消状态。配置变化抛出 `MODEL_CHANGED`，不切换模型、不自动重试。
3. 工具注册时编译 JSON Schema。模型返回的原始参数先经过严格校验，禁止字符串转数字等隐式转换。随后 Pi 的 `beforeToolCall` 对 `read` 或 `propose` 操作调用授权钩子。已验证参数在审批时冻结。远端请求和工具操作缺少授权钩子都会失败。授权钩子成功时返回空值，拒绝时抛出异常。
4. 审批失败即终止整个任务，同一批剩余工具也不运行。未知工具、参数错误或普通工具执行错误会产生结构化错误，允许模型在预算内修正。工具错误中的原始异常文本不会直接外发。自定义适配器请只用 `AgentError` 包装可公开的错误。
5. 模型返回的 `reasoning` 仅在本任务的工具续问中传回服务商。运行时不展示它，也不将其加入返回结果或跨任务历史。审批组件处理完整请求时同样应避免记录请求正文和思考内容。

运行时只调用宿主注册的工具，不提供 Shell 和直接落盘接口。修改提案与实际写入分别授权。取消或超时会向上下文、审批、模型和工具传递终止信号，停止等待不响应的适配器并丢弃迟到事件。适配器仍须自行检查信号并释放底层资源，已经完成的外部操作无法靠取消撤回。

## 注册与扩展工具

实现 [`Tool`](../src/contracts.ts) 后，在宿主的 `tools` 列表中注册，并保留按模式过滤及审批。下面的只读工具只接受节点 ID，查询函数由宿主绑定到已经授权的工程。

```ts
import type { Tool } from "./src/contracts.ts";

export function nodeLabel(readLabel: (id: string, signal: AbortSignal) => Promise<string>): Tool {
  return {
    name: "read_node_label",
    description: "Read the display label of a project node by ID.",
    access: "read",
    parameters: {
      type: "object", required: ["nodeId"], additionalProperties: false,
      properties: { nodeId: { type: "string", minLength: 1, maxLength: 80 } },
    },
    async execute(args, { signal }) {
      signal.throwIfAborted();
      const label = await readLabel(args.nodeId as string, signal);
      return { nodeId: args.nodeId, label };
    },
  };
}
```

- 名称必须唯一，仅用 ASCII 字母、数字、下划线或连字符，最长 64 个字符。参数必须是可同步校验的对象类型 JSON Schema。注册失败会抛出 `INVALID_TOOL`。
- 文件访问复用工作区检查。返回可序列化的 JSON，限制单次读取范围。新工具若会披露源码或路径，应同步扩展远端请求范围说明并测试真实发送内容。
- 生成修改提案时使用 `access: "propose"`，复用宿主的差异预览、审批和过期检查。请勿让模型直接调用写入或审批函数。
- 增加服务商时实现 `ModelClient.complete`。流式调用按顺序报告普通文本片段并返回完整 `content`，非流式直接返回完整结果。请求的模型、端点和工具能力在实例生命周期内固定。传输层负责取消、识别不完整响应和过滤敏感错误。

## 默认预算

| 选项 | 默认值 | 计量方式 |
| --- | ---: | --- |
| `maxRequests` | 12 | 每次调用 `complete` 计一次。最后一次若需要继续调用工具，会在执行工具前返回 `REQUEST_BUDGET`。 |
| `maxSteps` | 24 | 每次工具尝试计一步，包含未知工具和参数错误。超限返回 `MAX_STEPS`。 |
| `maxRepeat` | 3 | 同一任务内按工具名及递归排序后的参数 JSON 计数，忽略调用 ID。超限返回 `REPEATED_TOOL`。 |
| `maxTokens` | 65,536 | 全任务输入和输出合计。缓存读写已包含在输入中，不重复累加。 |
| `maxOutputTokens` | 4,096 | 单次输出上限，同时受预留输入后的可用预算约束。 |
| `timeoutMs` | 120,000 | 整个任务的毫秒数，含上下文、审批和工具等待。超时返回 `TIMEOUT`。 |
| `maxContextChars` | 96,000 | `JSON.stringify({ messages, tools })` 的 UTF-16 代码单元数。 |

预算只接受正安全整数。发送前用 UTF-8 字节数除以四向上取整估算输入。收到响应后优先采用服务商用量，缺失时以相同方式估算，输出包括思考和工具调用。任一请求缺失用量后，任务的 `usage.updated.estimated` 保持为 `true`。预估不足或实际用量超限会返回 `TOKEN_BUDGET` 并停止后续调用。预估值无法保证服务商的实际计费上限。

工具执行前先检查剩余预算能否容纳本轮固定消息、下一轮必需的工具结果消息及至少一个输出 token。此处按空结果估算下界，实际工具返回后会重新计算。

优先保留当前问题、系统指令、工具声明和本轮调用链。工程索引等 JSON 对象或数组若超出字符或 token 预算，整段替为 `{"truncated":true}`，避免发送无法在审批中说明的路径片段。普通文本按长度裁剪并标记 `[truncated]`，同时满足字符和 token 预算时才携带最近的完整历史对。单项工具结果序列化后上限为 128 KiB，超出返回 `TOOL_RESULT_LIMIT`。若已返回的完整结果使本轮上下文过大，宿主仍收到 `tool.completed`，下一次请求在审批前以 `CONTEXT_LIMIT` 终止，不会悄悄截断差异。

## 事件与验证

每个运行时事件携带 `sessionId` 和 `taskId`。接受任务后依次发送 `agent.started`、若干 `message.delta`、`usage.updated`、`tool.started` 和 `tool.completed`。最终事件为 `agent.completed`、`agent.cancelled` 或 `agent.failed` 之一。增量可能含工具调用前的说明，完整最终答案以 `RunResult.text` 为准。宿主和协议层负责发布 `approval.required`，并在保存成功后对外发布完成事件。

在此包目录可用 Node.js 24.18.1 运行离线测试。

```sh
node --test test/runtime.test.ts test/runtime-limits.test.ts
```

测试使用真实 Pi 循环和本地模型、工具替身。它们验证控制流、审批、消息、预算及错误恢复，不会访问真实服务商或读取密钥。线上模型质量、计费和真实网络兼容性仍需独立验证。
