# 工作区权限与逐次审批

宿主为每个会话创建独立的 `ApprovalQueue`，在会话开始前确定工作区、模式和模型配置。模型只能调用宿主注册的工具。工具声明的 `access` 由注册方决定，提示词、工程文件、工具参数和模型响应均不能改变它。

| 操作 | ask | plan | agent |
| --- | --- | --- | --- |
| 在已授权工作区内读取 | 允许 | 允许 | 允许 |
| 提出修改并预览差异 | 禁止产生新提案 | 允许 | 允许 |
| 向远端模型发送一次请求 | 每次审批 | 每次审批 | 每次审批 |
| 应用已审阅提案 | 禁止 | 禁止 | 仅限宿主明确确认 |

工作区模块独立执行路径、敏感文件、链接和大小检查。读取权限仅覆盖本地操作。协议层仅将 `tool.approve` 和 `tool.reject` 的可信宿主请求交给 `resolve`。模型工具没有这些入口，也没有应用修改或执行任意命令的入口。

## 宿主接入

```ts
import { ApprovalQueue } from "../src/permissions/index.ts";

const queue = new ApprovalQueue({
  mode: "plan",
  onRequired: request => emit({ type: "approval.required", ...request }),
});
const options = { client, tools, authorize: queue.authorize };
```

1. 将 `authorize` 交给运行时。运行时在每一次远程模型调用前准备好经过裁剪和上下文注入的请求，保持同一份不可变快照直到发送。包含工具执行结果的后续请求也需要新的审批。
2. 显示 `approval.required` 的目的地、模型、范围和截止时间。用户决定后，宿主通过 `tool.approve` 或 `tool.reject` 原样回传 `sessionId`、`taskId`、`approvalId`、`digest` 四项。协议层根据方法名调用 `queue.resolve(ref, approved)`。
3. 任一字段不符、审批已消费或已过期时，`resolve` 返回 `false`。同一份内容再次发送也会产生新的审批 ID。摘要用于核对请求，宿主仍须保护进程通信通道，不能将审批方法当作模型工具。
4. 取消任务时中止任务的 `AbortSignal`。`cancelTask(sessionId, taskId)` 可清理指定任务的待审请求。会话关闭时调用 `dispose()`，释放计时器及监听器。恢复会话时创建新队列，旧审批不会恢复。

默认等待 120 秒，可由宿主设置 `timeoutMs`。任务自身的截止时间可以先到。拒绝、超时、取消、关闭、通知失败以及批准后请求变化都会阻止本次发送，分别返回 `APPROVAL_REJECTED`、`APPROVAL_TIMEOUT`、`CANCELLED`、`APPROVAL_CLOSED`、`APPROVAL_UNAVAILABLE` 和 `APPROVAL_STALE`。

## 如何阅读范围

审批事件的 `kind` 固定为 `remote`。`endpoint` 展示 URL 的来源部分，`expiresAt` 是 Unix 毫秒时间戳。`digest` 同时绑定会话、任务、随机审批 ID、模式、服务商、模型、完整端点以及请求摘要。批准后再次核对请求，任何变化都需重新审批。

`scope.requestSha256` 和 `scope.bytes` 根据传入模型适配器的统一 `ModelRequest` 的 UTF-8 JSON 计算。服务商适配器还会映射 HTTP 字段，传输层封装和鉴权头不计入这两个值。事件只带摘要信息，不回显提示词、源码、差异正文、工具参数原文或推理文本。

- `messages` 按角色计数。`includesProjectContext` 和 `includesReasoning` 说明请求里是否包含相应数据。`maxOutputTokens` 为本次输出上限。
- `projectContextBytes` 为本轮注入工程数据的 UTF-8 字节数。目录抽样或预算触发的裁剪会标记 `contextTruncated`。若裁剪后的 JSON 无法解析、工具结果缺少结构或有路径被过滤，`pathsIncomplete` 为真。此时空路径列表不能证明请求未携带工程内容。
- `tools` 列出可用工具名，`toolResults` 逐项列出返回消息的工具名和 UTF-8 字节数。两者各最多 64 项，省略数见 `omittedTools` 和 `omittedToolResults`。
- `paths` 从请求中可识别的结构化字段提取相对路径。优先展示涉及内容的项，最多 40 项，每条路径最多 240 个字符。隐藏的敏感路径、不可显示的路径和超限项计入 `omittedPaths`。省略只影响展示。新增工具若返回其他结构，应同步扩展 `scope.ts` 和测试，避免将未识别的结果解释为没有发送内容。

| 路径的 `source` | 可以确认的范围 |
| --- | --- |
| `argument` | 工具参数中提及的路径，不能据此认定读取成功 |
| `index` | 目录、索引或关联清单中的路径 |
| `file` | 请求包含文件读取工具返回的文本，可能只有部分行 |
| `excerpt` | 请求包含搜索命中的摘录 |
| `blueprint` | 请求包含蓝图或节点的结构化投影 |
| `diff` | 请求包含提案差异 |
| `result` | 其他工具结果提及的路径 |

## 文件修改

`permissionFor(mode, "apply")` 只在 agent 模式返回 `approval`。`authorize` 不接受应用操作。宿主应先展示 `ProposalView` 中的真实差异，等当前任务结束后再用 `proposal.apply` 提交提案 ID、明确的 `approved: true`、`baseSha256` 和 `targetSha256`。提案存储层负责复核当前文件内容。若基线已变化，放弃旧审批，基于新内容重新生成并审阅差异。

可在包目录使用 `node --test test/permissions.test.ts` 单独验证审批逻辑，无需网络或 API 密钥。
