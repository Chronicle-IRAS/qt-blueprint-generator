# Blueprint Agent Runtime

独立的 Node.js 运行时，供蓝图工具和桌面端通过宿主调用。当前内核将模型与工具接到 Pi Agent Core 的执行循环。工程凭据、文件权限与对话存储都由宿主负责。Qt Reader、qbg 和 MCP 可以继续单独构建及启动。

## 从源码验证

在此目录中使用 Node.js 24.18.1 或更高的 24.x，以及 npm 11.16 或更新的 11.x。

```sh
npm ci --ignore-scripts
npm run typecheck
npm run build
npm test
```

构建产物位于 `dist/`。测试用 Node 自带的测试运行器直接执行 TypeScript，离线替身只存在于测试中。无需提供密钥，测试不调用真实模型。单独运行内核用例可执行 `node --test test/runtime.test.ts`。

## 接入点

[公共类型](src/contracts.ts)定义宿主、模型和工具之间的数据边界。[运行时](docs/runtime.md)说明如何创建实例、传入历史、处理事件、授权、取消和释放资源。Pi 类型集中在 `src/kernel/`，实际调用使用顺序工具调度。模型只能提出已注册的工具调用。远程请求和工具执行都要经过宿主授权。

请求数、步骤、重复调用次数、上下文长度和 Token 预算分别设限。缓存命中是输入用量的子集。供应商可能在取消时已经开始计费，Token 估算不能代替供应商账单或账户硬额度。

## 依赖及分发

仓库采用 [MIT 许可](../../LICENSE)。执行循环依赖 [Pi Agent Core 与 pi-ai 1.12.0](https://github.com/earendil-works/pi/tree/v1.12.0)，工具参数另用 [Ajv](https://github.com/ajv-validator/ajv) 严格检查。上述直接运行依赖均为 MIT。未引入 Pi Coding Agent 或 TUI。

第三方依赖各自保留原许可。分发时须一并保留项目和各依赖要求的署名、许可文本和通知。随包提供 Node.js 时还要包含对应版本的 Node.js 许可与第三方声明。实际版本和依赖摘要以 [锁文件](package-lock.json) 为准。
