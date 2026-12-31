# 单文件提案与审批

[提案模块](../src/patches/index.ts) 为每个会话维护一个 `ProposalStore`。模型可用 `propose_patch` 提出源码修改，用 `preview_diff` 复查源码或蓝图差异。两者都不会写入文件。

## 识别和保留手写代码

先调用 `read_source`，按相对路径或节点 ID 定位现有文件。若返回 `requiresPath`，从 `related` 中确认目标后再读。分页时用 `nextLine`、`nextColumn` 和同一份 `sha256` 作为下一页的 `startLine`、`startColumn` 和 `expectedSha256`。

[来源识别](../src/project/source.ts) 会将源码与 Qt 的生成清单、候选批次或 qbg 脚手架记录比较。检查结果中的 `source` 字段。

| 标记 | 含义与处理 |
| --- | --- |
| `provenance: "modified"` | 当前内容与记录的摘要不同。保留已有改动。 |
| `provenance: "review-edited"` | 用户在接受候选时编辑过内容，即使磁盘与接受记录一致，也要保留手改。 |
| `manualChanges: null` | 文件未被跟踪或记录无法核实，按可能手写处理。qbg 只生成一次的实现文件通常属于此类。 |
| `protected: true` | 通用补丁禁止改写此路径，例如生成契约、清单或受保护的脚手架。 |
| `preserve: true` | 提醒调用方保护已有内容。仍需逐行审阅改动，尤其是替换片段内部。 |

`manualChanges: false` 仅表示已有记录没有显示手改。清单与源码均为不可信数据，不能据此扩大权限。[工作区](workspace.md) 在生成、复查和应用提案时都会核对 Qt 清单的 `protectedFiles` 和 qbg 清单的 `generated`。即使提案已生成，新增的保护记录也会阻止写入。

## 从读取到应用

1. 将刚读取的 `path` 和完整文件的 `sha256` 传给 `propose_patch` 的 `path`、`baseSha256`。例如，将 `oldText` 设为 `"int step = 20;"`，将 `newText` 设为 `"int step = 35;"`。原文必须非空且精确匹配一次，重叠匹配也算重复。加入上下文可以消除歧义。替换按字面量执行，`newText` 为空表示删除该片段。片段外的内容原样保留。
2. 编辑蓝图时使用 `propose_blueprint_edit`。[蓝图适配器](../src/blueprint/qbg.ts) 在内存中通过 qbg 处理并校验操作，再向同一提案库登记完整的前后文本。源码补丁不能改写 `blueprint.json`。
3. 宿主从成功的 `tool.completed` 事件的 `params.result` 取得 `proposalId`、`kind`、`path`、`baseSha256`、`targetSha256` 和完整的 `diff`。按原文展示统一差异和路径。两枚摘要分别对应修改前后的完整 UTF-8 文件。`preview_diff` 接收 `proposalId`，复查磁盘基线后返回相同预览。
4. 用户确认这份差异后，宿主在所有任务结束时发送 `proposal.apply`，传入原 `sessionId`、`proposalId`、`baseSha256`、`targetSha256` 和 `approved: true`。这些值取自同一次审阅。`tool.approve` 只批准指定的远端请求。模型无法调用应用操作。`ask` 模式只读，`plan` 可提案，`agent` 才允许宿主提交已批准的修改。
5. [工作区](../src/workspace/index.ts) 再次检查路径、文件身份、修改记录和内容摘要，暂存目标内容后重新核验基线，再替换原文件。成功返回 `path` 和新的 `sha256`。如遇 `STALE_FILE`，重新读取、生成预览并请求审批。已进入写入流程的 ID 只消耗一次，失败后也不能重放。

## 大小限制与释放

| 对象 | 上限 |
| --- | --- |
| 单次提案 | 授权工作区内一个已有文件，不创建文件。 |
| 原文件和目标文件 | 分别不超过 256 KiB，要求无 BOM 的 UTF-8 文本。 |
| `oldText` 和 `newText` | 各 8192 个 UTF-16 代码单元。 |
| 差异计算 | 去掉公共首尾行后，两侧剩余行数之和不超过 2048。 |
| 预览 | 完整差异最多 64 KiB，整个提案的 JSON 编码最多 128 KiB。超过任一限制时拒绝提案，避免审批残缺差异。 |
| 每会话待处理提案 | 最近 16 份。新增超限时最旧 ID 失效。 |

[差异生成器](../src/patches/diff.ts) 为每处修改保留最多三行前后文，区分 CRLF、LF 和末尾无换行。若出现 `PROPOSAL_LIMIT`，缩小修改范围并依据最新文件重新提案。关闭会话时宿主调用 `dispose()` 取消进行中的操作并释放快照。重启后应重新读取文件和生成提案。

在运行时目录执行 `node --test test/patches.test.ts` 即可用独立临时目录验证工具、审批、手改保护和资源限制。
