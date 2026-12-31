# 蓝图工具与 qbg

[蓝图工具](../src/blueprint/index.ts)按会话接收宿主已授权的 `Workspace` 和同一会话的 `ProposalStore`。每次调用都读取新的工作区快照。运行时分别检查工具执行权限和发送给远程模型的内容，工具返回的工程文字均作为不可信数据。

## 查询工程

所有工具都接受可选的 `path`，例如 `demo/blueprint/blueprint.json`。省略时检查工作区中的 `blueprint.json` 和 `blueprint/blueprint.json`。两者都存在时返回 `AMBIGUOUS_BLUEPRINT`，请传入明确路径。路径使用工作区相对路径和正斜杠。可以先调用 `inspect_project` 定位其他工程。

| 工具 | 其他参数 | 返回内容 |
| --- | --- | --- |
| `inspect_blueprint` | 可选 `offset` | 工程名、插件锁状态、构建单元、节点和边的摘要 |
| `inspect_node` | 必填 `nodeId` | 唯一节点的类型、名称、描述、端口和信任状态。查关联实现可用 `read_source` 传入同一 `nodeId` |
| `list_node_types` | 无 | 受信任的静态端口节点类型和支持的目标。未指定路径且找不到工程时返回内置默认目录 |
| `inspect_connections` | 可选 `offset` | 带端口的边、跨单元通道和单元依赖 |
| `validate_blueprint` | 可选 `offset` | `valid`、结构和语义检查结果、诊断代码及 JSON 指针 |
| `propose_blueprint_edit` | 必填 `expectedSha256`、`ops` | 包含文件路径、提案 ID、两份摘要和实际差异的审批预览 |

工程查询结果包含相对 `path` 和源文件的 `sha256`。分页查询从 0 开始，把 `page.nextOffset` 作为下次的 `offset`，直至返回 `null`。跨页查询时若摘要发生变化，请重新查看第一页。节点名称和描述分别最多展示 256 和 4096 个 UTF-16 代码单元，`truncated` 表示有内容被截断。未知节点可能出现在检查结果中，请查看 `semanticValid` 与诊断后再提出修改。

## 提出修改

下面的调用把计数器步长从 20 改为 35，同时保留初始值 8。先调用 `inspect_node` 核对当前描述，再将返回的路径和摘要填入工具参数。

```ts
const args = {
  path: inspected.path,
  expectedSha256: inspected.sha256,
  ops: [{
    kind: "node-property",
    nodeId: "compute",
    property: "description",
    value: "Start at 8 and increment by 35",
  }],
};
```

每次允许 1 至 16 条 [qbg 操作](../../../doc/qbg.md)，包括 `project-name`、`node-property`、`port-name`、`add-node`、`remove-node`，以及边和端口的 `add`、`update`、`remove`。节点属性仅支持 `name` 和 `description`。使用节点和端口 ID 定位，不接受数组下标、驱动绑定或任意命令。蓝图描述的变动不会自动改写已有实现。

[适配器](../src/blueprint/qbg.ts)对照原摘要，调用 qbg 的 `parseOps` 和 `prepareBatch` 在内存中生成候选蓝图，并要求语义校验通过。随后[提案仓库](../src/patches/index.ts)复核原文并计算差异。调用方可用 `preview_diff` 核对 `proposalId`。只有宿主能审批指定的原始摘要和目标摘要。若文件发生变化，必须重新检查并提出新方案。正式写入还要求蓝图目录仅包含 `blueprint.json`，并通过[工作区](../src/workspace/index.ts)的隔离、文件身份和链接检查。

## 离线构建和测试

在仓库的 `tools/blueprint-agent` 中准备好本包锁定的依赖后，可以单独运行以下命令。

```sh
node scripts/build-qbg.mjs
node --test test/blueprint.test.ts
```

[构建脚本](../scripts/build-qbg.mjs)使用本包的 TypeScript 和 Ajv 编译相邻 `schema-contracts` 的依赖图，并复制仓库中的两个 schema 和两份受信任目录。源文件和编译后的 Agent 都从与 `dist` 同级的 `vendor/qbg` 加载这些模块。分发时保留其中的 JavaScript 和 JSON 文件及相对目录结构。

运行时不启动 qbg CLI 或 MCP 服务，不读取工作区提供的 `trust.json`，也不接受模型指定的程序、插件或目录来源。qbg 根据声明的 Qt 插件版本选择内置目录，插件锁必须独立匹配。工作区单文件上限为 256 KiB，动态插件加载、生成、编译和执行均不在这些工具的权限内。
