# P2E.0 编辑器退役依赖审计

审计基线为 P2D 合入后的 `91951fc`。下列路径和依赖以该提交为准。依据包含头文件、实际调用点、运行时数据流及 CMake 目标交叉检查。退役范围是桌面交互，保留旧文件识别与编译产物所需的契约。

## 四种版本的归属

| 文件或对象 | 识别字段 | 含义与处理 |
| --- | --- | --- |
| 旧蓝图工程 | `blueprint.json.schemaVersion = 1` | 固定节点模型，旧布局在工程内的 `layout.json`。正式编辑器拒绝打开和写回，不自动迁移。 |
| 当前蓝图工程 | `blueprint.json.schemaVersion = 2` | Registry、Unit、节点、边和扩展字段。编辑服务按原文位置修改，布局按工程路径单独持久化。 |
| 模块生成工作区 | `generation-manifest.json.version = 1` | 仅模块骨架，保留清单识别与既有工具兼容能力，禁止 Runtime 原地接管。 |
| 运行时生成工作区 | `generation-manifest.json.version = 2` | 线性 Runtime 骨架、受保护文件、候选批次与接受记录。桌面生成走此模式。 |

蓝图版本不决定生成清单版本。旧桌面端也能从 Schema 1 生成 Runtime 工作区。当前 Qt 编译结果通过 `BlueprintV2Runtime::parseCompileReply` 生成内存中的 `BlueprintDocument`，再由 `ProjectScaffolder::createInMode` 序列化为工作区受保护的内部快照。该快照沿用 Schema 1，不能替代用户打开的 Schema 2 原文。工作区内部快照的哈希与用户原始蓝图的哈希各有用途。

## 依赖清单

| 分类 | 基线模块 | 处理与理由 |
| --- | --- | --- |
| A 可直接删除 | 旧菜单、版本切换、旧连线模式、旧画布交互与专属翻译 | 删除入口及连接的槽，单一编辑器不再维护第二套状态。保留语言与主题切换。 |
| B 替换调用后删除 | `src/editor/` 的 BlueprintScene、NodeItem、EdgeItem、NodePropertiesEditor 及 `src/ui/node_type_display.*` | MainWindow 使用 BlueprintV2View、BlueprintV2EditDialog、BlueprintV2History。旧图元、场景撤销栈和属性表单不能继续接收快捷键。 |
| B 替换调用后删除 | 旧工程菜单及 BlueprintProjectStore 的桌面调用 | 替换为项目对话框、Reader 和 TS 文档存储。原存储的布局、覆盖确认和恢复逻辑仅适用于旧工程。 |
| C 共享，保留 | ValidationDiagnosticsDialog | Reader 展示文档诊断，运行时生成失败时 `MainWindow::showValidationDiagnostics` 仍使用此对话框报告结构校验错误。 |
| C 共享，保留 | `blueprint_document.*`、`blueprint_serializer.*`、`blueprint_validator.*`、`ir_compiler.*` | 运行时桥、脚手架、提示词与导出仍需旧 C++ 模型。删除会导致已生成工作区失去结构、校验或摘要依据。 |
| C 共享，保留 | `WorkspaceIo::loadManifest`、ProjectScaffolder、RuntimeAssembler | 清单严格校验六字段及批次，创建骨架时核对版本、蓝图摘要、模块与受保护文件。版本不匹配须另选工作区。旧模式仍有底层测试与手工工具调用。 |
| C 共享，保留 | `src/ai/`、GenerationController、GenerationService、CandidateReviewDialog、ReviewStore、ReviewLock、ReviewFeedbackFormatter | 保留生成与返工前后的上下文核验、逐项人工接受、评论锚点、旧版本保护和基线检测。 |
| C 共享，保留 | WorkspaceBrowserWidget、WorkspaceFilePolicy、BuildService、ProjectExporter、ExternalCodeImporter | 导出读取受保护快照并执行 BlueprintValidator；校验与导出都调用 ExternalCodeImporter::verifyImport。不得因删除旧对话框而跳过外部文件验证。 |
| C 共享，保留 | `tools/schema-contracts/`、`src/app/blueprint_v2_*`、`src/generation/blueprint_v2_runtime.*` | Reader、可信声明、依赖锁、拓扑重放、摘要冲突检测、未知数据保存、编译和运行时桥均属于现行链路。 |
| D 旧界面独有 | ExternalCodeDialog 与导入、重导入、只读查看；Decision 分支、旧端口与带标签边；仅模块生成 | 不在新界面提供等价入口。不可把这些节点静默映射为逻辑模块，也不可把旧工作区升级为新模式。保留历史工程及独立验证、导出契约。 |

## 使用影响与构建边界

需要处理旧蓝图、旧外部代码绑定或旧版仅模块工作区时，用 P2D 历史版本在副本中操作。当前版本不删除、转换或接管旧数据。不要向生成工作区或包含旧工程文件的目录另存蓝图。

根 CMake 的编辑器库、翻译目标列表及 tests/CMakeLists.txt 已同步移除退役界面依赖。保留 Qt Linguist、Node Reader 构建、现行语言与主题覆盖、底层序列化、工作区、运行时与历史格式回归。手工 AI 集成工具不属于正式编辑器入口，本阶段不执行付费请求。测试去留见 [测试映射](p2e-test-map.md)。

## blueprint_v2_gui 测试迁移

该套件保留为现行端到端回归。以下按 QtTest 数据行计数，非 CTest 目标数。

| 原用例 | 处理 |
| --- | --- |
| staleSaveContinuationCannotOverrideReturnOrNestedInteraction | 去掉返回旧画布的 1 行，仍覆盖保存完成时嵌套取消、嵌套预览，另测监听器打开其他工程使旧续操作失效。 |
| dirtyV2Transitions | 去掉切回旧模式、打开旧模式各 3 行。原新建改为可信创建，保留保存、放弃、取消三种决定以及打开和关闭。 |
| v2LayoutOnlyTransition | 去掉返回和打开旧模式各 3 行。改测新建及打开现行工程，断言布局独立保存、取消保留选择与视口、原文不变。 |
| 布局保存失败重试与默认布局重置 | 以关闭窗口替代返回旧模式，检查冲突保留、重试与放弃。 |
| 旧文档草稿、节点编辑、覆盖提示及历史恢复 | 改为现行草稿保护、编辑对话框阻止切换、旧工程拒绝另存、保存重开重置历史，比较原始文件字节。 |
| 源码编辑、生成、审阅及 Build / Export | 从无项目状态检查独立工作区草稿、切换与构建互斥。使用可信 Qt 工程及离线候选验证迟到回复、失败加载保留审阅、成功切换关闭审阅。 |

净减 13 个仅用于返回或打开旧编辑器的数据行。未为兼容性失败添加跳过条件。
