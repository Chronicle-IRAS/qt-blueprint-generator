# 模型提供商

[模型接口](../src/contracts.ts) 将一次 `complete()` 调用限定为一次模型请求。[内置适配器](../src/providers/index.ts) 使用 Node.js 的 `fetch` 发送 Chat Completions 请求。运行时负责每次调用前的授权、请求预算和工具调度。提供商只解析工具请求，不执行工具。

## 配置

从 `tools/blueprint-agent` 引入 TypeScript 源文件。创建客户端不会连接网络。宿主应从进程外的受信配置获取凭据并单独传入，避免在工程文件、命令行、会话或日志中保存密钥。

```ts
import { createModelClient } from "./src/providers/index.ts";

function deepSeekClient(model: string, key: string) {
  return createModelClient({
    provider: "deepseek",
    endpoint: "https://api.deepseek.com/chat/completions",
    model,
    thinking: true,
  }, key);
}
```

| 配置项 | 约定 |
| --- | --- |
| `provider` | 指定 `deepseek` 或 `openai-compatible`。 |
| `endpoint` | 完整 HTTPS 地址，包含服务商规定的路径。禁用用户信息、查询串、片段与重定向。本机测试可用字面量 `127.0.0.1` 或 `[::1]`，允许 HTTP 和省略密钥。 |
| `model` | 用户指定的请求模型。服务返回的名称单独记为 `actualModel`，缺失时保持未提供。同一响应中出现相互矛盾的模型名称会失败。后续请求始终使用指定的模型。 |
| `stream` | 默认开启 SSE，关闭时读取单个 JSON 响应。 |
| `tools` | 默认开启。纯对话模型可设为 `false`，此时运行时应省略工具声明。 |
| `thinking` | 仅用于 DeepSeek。省略时采用服务默认值。 |
| `includeStreamUsage` | 默认请求 `stream_options.include_usage`。旧兼容端点若不支持该参数，可显式关闭。 |
| `maxTokensField` | 默认 `max_tokens`。部分 [OpenAI Chat Completions 模型](https://developers.openai.com/api/reference/resources/chat/subresources/completions/methods/create) 需要指定 `max_completion_tokens`。 |
| `timeoutMs` | 默认每次 120000 毫秒，覆盖连接和响应体读取。任务自身的取消信号和总时限仍有效。 |

包括本机回环在内，所有客户端的 `remote` 都为 `true`。宿主须核实完整的目标地址、模型与请求范围。适配器不会自动重试、切换服务或改用其他模型。中止会停止本地读取，已到达服务的请求仍可能计费。

## 思考模式和用量

按 [DeepSeek 思考模式说明](https://api-docs.deepseek.com/guides/thinking_mode/) 处理工具续轮。工具开启且未禁用思考时，当前任务内的 `reasoning_content` 保存在 `ModelReply.reasoning`，供下一次请求原样回传。仅 `content` 产生可见文本增量。不要把 `reasoning` 发送给界面、写入会话、打印或跨任务复用。恢复出的历史答复只有公开正文。此时沿用 Pi 的做法补空字符串，服务商是否接受该形式仍需真实验证。

[DeepSeek](https://api-docs.deepseek.com/api/create-chat-completion/) 可在最后的内容块中携带用量，OpenAI 兼容端点也可使用空 `choices` 的独立用量块。服务若报告中途累计用量，必须在结束块或其后的独立用量块中提供最终统计。缺少最终值、计数回退或终值冲突都会使请求失败。全程未返回用量时，适配器省略 `usage`，由运行时估算。

- `inputTokens` 对应 `prompt_tokens`，包含缓存命中的输入。
- `outputTokens` 对应 `completion_tokens`，包含思考 Token。预算按输入与输出之和计算。
- `cacheReadTokens` 取 `prompt_cache_hit_tokens` 或 `prompt_tokens_details.cached_tokens`。写入量 `cacheWriteTokens` 仅取 `prompt_tokens_details.cache_write_tokens`。没有明示的计数填零。缓存未命中不代表写入成功。

## 失败行为与验证范围

SSE 需提供完成原因和 `[DONE]`。工具调用按索引重组，仅接受以 `tool_calls` 正常结束且参数为 JSON 对象的完整调用。截断、输出上限、重复调用 ID、异常结束和超过 8 MiB 的响应会使该次请求失败。增量只用于展示，在整次请求成功前不得据此执行工具。错误不会附带响应正文或请求凭据。

在已安装依赖的运行时目录使用 Node.js 24.18.1 执行离线验证。

```sh
node --test test/providers.test.ts
```

测试仅在随机本机端口模拟服务，覆盖流式与非流式、思考模式多轮工具、会话恢复、缓存用量、异常响应、超时、取消、重定向和凭据回显。**未调用真实 DeepSeek 或 OpenAI 服务。** 线上模型可用性、思考模式实际兼容性、网络代理、真实计费与缓存命中尚未验收。
