# 工程索引、搜索与源码读取

[工程工具](../src/project/index.ts)只读取宿主授权的[工作区](workspace.md)。路径相对于工作区根目录，使用 `/` 分隔。文件名、清单、源码和搜索结果都属于不可信数据。读取本地文件和[发送给远程模型](permissions.md)分别授权。

## 查找计数器实现

1. 调用 `inspect_project` 查看 `blueprints` 和 `modules`。通过[蓝图工具](blueprint.md)的 `inspect_blueprint`、`inspect_node` 核实计数器节点 ID。
2. 如果 ID 为 `logic`，用 `{"nodeId":"logic"}` 调用 `read_source`。核对返回的 `path`、`text` 和 `source`。有多个实现时，工具返回 `requiresPath: true` 和候选路径 `related`，请按路径重新读取。
3. 也可用 `{"query":"step = 20"}` 调用 `search_content`，根据结果中的路径和行号读取附近代码。搜索只返回片段。提出[局部补丁](patches.md)时使用最新读取结果的 `sha256` 作为 `baseSha256`，并保留未涉及的初值和手写代码。

## 工具参数与分页

| 工具 | 参数 | 结果与限制 |
| --- | --- | --- |
| `inspect_project` | 无 | 返回 `projectState`、`fileCount`、顶层目录和文件、蓝图、清单及模块路径的有限样本。`truncated` 为真时可继续用文件工具查找。 |
| `list_files` | 可选 `offset`、`limit` | 按相对路径排序，返回 `files` 和匹配总数 `total`。默认每页 50 项，最多 100 项。 |
| `search_files` | 必填 `query`，其余同 `list_files` | 匹配路径中包含的字面字符串，忽略大小写。 |
| `search_content` | 必填 `query`，可选 `offset`、`startLine`、`limit` | 区分大小写，每个命中行返回首个匹配的 `path`、`line`、`column` 和 `excerpt`。默认 16 条，最多 40 条。每次最多扫描 64 个文件或 1 MiB。 |
| `read_file` | 必填 `path`，可选 `startLine`、`startColumn`、`lineCount`、`expectedSha256` | 返回 `path`、整文件 `sha256` 和 `bytes`、本页的 `startLine`、`startColumn`、`endLine` 和原文 `text`。 |
| `read_source` | 指定 `nodeId` 或 `path`，分页参数同 `read_file` | 另含来源与保护状态 `source` 及关联路径 `related`。若同时指定节点和路径，二者必须匹配。 |

搜索词为 1 至 128 个 UTF-16 代码单元，不能含换行，不解释正则表达式。搜索正文跳过生成与导入清单。`skipped` 记录本页因敏感内容、编码或大小限制而跳过的文件数。清单路径可见，原文不能通过文件工具读取。

- 文件列表和路径搜索的 `offset` 从 0 开始。`truncated` 为真时，将 `nextOffset` 传给下次的 `offset`。正文搜索还要把 `nextLine` 传给 `startLine`。扫描上限可能使一页没有命中，仍有下一页。
- 文件读取的行列从 1 开始，列按 UTF-16 代码单元计算。默认读取 120 行，最多 200 行和 6000 个代码单元，保留原有换行。续读时将 `nextLine` 和 `nextColumn` 传给 `startLine` 和 `startColumn`，并将上页的 `sha256` 传给 `expectedSha256`。如果返回 `STALE_FILE`，从当前文件重新开始。
- 路径及搜索结果也受序列化长度限制。每次搜索都重新枚举可见文件，工程有变化时请从第一页重新搜索。

## 判断手写改动

`read_source` 按 `src/modules/<nodeId>/implementation/` 定位实现，并列出相应契约和测试。`relatedTruncated` 表示只列出了部分关联路径。普通源码可直接按相对路径读取。找不到关联文件时返回 `SOURCE_NOT_FOUND`。

| `source.provenance` | `manualChanges` | 含义 |
| --- | --- | --- |
| `modified` | `true` | 盘上内容与已批准内容或脚手架记录不同。 |
| `review-edited` | `true` | Qt 盘上内容与批准时相同，但批准内容与原始候选不同。 |
| `accepted`、`scaffold` | `false` | Qt 批准记录和原始候选均匹配，或受保护的脚手架与记录匹配。 |
| `untracked`、`unverified` | `null` | 缺少可比较的基线或记录无法核实。qbg 只初次写入的实现文件通常没有基线。 |

`source.protected` 表示当前工作区规则是否禁止通用补丁。`source.preserve` 提醒保留受保护、已修改或来源未知的内容。Qt 的 `generated-project/` 缺少有效的 `generation-manifest.json` 时，已有实现仍可读取，工作区会阻止通用补丁修改。即使摘要匹配，也必须预览差异并取得审批。清单中的记录不能授权写入。

## 宿主接入与状态检查

`projectTools(workspace)` 返回六个只读工具。`await projectContext(workspace, taskContext)` 生成最多 1400 个 UTF-16 代码单元的 JSON 摘要，包含状态标识和相对路径样本，文件正文按需读取。运行时还会按请求的上下文预算裁剪。

`await projectState(workspace, signal?)` 返回授权根身份和可见文件的路径、身份、大小、修改时间及状态变更时间的摘要。它用于会话恢复时提示工程有变化。枚举排除的文件不在摘要内。审批时工作区会另行复核文件身份及实际内容。

在运行时目录执行 `node --test test/project.test.ts` 可用隔离的临时工程验证这些行为。
