# 实现进度

更新时间：2026-12-26（Asia/Shanghai）

## 当前状态

### P2E.5 AI 凭据

在 [P2E.4](https://github.com/Chronicle-IRAS/qt-blueprint-generator/pull/86) 的界面上增加三种凭据来源。环境变量路径继续可用，用户也可以选择 Windows 凭据管理器或仅限本次会话。连接测试、生成和重新生成按明确选中的来源取值。操作步骤和安全边界见[使用指南第 8.1 节](project-usage-guide.md#81-gui-设置与连接测试)。

下方是各阶段当时的开发记录。早期版本只读环境变量的限制仍适用于命令行人工集成工具。

### P2E.0 单一编辑器

P2D 已经由 [#74](https://github.com/Chronicle-IRAS/qt-blueprint-generator/pull/74) 合入 main。P2E.0 从 `91951fc` 开始，目标分支为 `feature/p2e-productization`，等待人工审核。

- 以空画布启动。新建、打开、保存、另存、属性和历史操作使用同一套编辑器。识别旧工程并拒绝改写。
- 移除旧画布、独立属性面板、外部代码导入窗口和模块生成入口。保留 C++ 内部模型、导入完整性校验、清单识别、Runtime、行级审阅、构建与导出。详见[依赖审计](p2e-0-audit.md)。
- OMP 静态复核发现加载期间操作未禁用、空项目创建或打开时可并发构建两处问题。已同步更新动作状态、预检及关闭取消行为，复核通过。
- Qt 窗口使用内嵌 PNG，Windows 程序文件使用同一设计的多尺寸 ICO。已核对运行窗口标题栏与 EXE 图标。
- 本轮使用离线替身，历史付费验收只计入 P2D。见[测试迁移清单](p2e-test-map.md)、[启动截图](screenshots/p2e0-start.png)及[P2E 分阶段计划](project-roadmap.md#p2e-产品化路线)。后续阶段和 P3 均未启动。

#### P2E.0 离线验收

| 项目 | 本轮结果 |
| --- | --- |
| Windows Qt 6.9.3、MinGW、Ninja | CMake 重新配置及全量构建完成。CTest 38/38，218.23 秒。P2D 的 41 项中移除 4 个旧界面注册项，新增 125% 缩放画布回归 |
| Node.js 24.22.3 | TypeScript typecheck 通过。Vitest 19 个文件 580/580 |
| Windows 原生 QtTest | 持久化 5/5、画布 10/10、编辑器集成 20/20、审阅 9/9，含初始化及清理，零跳过。这些是单独复跑，不与 CTest 注册项累加 |
| 语言与图标 | 中文翻译 416 条，未完成 0 条。实测窗口标题栏与 Windows 可执行文件图标 |

构建面板初始隐藏后，导出测试需通过视图动作先打开面板。加载时构建与导出会立即禁用，因此另在预检确认框已打开时异步加载，覆盖同一工作区、切换工作区下的构建、无效构建路径和导出。六组均确认切换后未写入目标。

### P2D 集成验收

从 main 的 `293469a` 到 `feature/p2d-blueprint-editor` 的 `c8180f6`，四个功能 PR 已合入。集成提交和 #73 验收版本 `e74a3a2` 的 Git 树均为 `9cfa7e9115d6dc3a7f7488dc2860cac868d5cbbe`。后续仅更新三份文档，已合入主分支。

| 功能 PR | 合入提交 | 功能分支验收记录 |
| --- | --- | --- |
| [#70 工程生命周期](https://github.com/Chronicle-IRAS/qt-blueprint-generator/pull/70) | `8a3a91c` | 可信目录、新建及安全另存。CTest 专项 2/2，Vitest 553/553 |
| [#71 拓扑事务](https://github.com/Chronicle-IRAS/qt-blueprint-generator/pull/71) | `1ba87ba` | 依赖锁、端口校验、原文保留与失败回滚。Vitest 569/569 |
| [#72 Qt 画布](https://github.com/Chronicle-IRAS/qt-blueprint-generator/pull/72) | `96f3979` | 画布 10/10，布局 35/35，CTest 40/40，Vitest 580/580 |
| [#73 编辑器集成](https://github.com/Chronicle-IRAS/qt-blueprint-generator/pull/73) | `c8180f6` | 首轮 CTest 41/41、Windows 原生集成 17/17。另存布局修复后专项 CTest 5/5、集成 19/19、原生另存 7/7 |

**集成分支复验**（Windows 11，Qt 6.9.3，MinGW 13.1，Node 24.22.3）。独立目录完成 CMake/Ninja 全量构建，CTest 41/41 通过（307.62 秒），包含编辑器集成、Schema 1、P2C 审阅、Runtime 和导出回归。TypeScript 类型检查通过，Vitest 19 个文件共 580/580 通过。OMP 独立静态复核覆盖拓扑、工程切换、布局冲突、生成上下文失效、P2C 审阅和 Schema 1 兼容性，未发现阻塞项。

**Windows 真实 AI 验收**（沿用 #73 记录，本次未重复调用）。Windows 原生验收使用临时 Qt 驱动，从空目录建立单 Unit 工程，经节点库和端口手势创建四个节点、三条控制边与两条数据边，编辑属性并保存重开。生产 AI 客户端通过本机 HTTPS 转发调用 `deepseek-flash[1M]`，共三次，生成逻辑模块和页面，再提交行级意见返工页面。经人工确认，在审阅窗口接受逻辑模块第一版和页面第二版。编辑器构建后首次导出因目标目录不存在而失败，创建空目录后导出成功，导出工程在独立构建目录通过 `scaffold_smoke`（1/1）。两个应用均显示 `P2D Reviewed` 窗口并正常退出。

### P2C 审阅与返工

- P2C 已通过 PR #69 合入 main，基线为 PR #65 合入后的 `d8c4b2d`。Qt 审阅支持原文和候选差异、按文件与行范围添加意见、保存草稿、按版本恢复，以及提交意见后生成下一版。编辑草稿会原子更新原评论。旧候选只能查阅，应用文件仍经过现有候选校验。
- P2C 的 Windows 实测用 Qt 原生控件和生产 AI 客户端完成两轮返工。临时 HTTPS 转发调用 Claude Code 的 `deepseek-flash[1M]` 共 3 次。测试跨两个文件提交行级意见，关闭并重开编辑器后恢复草稿与历史，查阅旧版后提交第二轮意见，只接受最终版。
- 最终版在 Qt 编辑器构建和导出成功。工作区应用和独立重建的导出应用均显示 `P2C Review Round Three` 并以 0 退出。导出工程 `scaffold_smoke` 通过，最终候选、正式文件和导出文件的 SHA-256 一致，源蓝图在应用与导出过程中保持原始字节。Runtime v2 生成清单仍为六字段。
- TypeScript 类型检查通过，Vitest 542/542（15 文件）。Windows Qt 6.9.3 / MinGW 的全量构建通过，CTest 38/38（409.00 秒），包含真实 ReviewStore、重新生成和审阅 UI。Blueprint v2 GUI 套件 123 通过，0 失败，0 跳过。
- 画布重建时先向 QGraphicsView 发出场景范围变更，再恢复保存的视口。P2B 记录的离屏视口恢复用例在 P2C 全量回归中通过。

- P2B 使用 `feature/p2b-qt-generation`，基线为 PR #64 合入后的 `184a19a`。Qt 编辑器复用 Node Reader 的一次性通信执行 v2 编译，并把验证后的 TargetIR 交给原有 Runtime v2 生成器。Candidate Review 仍逐项人工确认。
- 最终 Windows 验收通过 Qt 原生控件驱动 Load、Generate、Review、Accept、Build、Export。生产 AI 客户端连接经进程内 CA 验证的本机 HTTPS 测试端点。工作区应用和导出目录独立重新构建的应用均显示 `P2B Greeting` 窗口并正常退出（0），导出工程的 `scaffold_smoke` 通过。原始蓝图 SHA-256 保持一致，生成清单为 Runtime v2 六字段。
- TypeScript typecheck 通过，完整 Vitest 542/542 通过（15 文件）。Windows 全量 CMake 构建通过，CTest 34/35 通过，新增 P2B GUI 用例和编译桥接用例全部通过。唯一失败的画布视口恢复用例 `v2LayoutDragUpdatesEdgesMidDragAndPersistsViewport` 在未修改的 P1.2E 基线中也能复现。

- P2 在 `feature/p2-qt-target-adapter` 开发，基线为合入 PR #63 后的 `main`（`d811e88`）。通用编译器负责可信规范化和 Unit 投影，Qt 适配器负责 Runtime v2 的线性流程、端口类型和直接前驱绑定检查。验收以 TargetIR 为终点。
- Windows Qt 6.9.3 / MinGW 兼容性验证通过。重建后运行 `project_scaffolder`、`runtime_assembly` 和 `runtime_end_to_end`，3/3 通过（128.73 秒）。
- P2 最终验证使用 Node 24.22.3。完整 Vitest 531/531 通过（14 文件，86.15 秒），TypeScript typecheck 通过。新增的 37 个测试覆盖摘要、Unit 隔离、Qt 类型与 factory 名映射、显式数据绑定和拒绝路径。原生测试覆盖 Legacy v1 字节基线和 Runtime v2 清单与启动。分支交付人工审核。
- P2 独立审查后补齐未知顶层字段诊断、Channel 端点契约摘要和 Qt Unicode 空白校验。修复后完整 Vitest 535/535 通过（14 文件，78.61 秒），TypeScript typecheck 通过。Windows 兼容性 CTest 复跑 3/3 通过（132.88 秒）。

- 2026-10-26（P1.2D，Qt 受限编辑与保存）：基于 PR #61 已合并的 `b45a8c9`，在独立分支接入 v2 工程名、KnownNode 既有声明标量属性和静态端口显示名称编辑。一次性 Node 协议扩展 load/preview/save，复用 TS B2 编辑与 B1 Store；Qt 保留原文/哈希及完整编辑批次，只有保存并复验成功才更新基线。Unknown 内部、身份、锁及关系只读，生成/Build/Export 仍关闭。明确未派发失败保留草稿并允许修复环境后显式重试；请求已发出后结果未知则阻止盲目重试，等待进程退出与显式重读。独立目录、路径及并发/崩溃限制沿用 B1，不宣称跨进程绝对原子性。
- P1.2D 最终验证：主代理亲跑完整 Vitest 494/494（12 文件、0 跳过、79.90 秒）、typecheck 通过；完整 CMake build 71 steps 通过，最终 CTest 33/33、0 失败、229.34 秒，其中 v2 GUI 90/90、0 跳过。首次 CTest 32/33、英文两主题 banner 失败保留为真实失败记录；修复布局后原断言不放宽。独立审查另确认成功回复一致性、退出后旧续接、启动前失败分类三项，以新增真实断言 RED 16 fail/5 pass 复现，再最小修复，专项 GREEN 30/30。同一审查者按冻结修复 diff 增量复核 Ready，无剩余阻塞；未自动合并，不进入下一阶段。
- P1.2D Windows 实测：隔离临时工程中三种字段批量预览成功，标题及画布更新而磁盘哈希不变；错误标量类型整批拒绝且保留输入。Ctrl+S 显示保存并验证、清除 dirty，独立比较磁盘 UTF-8 与手工指定的三处值替换完全一致，其他 opaque、Unicode 转义、数字字面量和特殊键未改。最终修复二进制重开保存文件，零插件显示 UnknownNode 且表单仅有工程名；修改工程名后注入外部文件变化，保存显示 CONFLICT、草稿及外部字节不变。只撤销测试注入后显式保存成功，再以独立可信声明重开，三种值保持、KnownNode 恢复且无诊断。英文亮/暗色、中文亮/暗色与英文暗色表单可见，最后恢复中文亮色、返回 Schema 1 并正常关闭，无遗留进程。通信/提交异常、源下标及完整提示矩阵由自动化覆盖，不冒充逐项人工操作。未调用付费 AI，未修改机器 Schema、旧 ProjectStore、Runtime/Candidate/manifest 或依赖版本；不实现动态端口、布局、插件执行、Core IR 或 v2 生成。
- 2026-10-25（P1.2C 交付复核）：主代理重新运行完整 Vitest，11 文件、478/478、120.82 秒，typecheck 通过；最新远端 main 仍为 `467f8e0`，MVP Tag 不变。实现及审查修复位于独立分支，交付 [PR #61](https://github.com/Chronicle-IRAS/qt-blueprint-generator/pull/61)，base 为 main；等待人工审核，不自动合并、不继续下一阶段。下方 Qt/Windows 验证对应 `c749a36`，此后仅更新验收文档。
- 2026-10-24（P1.2C Qt v2 最小只读接入）：基于 PR #60 合并后的 `467f8e0`，新增一次性 Node 标准输入/输出适配，复用现有 TS Reader/Registry；Qt 独立画布显示 KnownNode/UnknownNode、原始端口、普通 Edge 和声明式 Channel，按 sourceIndex 保留重复 ID 记录，歧义端点不猜测连接。属性和诊断只读可复制；默认零插件，可显式选择独立可信声明文件。v2 模式统一关闭编辑/保存/生成/Build/Export，保留原 Schema 1 路径与工程切换提示，失败不替换当前工程。新增真实 fixture 示例及中英文标签。
- P1.2C 实跑验证：完整 TS 478/478（11 文件、0 跳过）、typecheck 通过；审查修复后的 Qt v2 专项 41/41（含 init/cleanup、0 跳过），完整 CMake build 成功、CTest 33/33、0 失败，308.16 秒。首轮基线 TS459/459、CTest32/32 均亲跑通过；新增功能先观察可导入/可运行实现的断言 RED。独立审查发现 Build/Export 在模态确认框内切入 v2 后继续执行的竞态，以 6 行真实失败复现，再补模式与工程 epoch 的返回后/执行前复核；同时修正默认画布布局和重置布局时的 Dock 状态。同一审查者增量复核 Ready，无剩余阻塞。
- P1.2C Windows 实际验收：主代理启动最终 BlueprintEditor.exe，以真实示例分别加载零插件 UnknownNode 和显式可信声明 KnownNode，看到 3 个节点、原始端口、普通 Edge 与声明式 Channel；选择节点可查看并选择完整属性快照。中英文及浅/深色显示正常；v2 保存/生成/Build/Export 控件关闭、Ctrl+S 不触发保存。读取不存在工程时显示错误并保留当前图，重置布局不显示旧版 Dock，返回 Schema 1 恢复编辑界面；最后恢复中文/浅色并正常关闭。通信、错误版本、重复 ID、模态切换与文件不变性由 QtTest 另外覆盖，不将其冒充逐项人工操作。未调用真实 AI，未改机器 Schema、Schema 1 Serializer/ProjectStore、Runtime/Candidate/manifest 或依赖版本；Node/声明元数据不是插件安装、包完整性验证或沙箱，v2 生成始终关闭。交付独立 PR 等待人工审核，不自动合并。
- 2026-10-23（P1.2B2 独立审查收尾）：只读审查覆盖全部 14 文件及 Reader/Registry/Store 边界，结论 Ready，无剩余阻塞发现。保存入口先检查批次上限再复制，契约拒绝保留冻结 Reader 诊断但不返回候选文本；主代理另复跑专项 86/86、typecheck 与 staged diff 检查通过。信任边界不涵盖恶意 JS Proxy/accessor 调用方或敌意可信描述的任意计算耗时；已披露的 B1 并发/崩溃限制不变。交付独立 PR 等待人工审核，不自动合并。
- 2026-10-23（P1.2B2 受限编辑与安全保存闭环）：基于 PR #59 已合并的 `d0eb638`，新增纯 TS `prepareBlueprintEdits` 和 `saveEditedBlueprintDocument`。仅允许工程名、可信 KnownNode 的既有直接声明标量属性、已有静态端口显示名；节点按 sourceIndex、端口按原数组下标及声明 ID 定位，批量整体通过或拒绝。迭代 JSON 值范围索引仅替换授权标量，其他原始 UTF-8 片段（中文、转义、CRLF、数字字面量、未知字段及 opaque 数据）不变；重复解码键、重叠范围和资源超限拒绝。复用 Reader/Registry 与 P0.3 属性评价，保留无关语义错误但拒绝目标字段及新增契约错误。现有 Ajv 不校验 `__proto__` 的属性约束，因此该字段明确只读，不另建验证规则。
- P1.2B2 保存沿用 B1 的路径、临时文件、哈希冲突及提交后重读流程；绑定原文 SHA-256，并在入口、发布前及复验后检查 Registry 快照。提交前失败不写正式文件，提交后无法确认返回 committed-unverified，不盲目回滚。没有新增依赖、机器 Schema、Qt/C++、Legacy v1 / Runtime v2、Candidate 或 generation manifest 改动；不实现 GUI、布局、通用 JSON 编辑、动态端口、迁移或生成，始终 canGenerate:false。Node 路径竞态、跨进程并发及崩溃持久性边界仍沿用 B1，不宣称绝对原子性。
- P1.2B2 本轮验证：Windows / Node 24.18.1 / npm 11.16.0，全部 Vitest 9 个文件、459/459 通过（原 373 项 + 新增 86 项，0 失败、0 跳过），专项 86/86，typecheck 和 diff 检查通过。先观察可导入实现的行为断言失败，再实现 GREEN；收尾另亲跑 85 通过 / 1 失败，补齐拒绝编辑时的 Reader 属性诊断后全部通过。测试覆盖 10,000 层 opaque、特殊键、批量失败、保存重读再编辑、Registry 变化、磁盘冲突及写入/发布/复验故障。未运行 CMake/CTest 或付费 AI，未修改 Tag/Release。独立只读审查及 PR 交付状态见本轮最终记录。
- 2026-10-22（P1.2B1 审查收尾）：独立审查复现保存中途修改调用方请求对象可改变覆盖哈希基线的问题；新增 3 项回归先确认失败，再于首次异步操作前固定目录、原文、模式及哈希，全部后续阶段使用已验证的绝对目录，不冻结或修改调用方对象。修复后 Windows 完整 Vitest 6 个文件、373/373 通过（原 303 项 + 新增 70 项，0 失败、0 跳过），typecheck 与 diff 检查通过；同一审查者复核 Ready，无剩余发现。74 个本地 Markdown 文件链接检查通过。未运行 CMake/CTest 或付费 AI，不涉及 Qt/C++、现有 Schema/Registry 或生成协议；已创建 [PR #59](https://github.com/Chronicle-IRAS/qt-blueprint-generator/pull/59)，base 为 main，等待人工审核。
- 2026-10-20（P1.2B1 未修改原文的保留式持久化）：基于 PR #58 合并后的 `f52f15d`，新增独立 TS 文档存储与路径策略。复用 Reader 作为结构门禁；结构合法的未知插件、重复 ID 和其他语义错误允许按原文保存，返回完整诊断且不开放生成。支持空目录创建/显式另存为、带 SHA-256 基线的 v2 覆盖及重读复验；同目录独占临时文件完整写入、刷新后发布，不直接截断正式文件。检查祖先目录、生成/导出/旧工程边界、Windows 原生 reparse 属性、硬链接与临时文件归属；清理失败和提交后复验失败明确报告，不盲目回滚。
- P1.2B1 实现验证：Windows 上完整 Vitest 6 个文件、370/370 通过（原 303 项 + 新增 67 项，0 失败、0 跳过），typecheck 与 diff 检查通过；真实 junction 用例执行，原生属性探测正常路径真实执行，额外两个属性异常用例使用定向故障注入。TDD 覆盖初始读取/写入、路径与覆盖保护，以及 6 项续接安全失败；最终哈希检查时序另先复现错误成功，再修复并全量验证。文件安全只保证观察到的冲突和普通提交前 I/O 失败处理，不声称跨进程 CAS、彻底消除路径替换竞态或跨文件/系统崩溃原子性。未修改 Qt/C++、Schema、Registry、生成/Candidate 协议或依赖，未运行 CMake/CTest 或付费 AI；局部编辑、布局与编辑后 opaque 字节保留仍待 P1.2B2。独立审查待完成。
- 2026-10-19（P1.2A 只读 Blueprint v2 文档读取）：从远端 main `4600a05` 创建独立父功能分支，新增 `readBlueprintDocument(sourceText, registry)`。严格 JSON/版本/结构门禁复用现有 Schema，语义检查复用 Registry；结构合法时保留完整原文和解析数据。KnownNode 同时要求精确定义与唯一可信匹配锁，普通属性/端口语义错误保留已识别定义；UnknownNode 保留原始数据及原因。节点视图携带 `sourceIndex`，重复 ID 不覆盖。所有结果深度冻结且 `canGenerate: false`，后续 Registry 变动不改变已返回结果。
- P1.2A 本轮亲跑验证：38 项新增读取测试及原 265 项，共 5 个文件、303/303 Vitest 通过，typecheck 与 diff 检查通过。格式门禁 20 项、语义/可信展示新增 11 项及冻结 1 项均记录了实现前的真实断言失败。独立审查另发现合法深层扩展触发递归冻结栈溢出；以 10,000 层数组复现后改为迭代冻结，保留全部数据且无新增深度限制；同一审查者增量复核 Ready，无剩余发现。无新增依赖，不修改机器 Schema、原 fixtures、P0/Registry 实现、C++/Qt 或生成协议；未执行 CMake/CTest、生成工程或付费 AI。本阶段无保存、opaque payload 原始字节往返、GUI、插件执行或生成能力。PR 等待人工审核，不自动合并。
- 2026-10-19（P1.1 最小 Plugin Registry）：从 PR #54 已合并的 `56d9183` 创建独立分支，新增同步内存 Registry，复用 P0.3 校验整个候选集合后原子发布；支持批量登记/注销、依赖与引用复验、统一发现、精确版本查询、冻结隔离快照及 P0.2 context/完整蓝图验证。零插件空蓝图合法，移除再恢复插件不改变传入图或未知 JSON 数据；不提供原始字节保存、GUI 占位、包安装、插件执行、Host、Graph IR 或生成。
- P1.1 本轮测试：原 219 项加新增 46 项，共 265/265 Vitest 通过，typecheck 退出 0；首次快照/登记 2 项真实断言失败、注销新增 9 fail / 24 pass、验证入口新增 8 fail / 35 pass 均先观察 RED 后实现 GREEN。独立规格/质量 Review 发现稀疏数组带越界数字键可误报操作成功，已以 3 项失败回归重现，再补索引上界检查，专项 46/46、同一审查者收敛复核 Ready，无剩余发现。范围、链接、历史记录与 MVP Tag 检查通过。P0.3 文件仅补充并导出只读类型视图，擦除类型后的 JavaScript 与 main 基线逐字节一致；机器 Schema、原测试/fixtures、依赖锁文件和 C++/Qt 生产路径不变。本轮不运行 CMake/CTest 或付费 AI；最终提交/PR 以交付记录为准，等待人工审核，不自动合并。
- 2026-10-18（PR #54 空插件产品规则）：允许 `assembleTrustedContext([], [])` 返回空可信上下文，结构合法且无插件依赖的空蓝图通过完整验证；只移除描述集合非空限制，不增加空集合短路。缺失插件锁、Target、节点定义和 Bridge 等引用仍有明确诊断，独立锁不能代替缺失描述，传入的解析后图数据及扩展保持不变。新增 7 项回归并移除旧空集合拒绝项，先观察 7 fail / 62 pass，再确认专项 69/69、完整 219/219 和 typecheck 退出 0；独立增量 Review 通过。原 P0.1/P0.2 实现、Schema、C++/Qt 和生成协议未改；本轮不运行 CMake/CTest。
- 2026-10-18（P0.3 声明契约与装配）：新增 Draft 2020-12 Plugin Descriptor Schema、独立描述及蓝图示例，提供 `assembleTrustedContext` 与 `validateBlueprintWithDescriptors`。以独立可信锁校验精确包/API/蓝图版本、依赖缺失/冲突/循环、命名空间所有权、类型/Target/Bridge 引用及节点与 Target 双方支持；完整入口新增静态端口/属性及基数、蓝图依赖锁闭包检查。描述和锁的 metadata 匹配不证明来源或字节完整性，调用方必须先验证可信来源；capabilities 不授予权限。动态端口、Host/Registry、Graph IR、GUI 和实际工程生成未实现，原 Blueprint/Qt/生成协议保持原路径。
- P0.3 本轮验证：原 P0.1/P0.2 的 150 项加新增 63 项，合计 213/213 Vitest 通过，typecheck 退出 0；已观察缺失 Manifest 的真实 RED，并为异步属性 Schema 和非安全整数边界先补失败测试再修复。独立 Review 发现无终止条件的属性 Schema 自引用会抛出异常，已先以两种自引用重现失败，再转换为 NODE_PROPERTIES_EVALUATION 诊断，同时保留正常结构递归；原审查者收敛复核通过，无剩余阻塞发现。JSON、文档链接、范围与历史记录检查通过；最终交付见 PR，等待人工审核。历史 CTest 不作为本轮运行结果；本轮仅运行 TS/JSON 工具，无 CMake/CTest、生成或付费 AI 调用。
- 2026-10-18（P0.2 验证记录）：Node 24.18.1 / npm 11.16.0 下亲自重跑原 P0.1 结构契约与新增语义测试，共 150/150 通过，TypeScript typecheck 退出 0。原五个 semantic-only Fixture 仍通过结构层，并由独立可信描述下的语义层报告相应错误；合法多 Unit/多插件、环与分支、单向类型兼容、基数、Bridge 两侧驱动依赖、冻结输入及诊断稳定性均有覆盖。首次测试记录保留了缺少语义实现时的 5 项预期失败。本轮 C++/CMake 无变更，没有运行工程生成、构建或 CTest，不引用历史构建结果作为当前通过证明。
- 2026-10-16（P0.2 实现边界）：新增独立只读 TypeScript 语义校验，以原机器 JSON Schema 作结构门控，再检查通用 ID/引用、Unit、端口方向/kind/type/声明基数、可信插件锁 metadata、NodeDefinition/目标支持及 Bridge 映射和逐侧必需驱动归属/数量。上下文仅为可信纯数据，不是 Registry/PluginHost；Core 允许多 Unit 与任意领域节点，不增加 Start/End、环或分支业务规则。API 和可读诊断见 `tools/schema-contracts/README.md`。包 digest 仅比较 metadata，不读取或复验包/驱动文件字节；完整 driver interface、属性 Schema、target 业务规则、动态 ID/迁移/保存、IR 与生成能力均未实现。
- 本轮范围与产品验收分开：原 Schema JSON、59 份 fixture JSON、75 项结构测试、C++/Qt、Schema 1、Runtime、旧 manifest 均保持原有路径；没有 Qt 接入、生成/构建或付费 AI 调用。本轮不执行 CMake/CTest，下方 2026-10-12 的构建及 32/32 CTest 是历史证据，不作为 P0.2 本轮运行结果。毕业路线收敛为同一个 Qt 桌面选择 Qt/Embedded target、每份演示蓝图一个 Build Unit、Unit 内多个兼容插件；长期 Core 多 Unit 合法，未来生成能力自行拒绝不支持的 multi-Unit/channel。P0.3 最小描述契约、P1 GUI、P2 Qt、P3 Embedded 与 P4 实际演示仍为后续阶段。
- 2026-10-12（P0.1 验证记录）：Node 24.18.1 / npm 11.16.0 下缓存离线 `npm ci`、`npm test`（75/75）及 TypeScript typecheck 均通过；6 个结构有效 Fixture、48 个结构无效 Fixture、5 个未来语义反例全部按预期验证。语义反例仅结构通过，不能据此生成或执行。Qt 6.9.3 / MinGW GCC 13.1.0 工程完整构建 191 steps 通过，最终增量构建无待构建项；focused CTest 5/5、最终完整 CTest 32/32（340.08 秒，0 failed）。一项既有 Windows picker case-alias 内部 QtTest skip 保持，不声明该平台分支覆盖。新工具未接入 CMake 或 GUI，本轮未读取 AI 凭据、调用付费 AI 或更改生产路径、历史验收及 MVP Tag。
- 2026-10-12（P0.1 Blueprint v2 结构契约实现）：增加 `schemas/blueprint-v2.schema.json`（唯一机器结构定义、Draft 2020-12、本地 $defs）、独立 `tools/schema-contracts` TS/Ajv/Vitest 包和 `tests/fixtures/blueprint-v2` 离线数据。只验证 required/type/enum/摘要语法/命名空间/端点结构与每侧 binding ID 重复；语义 checker、应用 v2 读取器、PluginHost/Registry/Core IR、动态 ID 保存、opaque 原字节保存、驱动与通信未实现，协议仍 Draft。当前 GUI/C++ Schema 1、Qt fixtures、六字段 generation manifest、Candidate/import 协议和生产构建路径未改。新核心服务/protocol/NodeRegistry/IRCompiler/AIProvider 优先评估 TS/Node；C++/Qt 保留，Cordis 仍为候选，Python 仅按具体 SDK/tool 需求评估、不预设 Worker。此记录不替代后续独立 review 与最终验收记录，原验收历史保留。
- 2026-10-12（当前基线确认）：Runtime Assembly Phase 1 的 PR #50 已于 2026-10-11 合入 `main`，合并提交为 `843138c0a5f295eefaf1799a4a8e92656275f301`。下方“等待 PR / 未调用真实付费 AI”等记录及使用指南对应文字保留为首次交付时的历史快照；当前状态以本组新增记录为准。legacy v1 `create()` / `start()` 原字节产物、Runtime v2 `createRuntime()` / `startRuntime()` 固定 factory、六字段 generation manifest 和候选/ExternalCode 导入协议均未改变。
- 2026-10-12（Runtime v2 真实验收完成）：在上述 main 基线上，`Start → 一个 LogicModule → 一个末端 UiPage → End` 通过生产客户端向 DeepSeek `deepseek-flash` 发出 2 次真实请求，均 HTTP 200；总 Token 14,260 = 输入 2,687 + 输出 11,573（已含推理 10,733，不能重复累计）。两个原始 implementation `.cpp` 经 Candidate Review 原样 Accept，无手改、重试或重新生成；首次完整 `generated_app` 构建通过。原工程真实执行 `execute()`、传递 QString、用可见 QLabel 显示收到的数据并正常退出 0；生产 Export 后独立完整重建、真实执行/传值/显示与正常退出 0 同样通过。
- 生成工程测试边界：原工程和独立 Export 各自仅有 `scaffold_smoke` 1/1，通过不代表有 AI 模块专用单元测试。首次 main 完整 CTest 32/32（627.74 秒），QtTest 汇总 993 pass / 0 fail / 1 个既有 Windows case-alias picker skip。2026-10-12 完整复核命令因显式停止被取消（退出 1），不记为全套通过；取消前 3 项已完成通过，余下 29 项单独补跑全部通过（254.19 秒），核对 3 + 29 个名称恰好覆盖全部 32 项，汇总仍为 993 pass / 0 fail / 1 skip。
- 中断与适用范围：一次 Export 运行已显示正确数据，但用户 Esc 停止桌面自动化后测试工具超时强制结束；该记录保留，不计为生命周期通过，也不归为产品缺陷。续验仅重启相同原始二进制并正常关闭。证据在本地验收报告中核对，本仓库仅记录摘要，不提交原始响应、凭据或本地证据链接。本次只覆盖一个 LogicModule 和一个 UiPage 的线性样例，不扩大为任意蓝图可靠性、嵌入式或插件实现的证明；未修改生产代码或版本发布。
- 2026-10-12（插件平台设计，Draft）：新增平台架构、蓝图 Schema v2 和 Plugin API v1 文档，明确 Qt Desktop Editor 与 Qt Target Plugin、独立 Build Unit、显式 typed Bridge/Channel、包/定义/API/蓝图/工作区版本及兼容与信任边界。长期路线包含首个 Embedded 目标真实交叉编译，毕业范围不要求烧录或硬件运行；TypeScript/Cordis Sidecar 仅为可选且需先验证的方案。此轮仅改 7 个文档文件，没有实现插件 registry、v2 读取器、多 Unit、嵌入式适配或通信，也未冻结新协议。多语言文档的早期 Qt/Python 方案保留为归档提案。
- 2026-10-11（PR #50 兼容性 Review 修复，等待人工复审）：恢复 AI 菜单及节点右键菜单的明确 legacy v1 模块生成动作，默认工具栏仍为 runtime v2；运行时仅对 LogicModule / UiPage 可用，旧版还支持 Decision，两者共享单选、生成中及审核中的门禁。每个 QAction 显式选定模式，不按工作区版本或校验失败自动回退，不改变 Runtime Assembly、manifest、Candidate 或文件保护。新建及已有 v1/v2 工程均经 GUI 生成和真实 Candidate Accept 验证；已有工程先真实接受 prior candidate，再新增候选，原文件和 accepted manifest/batch 记录保持不变。双向版本拒绝及运行时拓扑拒绝均验证零 provider 调用、零磁盘写入。独立规格审查及质量/安全终审均通过，Ready、无未解决 Critical / Important / Minor；本轮在既有 PR #50 追加普通 fix 提交并等待人工复审，不合并、不重写历史；下面 Phase 1 记录保留为首次交付时的证据。
- 本次修复先以可编译回归复现：workflow 4 pass / 10 fail、菜单 2 pass / 1 fail、语言 2 pass / 2 fail，均明确检出缺失旧版动作或错误 Decision 启用。最小修复后完整构建成功，专项 CTest 6/6（53.91 秒）、完整 CTest 32/32（258.75 秒）通过；32 份 XML 完整可解析，共 993 pass / 0 fail / 1 个既有 Windows 大小写别名 fixture skip。生成与导出运行时工程仍各自 CTest 4/4 并实际启动；250 条译文与源码匹配，无缺失、重复或未完成项。未调用付费 AI、未读取密钥，MVP Tag 未变，原工作区未提交内容未动。
- 2026-10-11（Runtime Assembly Phase 1 完成验证，等待 PR 审核）：基于 `main` 的 `bb7fc4bb5e6e691e007f1bfea25445faa4ae29fc` 在独立 `feature/runtime-assembly-phase-1` 工作树实现线性运行时。GUI Generate 使用新增 `startRuntime()` / `createRuntime()` 创建 v2 工程；原 `start()` / `create()` 继续生成 module-only v1 原字节产物，旧工作区不自动迁移，旧工程可继续 Build / Export。manifest 严格保持原六字段，仅接受版本 1 / 2；主入口、控制器、CMake 和契约仍受保护，AI 只能提供当前节点实现和测试，并定义固定 factory。独立规格审查、代码质量与安全复审无未解决 Critical / Important；本阶段仅交付指向 main 的 PR，不自动合并，也不启动后续阶段。
- 本轮 TDD 证据：全新基线完整 CTest 30/30（204.04 秒）通过；先加入行为测试并确认可以编译，再观察 Red：runtime assembly 26 pass / 10 fail，runtime end-to-end 2 pass / 2 fail。基于冻结的 `bb7fc4` v1 产物建立 golden，记录 16 个受保护文件哈希，用于检查 legacy 原字节兼容。新增 runtime 专项 CTest 2/2（153.09 秒）通过，runtime assembly 36 项及 runtime end-to-end 5 项无失败；生命周期专项 CTest 2/2（71.95 秒）通过，工作区集成 21 项、持久化 23 项无失败或跳过。
- 最终完整构建成功，完整 CTest 32/32（并行 4，226.39 秒）通过；32 份完整可解析 QtTest XML 共 984 pass / 0 fail / 1 skip，唯一跳过为 Windows 无法通过真实选择器创建大小写别名的既有 ExternalCode GUI fixture，后端保护测试仍实际执行。新生成工程与导出工程各自 CTest 4/4，并实际启动生成应用验证执行与页面显示；100% / 150% 画布局部重绘及中英文、主题回归均通过。首轮完整回归发现两组旧 GUI 生成 fixture 仍使用 v1 或不支持的运行时契约，仅调整生成用例的数据准备，保留通用序列化丰富 fixture 及所有原生命周期断言，并新增零 AI 调用、磁盘与源码草稿不变的拒绝回归。外部日志辅助脚本的重复 XML 参数已去重并重新完整验证，未改动产品代码。仓库文件敏感模式扫描无命中，MVP annotated Tag 对象及其指向未变。
- Phase 1 语义与边界：支持 `Start → 零个或多个 LogicModule → 可选唯一末端 UiPage → End`，顺序沿 Flow；输入只取直接前驱同名、同声明类型的输出，第一个模块 Inputs 为空。启动时核对精确输出键、值有效性与 Qt 类型；页面 factory 接收 Inputs 并复制保留数据，控制器显示和持有页面跨 Qt 事件循环，仅逻辑链直接退出。不支持 Decision、ExternalCode 运行时、标签、分支、合流、环、并行、多/非末端页面、UiPage 输出、Start/End 端口、外部初始输入、自定义类型或隐式转换；六类节点编辑仍保留，没有新增 GUI Run、行级 Review、AI 返工或前端框架。
- 新增离线 `runtime-linear` fixture 与端到端测试实际启动生成应用，检查执行顺序、传值、页面显示与生命周期，并覆盖缺失 factory 的完整应用链接失败及导出后独立构建运行。fixture 自行退出，普通生成应用不会自动退出。本轮未调用真实付费 AI；此前 MVP 的简单 LogicModule DeepSeek 实测属于 legacy v1，不是 v2 factory 的真实模型验收。README、使用指南和路线文档已同步当前产品语义与验证边界。
- 2026-10-10（源码发布）：`v0.1.0-mvp` 源码 Pre-release 已发布，`main` 为 `bb7fc4bb5e6e691e007f1bfea25445faa4ae29fc`。下方发布准备及等待人工合并的文字保留为当时的历史记录。
- 2026-10-10（发布收尾）：PR #48 已合入远端 `main`，合并提交 `33503f85308a93d7ab68b96db9031faa42449f1d`；Candidate Review Unicode 草稿与 Diff 缺陷已修复，原 MVP 14 项验收标准均通过。下方“待合并修复”的记录描述初轮验收时的历史状态，当前结论以 `doc/mvp-acceptance-report.md` 为准。
- 2026-10-10（真实 AI 验收）：在上述 main 使用一个有效的 `Start → LogicModule(add_one) → End` 蓝图和独立临时 Workspace，经生产 OpenAI-compatible 客户端调用 DeepSeek `deepseek-flash`，HTTP 200。一次真实请求返回三个候选文件；通过生产 Candidate Review 控件原字节接受后，Manifest 全部 accepted，受保护文件哈希未变。工作区真实 CMake 配置/编译成功、CTest 2/2；Export 哈希复核后，导出工程独立构建及 CTest 2/2 成功。输入 810、输出 578，共 1388 tokens；未查询实际账单。仅覆盖一个简单 LogicModule，离屏 GUI 测试不等同真人桌面点验。
- 2026-10-10（发布准备）：独立 `chore/mvp-release-finalization` 分支整理验收报告、README、双语 `v0.1.0-mvp` 发布说明及密钥忽略规则。全新完整构建成功，最终 CTest 30/30（234.22 秒）通过，导出登录示例 4/4；30 份 QtTest XML 无失败，仅有 Windows 大小写别名 GUI fixture 的平台限制跳过。120 个跟踪文件与本地源码 ZIP 清单一致，已知凭据精确匹配和通用密钥扫描无命中，未混入二进制或本机实测日志；本轮无额外付费 API 请求。本阶段只提交指向 main 的 PR，须人工合并后再验证最终 main、创建 annotated Tag 和源码 Pre-release。Runtime Assembly、行级 Code Review、AI 返工尚未实现，本任务未启动后续开发。
- 2026-10-10：基于最新远端 `main`（`c009bab`，已合并 PR #45/#46/#47）完成原 MVP 逐项验收，完整构建和基线 CTest 30/30（240.51 秒）通过。独立复核另外发现 Candidate Review 普通编辑会将未编辑的 NBSP / U+2028 归一化，并漏掉对应 Diff；在独立 `fix/mvp-candidate-unicode` worktree 中先以字节及高亮回归检出四处失败，再最小修复草稿与 Diff 的原始文本读取。
- 修复后的 Candidate Review QtTest 24 项通过，最终完整构建与 CTest 30/30（237.78 秒）、导出示例 4/4 通过；独立 Review Ready，无未解决问题。测试明细仅跳过 Windows 无法创建大小写别名文件的 GUI fixture，其他文件保护及画布像素回归实际执行。未调用真实 AI，历史真实联调证据与人工验收边界见 `doc/mvp-acceptance-report.md`；当前 main 须先合并修复 PR 才能正式收口验收，未实施后续运行时装配。
- 2026-10-09：从远端 `main`（`cb05233`）创建独立 worktree 和 `feature/issue-32-main-integration`，普通合并 `feature/issue-32-workspace-editor`（`c17d66c`，包含 PR #44）。保留 main 的蓝图持久化、ExternalCode GUI 与原有安全校验；引入工作区浏览、编辑、安全保存、Build/Export 预检、目录选择、scaffold 错误详情和画布局部重绘修复。原工作区的未提交修改及数据未动，集成分支等待指向 main 的 PR 审核。
- 冲突处理：CMake 源文件及翻译目标取并集，翻译目录保留两套界面文本，进度文档保留双方历史。MainWindow 仅保留一套初始化和关闭入口，按蓝图、源码的顺序确认未保存修改，再执行关闭清理；成功的新建、打开和另存为不擅自切换工作区。关闭中已明确完成的首次保存仍按原有项目身份规则清理旧上下文，随后取消源码提示不会回滚该保存；同目录保存后取消则保留原会话。
- 独立规格 Review 通过；质量 Review 发现并修复了原工作区编辑器的 Unicode 保存转换与分隔符越界问题。先复现 5 类字符的字节变化及删除分隔符时的越界，再统一使用原始文本表示并记录原始段落分隔符；文件路径、磁盘身份、哈希、manifest 及只读保护逻辑保持不变。修复复审结论 Ready，无剩余 Important/Critical。README、使用指南及路线文档已同步，未来的运行时装配和 AI Review 未实施。
- 验证记录：main 基线 CTest 27/27；集成专项 CTest 9/9；交叉生命周期 QtTest 19 项、Unicode 专项 13 项均通过。100% 与 150% 缩放的画布像素回归各 55 项通过且无跳过；249 条译文与源码一一对应，无未完成或重复项。集成首轮完整 CTest 30/30（404.42 秒）通过；Unicode 修复后重新完整构建，最终 CTest 30/30（并行 4，185.23 秒）通过。独立规格及质量复审均通过，冲突标记和差异空白检查无异常。全部使用离线替身，未调用真实 AI。
- 2026-10-09：处理 PR #46 的两条 UX 评论：源码根目录与文件选择拆分，支持跨多个选择框累积待选相对路径，再统一导入或确认后重新导入；移除、清空、取消选择不写盘，源根目录或待选清单变化会拒绝旧操作。新增类型化导入状态检查，全新节点（含默认空说明）显示“未导入”；现有目录、关联工程快照及当前窗口已见过的导入缺失清单仍报错。现有清单格式、严格验证和只读生成策略保持不变。
- 本轮验证：导入器 97 项通过，GUI 64 项通过、1 项因 Windows 文件系统不能容纳仅大小写不同的两个文件而跳过（后端别名拒绝测试仍全部通过）；相关 CTest 4/4、完整 CTest 27/27（91.18 秒）通过，215 条译文无缺失或未完成项。新增真实分目录选择、待选列表操作、过期源选择拒绝、初始状态、清单损坏及关闭后重开关联工程的回归覆盖；未调用真实 AI。
- 2026-10-08：完成 ExternalCode GUI 集成，节点属性面板可管理已应用的接口契约、明确选择 C/C++ 文件导入、查看 SHA-256 与只读源码、验证完整性及确认后重新导入。复用现有清单和事务写入；重新导入仅替换原路径清单，不删除或接管未知文件。管理上下文绑定蓝图、节点、工作目录与项目身份，切换后失效；生成、候选审核和构建中禁止写入。保留 main 的持久化及文件保护机制，未带入 Issue #32 Workspace Editor 集成分支代码。
- 本次验收：导入器 77 项、GUI 52 项、画布 62 项、语言 12 项通过；相关 CTest 8/8、最终完整 CTest 27/27（96.86 秒）通过。独立规格与质量 Review 均无未解决问题，209 条翻译无缺失或未完成项。未调用真实 AI。新增按钮使旧测试中未显示窗口的 Apply 高度为 0，已仅补齐四处测试的显示/曝光准备，原鼠标点击与断言保持不变。
- 2026-10-08：完成蓝图工程持久化，File 菜单支持新建、打开、保存和另存为；语义与节点布局分别写入 `blueprint.json`、`layout.json`，支持布局恢复、未保存提示和撤销/重做。加载失败保留当前工程，切换或关闭后清理旧生成请求与候选审核上下文；保存保护生成工程目录，布局不改变生成 IR。
- 2026-10-08：新增工作区目录选择，支持中文路径、空目录及未保存修改确认；生成前的 scaffold 初始化失败显示具体本地原因并保留旧工程。修复分数显示缩放下背景网格局部重绘留下细线的问题，补充目录选择、错误保护和分数 DPI 重绘回归。后续应用原型生成与代码评审路线见 `doc/project-roadmap.md`。
- 2026-10-08：完成 Issue #32 Phase 3，构建与导出前统一处理 Workspace Editor 未保存修改并同步活动工作区；保存失败或取消会阻止操作，构建失败后可继续编辑、保存并重新构建。
- 2026-09-24：完成 Issue #32 Phase 2，Workspace Editor 支持普通文本文件编辑与安全保存、未保存状态提示和切换/关闭确认；受保护文件继续只读，并覆盖中英文及主题切换回归。
- 2026-09-24：完成 Issue #32 Phase 1，新增 generated-project 文件树、UTF-8 只读预览与可重新打开的工作区编辑器入口，包含路径边界、受保护文件分类、中英文及工作区切换回归覆盖；编辑和保存留待后续阶段。
- 2026-09-22：完成 Issue #28，画布空白区域按住左键拖动平移视图（平移中显示闭合手形，松开即结束），拖动节点或端口时不再触发平移，按住 Shift/Ctrl 拖动空白区域仍为框选；滚轮改为以鼠标位置为中心缩放并保留 25%–300% 限制，平移中滚轮缩放可用；复用现有 Fit View / Reset View，并补充画布交互 GUI 回归测试。
- 2026-09-22：完成 Issue #39，新增独立暗色 palette 并在 `View / 视图 → Theme / 主题` 运行时切换 Light/Dark；切换后 Qt Palette、stylesheet 与画布网格、节点、连线同时刷新（连线笔色改为绘制时读取主题，候选审核窗口在主题变化时重建 diff 高亮），选择通过 `QSettings` 的 `ui/theme` 记忆并在下次启动恢复，未知值回退亮色，语言切换不影响已选主题；补充主题切换、对比度与画布渲染回归测试。
- 2026-09-22：完成 Issue #29，画布空白处、节点和连线分别提供右键菜单（添加节点/全选/适应视图/重置视图、编辑/生成/删除、删除连线）；菜单复用现有 QAction 与业务逻辑，删除统一走 `BlueprintScene::deleteSelectedItems()`，右键未选中对象时切换为唯一选中、右键已选对象时保留多选、右键空白不改变选择，并补充菜单与语言切换回归测试。
- 2026-09-22：完成 Issue #34，画布选中节点或连线后可按 `Delete` 直接删除，连线支持点击选中并显示选中高亮；工具栏与键盘共用 `BlueprintScene::deleteSelectedItems()` 删除入口，删除继续进入既有 Undo/Redo，文本输入控件中的 `Delete` 仍用于编辑自身内容。
- 2026-09-22：完成 Issue #30，生成前的蓝图校验失败不再只显示一条泛化提示，改为在独立对话框中列出全部 BlueprintValidator 诊断（含 nodeId / edgeId），并与 AI 服务失败明确区分；补充 Controller 与 GUI 回归测试。
- 2026-09-22：完成 Issue #31，节点卡片、Properties Inspector 与双击编辑对话框以只读方式展示真实 NodeType，支持中英文切换；节点名称与类型显示名相同时卡片只显示名称，避免重复副标题，并补充相关 GUI 回归测试。
- 2026-09-22：Issue #19 已通过 PR #27 提交审核（`Closes #19`）：https://github.com/Chronicle-IRAS/qt-blueprint-generator/pull/27 ，实现提交 `c82fba0` 已推送，Issue 标记为 `in-review` 并保持开启。统一浅色主题、面板/对话框布局、节点悬停与选择、长文本提示和缩放网格已实现。独立规格审查与质量复审通过，无未解决阻塞项；AI 保存按钮强调样式、节点端口提示翻译与运行时刷新反馈均已通过失败测试复现并修正。停止等待用户审核，不自动合并或开始下一任务。
- 最终完整构建与 CTest `22/22 passed`（124.44 秒）；中英文、100%/125%/150%/200% 共 32 个离屏截图的按钮/输入框几何检查无异常，代表性截图已复验。160 条翻译与源码提取完全一致、无未完成项，密钥模式扫描无命中。未调用真实 AI。原生 Qt 专项测试已通过；离屏缩放模拟不等同于实际显示器/多屏完整人工验收，检查步骤见 `doc/visual-style-verification.md`。
- 2026-09-21：用户已合并 PR #26，远端主分支为 `d94db17`，Issue #18 已关闭。Issue #19「编辑器视觉样式」已从最新主分支建立 `feature/issue-19-editor-visual-style`，远端标记 `in-progress`；计划见 `doc/plans/2026-09-21-issue-19-visual-style.md`。当前正在实施统一浅色主题与布局，尚未验收或交付。
- 此前 Issue #18 通过 PR #26 提交审核（`Closes #18`）：https://github.com/Chronicle-IRAS/qt-blueprint-generator/pull/26 。实现提交 `afdd055`、`11c6fe1` 均已推送；当时标记 `in-review` 并停止等待用户审核，现已合并。
- 2026-09-21 最终验收：提示词契约路径修正后完整构建与 CTest 再次通过，`21/21 passed`（140.53 秒）。第二次真实 GUI 调用退出码 0，批次 `generation_812fd4d7e9d74a73a2dcad648ee32046`，模型 `deepseek-flash`；1 个 pending 文件、0 个接受文件，已确认候选引用 `modules/logic/contract.h`。生成代码未被自动接受、编译或执行；验收范围为真实生成、严格校验、持久化及 GUI 审核展示，不保证任意模型输出业务正确。
- 2026-09-21：Issue #18 候选审核与主窗口接入已实现：工具栏/AI 菜单生成、节点状态及取消、双栏逐行对照、原候选/编辑草稿接受、拒绝、取消剩余、持久冲突提示与显式覆盖确认。修改蓝图语义或工作目录会使旧请求/审核失效；中英文切换保留草稿和状态。
- 新增离线测试覆盖真实 MainWindow 到审核窗口的 Fake 流程、同步返回、过期响应、三类可生成节点、文件修改冲突与旧预览拒绝。候选审核专项 18 项、GUI 专项 9 项通过；独立规格审查与质量审查均通过，无未解决阻塞项。完整构建与第一轮 CTest `21/21 passed`（178.77 秒），158 条翻译全部完成，源码/文档密钥模式扫描无命中。
- 真实 DeepSeek GUI 链路已验证成功：使用临时虚构“整数加一”蓝图与已保存 Provider 设置（`deepseek-flash`），实际触发主窗口 Generate、保存候选并显示文件列表。第一批 `generation_4b25df6df9574bfe8163a7a6b6c83791` 为 `active`，1 个 pending 文件，0 个接受文件，没有执行模型代码。检查候选后补充了提示词中的实际契约 include 路径；该回归已先确认失败，再修正并通过独立复审。
- 2026-09-20：Issue #18 第一组生成控制器已完成。支持请求上下文快照、契约提示词、180 秒超时、脱敏错误分类、取消与过期结果隔离，仅保存待审核候选。独立质量审查发现的选择引用重入问题已通过失败测试复现并修复，复审无 Critical/Important；控制器 CTest 复验通过（13.02 秒）。候选审核与主窗口联测仍在收尾，整个 Issue 尚未完成。
- 2026-09-16：恢复 Issue #18 开发，确认上轮子代理均已停止。生成控制器、候选审核与主窗口接入已重新分配；候选列表空壳与主窗口生成入口的失败测试已确认。实现与完整验收仍在进行，尚未交付。
- 2026-09-15：用户已合并 PR #25；远端主分支合并提交 `9959917`，Issue #17 已关闭。
- 下一目标 Issue #18 已启动，远端标签为 `in-progress`；新分支 `feature/issue-18-ai-generation-review`，计划见 `doc/plans/2026-09-15-issue-18-generate-review.md`。当前先实现 GUI 生成控制，再实现候选审核与主窗口接入。

- #17 已通过 PR #25 交付并由用户合并（`Closes #17`），远端 Issue 已关闭并移除 `in-review` 标签。Task 4 提交为 `f6d7fc6`；设置、连接测试和双语界面提交依次为 `310da60`、`1228038`、`493d0bc`。

- 最终复验（2026-09-15）：完整构建成功，CTest `18/18 passed`（82.30 秒）；101 条翻译完成；窗口离屏启动通过；源码与文档密钥模式扫描无命中。

- #17 Task 4：手工真实集成工具及 README/使用指南已实现，独立最终复核 Ready。新增离线测试覆盖安全摘要、匹配请求超时、候选路径约束、junction 拒绝和同步客户端完成；既有 18 项离线回归通过。
- 2026-09-15 真实 DeepSeek 验证成功：`deepseek-flash`、HTTPS Chat Completions、180 秒上限，工具退出码 0。实际经过提示词编译、模型调用、严格响应校验和候选持久化，得到 2 个 pending 文件；没有自动接受或执行生成代码。
- 真实验收工作区：`C:\Users\Lenovo\AppData\Local\Temp\blueprint-ai-manual-PgZSWO`；候选批次 `manual_11e8ace27bb8454aac22e6dd0d698f58`。密钥仅传入验证进程环境，记录不含密钥。
- #17 核心 AI 生成及设置界面已实现；窗口内完整生成/候选审核入口按后续 #18 处理。Issue 保持开启，等待交付 PR 合并。

- 当前开发分支：`feature/issue-17-ai-provider-settings`，基于最新远端 `main` 的 `96a9c93`（Issue #15 PR #24 合并提交）。
- 当前项目路径：`C:\Users\Lenovo\DeskBox\毕业设计相关\毕设\project`。
- MVP 基线：`doc/mvp-implementation-plan.md`；当前实施计划：`doc/plans/2026-09-11-issue-17-ai-provider-settings.md`；完整使用说明：`doc/project-usage-guide.md`。
- `doc/multilanguage-development-design.md` 描述 C++/Python 混合实现的后续规划；当前任务和使用指南只说明已经实现的功能。
- Task 1「建立可构建、可测试的 Qt 工程」已完成并通过规格与代码质量审查。
- Task 2「蓝图领域模型与 JSON 往返」已完成并通过规格与代码质量审查。
- Task 3「蓝图静态验证」已完成并通过规格与代码质量审查。
- Task 4「实现节点画布」已完成并通过规格与代码质量审查。
- Task 5「实现 IR 与提示词编译」已完成并通过规格与代码质量审查。
- Task 6「实现 AI 客户端与安全响应解析」已完成并通过规格与代码质量复核。
- Task 6 的 PR #6 已经用户授权合入 `main`。
- Task 7「实现确定性工程骨架与候选代码流程」已完成，通过规格和最终质量复核，完整构建与 CTest `8/8 passed`。
- Task 7 的 PR #7 已由用户合入 `main`，已拉取并确认合并提交 `dda7179`。
- Task 8「实现外部代码黑盒导入」已完成，通过规格和最终质量复核；完整构建、CTest `9/9 passed` 和独立集成链路均通过。
- Task 8 的 PR #8 已由用户合入 `main`，已拉取并确认合并提交 `70a3d9f`。
- Task 9「实现构建验证与项目导出」已完成；主实现为 `6519955`，质量复核修复为 `4bc109e` 和 `c56c843`，规格与最终质量复核均通过。最终专项 Qt Test `28 passed`，最终完整构建和 CTest `10/10 passed`（45.53 秒），独立导出/构建集成验证退出码 0。
- Task 9 的 PR #10 已由用户合并，已确认合并提交 `b89202c`。
- Task 10 离线登录端到端验收已完成，主实现 `42cdd6e`、质量调整 `150c044`；规格与最终质量复核均通过。完整构建与 CTest `11/11 passed`（66.54 秒），导出示例测试 `4/4 passed`；质量调整后的两种导出专项均通过。
- Task 10 的 PR #11 已于 2026-09-09 合入远端 `main`，合并提交为 `43ecdb3`。
- 中英文界面切换已在 `feature/bilingual-ui` 实现：运行时切换、选择持久化、稳定控件标识和完整当前界面翻译均通过测试。
- 中英文界面 PR #12 已合入远端 `main`，合并提交为 `4e2378e`。
- 项目使用说明 PR #20 已合入远端 `main`，合并提交为 `6e16bac`。
- 远端 Issue 按依赖、关键程度和更改幅度排序为 #16、#14、#13、#15、#17、#18、#19；均已标记 `enhancement` 和 `ready-for-agent`。
- #16 已通过 PR #21 合入远端 `main`，合并提交为 `4f0bce6`。
- #14 已通过 PR #22 合入远端 `main`，合并提交为 `c6f0623`；双击节点直接编辑全部属性及 Inspector 同步功能已成为 #15 的基线。
- #13 已通过 PR #23 合入远端 `main`，合并提交为 `55b9557`；端口拖拽连线已纳入当前分支。
- #15 已在独立分支完成共享结构化属性控件及两处入口接入：输入/输出按端口表格编辑，约束/验收标准按字符串列表编辑；BlueprintDocument、JSON Schema、Serializer 和 IR 保持不变，全量验证及独立复核均已通过。
- #15 已通过 PR #24 合入远端 `main`，合并提交为 `96a9c93`。
- #17 已启动：范围限定为 OpenAI-compatible Provider 设置、环境变量密钥来源、离线可测的 Test Connection、真实 DeepSeek 手工联调工具与说明；普通生成和候选审核 GUI 留给 #18。
- #17 已确认当前 DeepSeek 官方默认兼容配置为 `https://api.deepseek.com/chat/completions` 与 `deepseek-flash`；自动化测试仍全部禁止访问真实网络。
- #17 Task 1 已完成非秘密 Provider 设置边界：仅持久化 Provider、Endpoint、Model 与凭据来源，API 密钥只检查 `BLUEPRINT_AI_API_KEY` 是否可用；损坏凭据来源、非 HTTPS/带 user-info/query/fragment 的 URL、空白或带首尾空白的模型均被拒绝。
- #17 Task 1 已通过独立规格与质量复核；最终结论为 `SPEC COMPLIANT` / `Ready`，无 Critical、Important 或 Minor。
- #17 Task 2 已完成结构化且脱敏的 AI 错误模型、OpenAI-compatible HTTP/provider 分类和一次性连接测试器；普通生成继续保持原有字符串失败信号，且不会发送探测专用字段。
- #17 Task 2 已通过独立规格与质量复核；最终结论为 `SPEC COMPLIANT` / `Ready`，无 Critical、Important 或 Minor。所有自动化网络测试均使用 Fake 或注入式网络替身。
- #17 Task 3 已完成双语 AI Provider 设置对话框和主窗口入口：支持 Endpoint、Model、环境变量凭据来源/可用状态、使用未保存草稿的 Test Connection、Save/Cancel 与安全错误状态；界面没有明文 API key 输入。
- #17 Task 3 已通过独立规格与质量复核；最终结论为 `SPEC COMPLIANT` / `Ready`，无 Critical、Important 或 Minor。普通生成/候选审核 GUI 仍留给 #18。

## 已完成提交

- `edc5d96 test: define structured node editor behavior`
  - 先建立结构化属性控件的失败测试，确认缺少组件接口时按预期编译失败。
- `4483efe feat: add reusable structured node editor`
  - 新增可复用属性组件，覆盖端口和字符串列表的增、改、删及无损字段转换。
- `fc18d9b feat: use structured node editing in both workflows`
  - 画布双击对话框与右侧 Inspector 改用同一组件，保留单次提交的 Undo/Redo 行为。
- `84a6e4b feat: translate structured node controls`
  - 完成结构化控件的简体中文翻译并移除过时 JSON 界面文本。
- `fa68b41 test: cover schema and language preservation`
  - 增加 GUI 数据到 Serializer 的往返验证，以及运行时切换语言不丢失草稿的测试。
- `ca21a3a fix: preserve missing structured cells as empty values`
  - 对缺失的表格单元格按空字符串读取，避免异常控件状态导致空指针访问，并补充回归覆盖。

- `a6a8bad fix: suppress cancelled port drag gestures`
  - 取消端口拖拽后抑制同一左键手势余下的移动和释放，避免退化为节点移动并污染撤销栈。
  - 回归测试覆盖取消后继续移动，以及 Connect 模式与端口拖拽互相接管；复核结果为 Critical、Important、Minor 均无。
- `293bfd8 feat: add direct port drag connections`
  - 支持从输出端口拖出临时曲线、有效输入端口绿色反馈、有效释放创建 FlowEdge，以及 Esc、右键和无效释放取消。
  - 有效连线复用现有标签和撤销栈；专项测试覆盖 Decision `true`/`false`、旧 Connect 操作、节点移动，以及取消后不产生伪移动命令。
- `fd33bd7 test: define port drag connection behavior`
  - 先建立端口拖拽的失败测试，确认实现前缺少端口命中与高亮接口。
- `3b23c76 docs: plan issue 13 port drag connections`
  - 记录 Issue #13 的交互范围、测试先行步骤、文档更新和 PR 约束。

- `b31d446 docs: plan issue 16 dock recovery`
  - 记录 #16 的测试先行步骤、实现范围、双语文本和交付约束。
- `2165f85 feat: restore editor docks from view menu`
  - 新增 View 菜单、两项 Dock 恢复入口、默认布局复位和 Build/Export 工具栏入口。
  - Qt Linguist 目录扩展到 60 条完成翻译；GUI 测试覆盖可见性、勾选状态、布局区域、动作复用和中英文切换。
- `75cc61e test: cover dock reset and toolbar build state`
  - 补充 Reset Layout 从隐藏/错位状态恢复，以及工具栏 Build 在同步拒绝、异步运行和失败后的状态同步测试。
  - 突变验证确认删除 Dock `show()` 或异步完成后的 action 恢复都会使测试失败。
- `b25ef46 docs: add project usage guide`
  - 新增 `doc/project-usage-guide.md`，覆盖环境、构建、启动、画布操作、离线示例、工作目录、AI/外部代码使用边界及常见问题。
  - README 改为稳定项目首页，删除 Task、分支、PR 和测试耗时等开发过程记录。
- `8935068 docs: clarify blueprint serialization usage`
  - 明确 `BlueprintSerializer::toJson()` 只负责序列化，文件写入由调用方完成。
- `d1a13c2 docs: plan bilingual UI switching`
  - 记录中英文运行时切换、持久化、翻译资源、测试和交付范围。
- `d281bfb feat: add English and Chinese UI switching`
  - 使用 Qt LinguistTools 和内嵌 `.qm` 资源实现英文与简体中文即时切换。
  - `QSettings` 保存选择；语言变化只重译界面，不改写现有蓝图数据。
  - 新增 `language_switch` 测试，覆盖菜单触发、控件刷新、节点数据保持、重启恢复和非法语言拒绝。
- `676e666 fix: avoid writing default language settings`
  - 启动时只读取并应用已保存语言，不再把未显式选择的默认英文写入设置。
  - 回归测试覆盖默认设置缺席，以及非法语言不会覆盖最后一次有效选择。
- `8456049 docs: record Task 10 acceptance kickoff`
  - 基于 Task 9 合并提交 `b89202c` 建立 Task 10 独立分支并记录基线。
- `42cdd6e test: verify end-to-end blueprint generation`
  - 新增六节点登录蓝图、三模块 Fake 响应和真实构建/测试的端到端验收。
  - 覆盖模型失败不写盘、人工修改默认覆盖拒绝，以及可选的演示导出目录。
- `150c044 test: avoid inspecting rejected demo export destinations`
  - 可选演示导出先由导出器校验目标，不再提前遍历可能被拒绝的目录；成功导出后仍核对全部文件字节。
  - 默认临时导出专项 `1/1 passed`（20.50 秒），指定新空目录导出专项 `1/1 passed`（21.83 秒）。
- `eee76c9 docs: record Task 9 kickoff from merged Task 8`
  - 基于已合并 PR #8 创建 Task 9 独立分支并记录基线。
- `6519955 feat: build and export generated Qt projects`
  - 异步 CMake 服务、构建日志面板、工具链参数输入和空目录暂存导出。
  - 外部源码映射、人工修改保留、路径/清单验证和 Windows 重命名失败清理测试。
- `4bc109e fix: protect build invocation controls`
  - 拒绝覆盖服务所有的 CMake 源码/构建目录和切换执行模式的配置参数。
  - 修复 CMake 程序无法启动时构建按钮被永久禁用，并增加同步失败回归测试。
- `c56c843 fix: retain failed export recovery artifacts`
  - 导出恢复失败时保留原空目标备份和已完成导出，并在错误中给出准确恢复路径。
  - 增加内部恢复状态决策的 RED→GREEN 回归测试。
- `ee3bf88 chore: scaffold Qt blueprint editor`
  - Qt 6 Widgets / C++17 / CMake 工程骨架。
  - 空 `MainWindow`、应用入口与 Qt Test 烟雾测试。
  - 中文路径下使用相对输出路径生成测试 MOC 文件。
- `3cdc402 fix: provide Qt runtime for tests`
  - CTest 自动把 Qt 运行库目录前置到测试进程的 `PATH`。
  - 修复直接执行测试时找不到 `Qt6Test.dll` 的问题。
- `0db22cf feat: add blueprint model and serialization`
  - 实现蓝图节点、边、文档模型及 JSON 序列化往返。
- `239e228 fix: reject unsupported blueprint schema versions`
  - 严格拒绝不受支持的蓝图 schema 版本。
- `9b175fe feat: validate blueprint structure`
  - 实现节点、边、起止节点、度数、可达性、环、Decision 分支与外部代码校验。
- `af7d876 test: cover non-end outgoing validation`
  - 补充非 End 节点出边规则的规格覆盖。
- `5f7f9b5 fix: harden blueprint graph validation`
  - 修复悬空边污染拓扑、重复 ID 归属和递归 DFS 栈溢出。
  - 增加长链图及 Windows junction 越界回归测试。
- `664e51b fix: close external code path escapes`
  - 校验项目根、`external` 根和节点目录的最终物理路径。
  - 扫描全部受支持源码，拒绝任一越界符号链接。
- `e4e6417 docs: allow hybrid-language implementation`
  - 补充 MVP 完成后的多语言演进设计，明确 C++ 核心与外部语言扩展的边界。
- `5e87e23 feat: add interactive blueprint canvas`
  - 实现节点、端口、连线、缩放、框选、属性编辑和撤销栈的画布基础能力。
- `f0e2691 fix: complete blueprint canvas interactions`
  - 补齐六类节点、显式源到目标连线、箭头标签与完整属性字段。
- `0fcbff7 fix: support labeled canvas connections`
  - 支持从界面创建带标签的 Decision `true` / `false` 分支。
- `5838e15 fix: harden blueprint canvas state`
  - 修复边坐标刷新、多选拖动、图元边界、撤销后属性同步及不可表示状态处理。
- `5e00d38 fix: preserve canvas interaction invariants`
  - 加固所有画布变更入口、修复 Ctrl/Shift 拖动撤销语义，并隔离布局变化与属性草稿刷新。
- `b38117c feat: compile blueprints into generation prompts`
  - 实现确定性 IR、稳定模块与邻接排序、最小直接邻接上下文，以及项目级和模块级提示词。
- `44930cd fix: harden IR and prompt contracts`
  - 生成合法且非保留的 C++ 命名空间，补全 ExternalCode 邻接说明，并收紧提示词上下文。
- `13747d7 feat: add safe modular AI generation`
  - 异步 `IAiClient`、离线 Fake、OpenAI-compatible HTTPS 客户端和安全响应解析。
  - 严格字段、节点 ID、可移植路径、扩展名、重复路径、UTF-8 字节限额及现有目录链接边界检查。
  - 逐请求绝对超时、网络响应限额和客户端/网络管理器销毁时的请求清理。
- `1b135c9 fix: guard asynchronous AI lifetimes`
  - 为失败信号与网络 abort 的同步重入增加对象存活保护，并修正未知字段测试的假阳性。
- `eb6f8b7 test: make AI lifetime regressions deterministic`
  - 用固定存储重建测试对象，消除回归测试对分配器地址复用的依赖，并保留旧对象失效和禁止多余信号的断言。
- `12e23e5 feat: scaffold projects and manage candidates`
  - 确定性工程骨架、公共契约、完整蓝图快照、生成清单与候选持久化。
  - 逐文件预览/接受/拒绝/取消、人工修改和过期预览保护、写盘前路径与清单验证。
- `65bab28 fix: isolate scaffold namespaces from Qt identifiers`
  - 实际命名空间加 `Blueprint_` 前缀，并同步写入生成 IR，避免 `QWidget` 类和 `signals` 宏冲突。
  - 增加两个实际生成工程的编译回归，以及后续文件提交失败后的回滚验证。
- `3fc458b feat: import external code as black-box modules`
  - 明确选择并复制 `.h`、`.hpp`、`.cpp`、`.cc`，保留嵌套路径和原始字节。
  - 按节点保存完整人工接口契约、契约 SHA-256、逐文件 SHA-256 和只读生成策略。
  - 拒绝路径穿越、大小写别名、链接、未跟踪目标、替换及清单篡改；外部节点不进入 AI 候选覆盖范围。
- `47d346a fix: require verified external import manifests`
  - 外部节点蓝图校验一律要求有效导入清单，不能通过删除清单降级到无哈希校验。
  - 增加“删除清单”和“删除清单后替换源码”的 RED→GREEN 回归测试。

## 验证记录

- #17 Task 1 RED：新增设置合同测试后因 `ai/ai_provider_settings.h` 不存在而编译失败；补充 Provider/其他组件设置边界后为 `16 passed, 2 failed`；空 user-info、写失败回滚同步和 sticky `QSettings` 重试均分别完成突变失败验证。
- #17 Task 1 GREEN：`ai_provider_settings` 聚焦 CTest `1/1 passed`；初版实现后的完整 CTest `14/14 passed`（73.40 秒）。最终回归覆盖默认值不落盘、四键白名单、旧明文键清理、未知字段保留、无效配置零修改、后端失败回滚、错误对象零写重试和重建对象后恢复保存。
- #17 Task 2 RED：字符串型 `requestFailed`、缺失的探测请求字段与 `AiConnectionTester` 使三个新增/更新目标按预期编译失败；审查补强另分别捕获 401 分类优先级、HTTP 408 超时、400 + 受信 `model_not_found` 和对象生命周期分支。
- #17 Task 2 GREEN：`openai_compatible_client|ai_connection_tester|generation_service` 聚焦 `3/3 passed`；最新完整离线 CTest `16/16 passed`（独立复核分别为 81.51 秒、94.71 秒）。响应体、prompt、API key 与底层网络错误文本均不进入失败信号或日志。
- #17 Task 3 RED：新增 GUI 合同测试因缺少 `app/ai_settings_dialog.h` 按预期编译失败；“已保存配置 A + 未保存草稿 B”测试通过临时改为回读 A 的突变，准确失败于 Endpoint 不匹配。
- #17 Task 3 GREEN：设置对话框覆盖 20 个用例/数据行；`ai_settings_dialog|language_switch|blueprint_scene` 为 `3/3 passed`，完整离线 CTest `17/17 passed`（79.19 秒）。连接测试前后完整 QSettings 快照保持不变，运行时重译保留草稿、状态与稳定 ID。

- #15 RED：新增组件测试因 `editor/node_properties_editor.h` 尚不存在而按预期编译失败，证明结构化编辑接口缺失可被检测。
- #15 GREEN：`node_properties_editor` 覆盖端口和字符串列表增改删、Unicode、特殊字符、空值、重复项、顺序、缺失单元格与 Serializer schema 1 往返；`blueprint_scene` 覆盖 Inspector、直接编辑、Cancel、Undo/Redo 和草稿同步。
- #15 最终在纯 ASCII 构建目录重新配置并完整构建；最新 CTest `13/13 passed`（30.31 秒）。
- #15 翻译扫描发现 69 条当前文本，全部完成，无 unfinished、vanished 或 obsolete；README 与使用指南无失效本地链接，`git diff --check` 通过。
- #15 `BlueprintEditor.exe` 使用 offscreen 平台启动并保持运行 2 秒，随后只终止本次探测进程。
- #15 独立只读质量复核结论 Ready：无 Critical、Important 或 Minor；确认两条入口复用组件、六字段无损、单次撤销语义、取消安全和范围边界。
- #15 在 PR #23 合入后普通合并最新 `origin/main` 的 `55b9557`，README 与进度冲突按同时保留端口拖拽和结构化属性编辑解决；受影响测试 `3/3 passed`（0.82 秒），完整 CTest `13/13 passed`（35.57 秒）。
- #13 基线：全新 ASCII 构建目录配置成功，`blueprint_scene` `1/1 passed`（0.34 秒）。
- #13 RED：端口拖拽 GUI 合同测试因 `NodeItem::highlightedInputPort()` 与拖拽实现尚不存在而按预期编译失败。
- #13 合并 #14 后专项 `language_switch|blueprint_scene` `2/2 passed`（0.59 秒）；复核发现 Connect 模式下双击输出端口会绕过既有抑制令牌，现已将端口手势纳入同一连接点击令牌并添加真实 GUI 序列测试。
- #13 组合交互修复后完整构建与 CTest `12/12 passed`（88.87 秒）；63 条翻译全部完成，启动探针、Markdown 本地链接和暂存差异检查均通过。
- #14 基线：全新 ASCII 构建目录配置成功，`blueprint_scene` `1/1 passed`（0.31 秒）。
- #14 RED：两个直接编辑 GUI 用例因双击节点没有打开 `nodeEditDialog` 按预期失败，证明测试能捕获入口缺失、保存未发生和取消/校验合同缺失。
- #14 GREEN：`blueprint_scene|language_switch` `2/2 passed`（0.52 秒）；翻译目录 61 条全部完成，直接编辑器保存/取消、非法 JSON、Inspector 同步及 Undo/Redo 均有 GUI 覆盖。
- #14 初次质量复核发现连接模式的真实双击会叠加连接与编辑动作；现已明确连接模式优先并抑制同次编辑请求，GUI 回归覆盖选择 source、完成连接及恢复普通双击编辑。
- #14 两项突变验证确认：删除 Save 后的 `editNode()` 调用会使保存用例失败，错误接受非法 JSON 会使校验用例失败；两项突变均已恢复。
- #14 质量修复后完整构建通过，CTest `12/12 passed`（76.45 秒）；翻译目录无 unfinished/vanished/obsolete，README 与使用指南无失效本地链接，离屏启动探测保持运行 2 秒并安全结束。
- #14 最终只读质量复核结论 Ready：原连接模式 Important 已关闭，无剩余 Critical、Important 或 Minor。
- #14 PR #22 已按 `[feat] ... (#14)` 标题与 `Closes #14` 引用创建；远端 #16 合入后，已普通合并 `main` 的 `4f0bce6` 并同时保留两项功能。
- #14 冲突解决后受影响的 `language_switch|project_exporter|blueprint_scene` `3/3 passed`（15.93 秒），最终完整构建与 CTest `12/12 passed`（68.08 秒）；合并后翻译目录 63 条全部完成。
- #14 已普通推送至 `origin/feature/issue-14-direct-node-editing`，PR #22 等待用户审阅与合并；未强制推送、未自动合并。
- #16 基线专项：`language_switch|blueprint_scene` `2/2 passed`（1.84 秒）。
- #16 RED：新增 View/Dock/Toolbar 断言后两项测试均按预期失败；GREEN：`2/2 passed`（0.49 秒）。
- #16 Qt Linguist：60 条完成翻译，0 条 unfinished；无 vanished 或 obsolete 条目。
- #16 初次完整构建通过；CTest `12/12 passed`（79.46 秒）。
- #16 `BlueprintEditor.exe` 使用 offscreen 平台插件启动并保持运行 2 秒，启动探测退出码 0。
- #16 质量复核初次结论 Not ready：测试未证明隐藏 Dock 恢复和异步 Build action 状态；补强并完成两项突变验证后，复核结论为 Ready，无剩余 Critical、Important 或 Minor。
- #16 复核修复后的最终完整构建通过；CTest `12/12 passed`（71.88 秒）。
- #16 合入项目说明 PR #20 并解决文档冲突后，完整构建通过；CTest `12/12 passed`（68.03 秒）。
- 项目说明任务使用全新纯 ASCII 构建目录完成 CMake 配置和完整构建；CTest `12/12 passed`（83.13 秒）。
- README 与使用指南的本地 Markdown 链接全部可解析；`git diff --check` 通过。
- 项目说明最终只读复核结论为 Ready，无 Critical 或 Important；唯一序列化 API 表述 Minor 已修正。
- Qt：`E:\Qt\6.9.3\mingw_64`
- 编译器：`E:\Qt\Tools\mingw1310_64`
- 生成器：Ninja
- CMake 配置：通过。
- 完整构建：通过。
- Task 10 交付时 CTest：`11/11 passed`（66.54 秒），包含新增 end_to_end 与此前 10 项测试。
- 中英文界面任务基线：远端 `main` 完整构建和 CTest `11/11 passed`（83.88 秒）。
- `language_switch`：RED 阶段因 `MainWindow::currentLanguage()` 与 `setLanguage()` 不存在而编译失败；GREEN 阶段 `1/1 passed`（0.21 秒）。
- 默认语言设置副作用回归：新增断言后 RED，修复后 `language_switch` `1/1 passed`（0.21 秒）。
- Qt Linguist 源码扫描：发现 58 条当前界面文本，`58 finished`，无 unfinished、vanished 或 obsolete 条目。
- 中英文界面任务最终完整构建：通过；CTest `12/12 passed`（81.91 秒）。
- `BlueprintEditor.exe` 使用 `offscreen` 平台插件启动并保持运行 2 秒，启动探测退出码 0；仅终止本次探测创建的进程。
- Task 6：测试先行，接口缺失、客户端销毁、网络管理器销毁、绝对超时、junction 越界及同步重入场景均有 RED→GREEN 记录。
- `generation_service`：在 `1b135c9` 上连续运行 20 次通过；真实客户端使用离线网络替身测试，未调用外部模型。
- 固定存储测试调整后，在 `eb6f8b7` 及最终 API 注释上重新完整构建并执行 CTest：`7/7 passed`。
- `ir_compiler` 与 `prompt_compiler`：分别连续重复运行 20 次通过。
- `blueprint_scene`：连续重复运行 20 次通过。
- 父进程 `PATH` 不包含 Qt 运行库目录时，CTest 仍可通过。
- `git diff --check`：通过。
- Task 3 最终质量复核：Approved（无 Critical、无 Important）。
- Task 4 规格复核：通过。
- Task 4 最终质量复核：Approved（无 Critical、无 Important）；剩余 3 项均为 Minor。
- Task 5 最终代码复核：Ready to merge（无 Critical、无 Important、无 Minor）。
- Task 6 规格复核：SPEC COMPLIANT。
- Task 6 最终质量复核：两处同步重入存活保护、未知字段测试及固定存储回归均通过，限定复核范围无剩余问题。
- Task 7 规格复核：在 `65bab28` 上 SPEC COMPLIANT；命名空间冲突通过实际 CMake 构建 RED→GREEN 修复。
- Task 7 回滚验证：Windows 下保持第二个目标文件的无删除共享句柄，使后续提交失败；验证前一文件恢复且两个原文件内容不变。
- Task 7 最终独立验证：在 `65bab28` 上完整构建、CTest `8/8 passed`（35.71 秒）；`QWidget` 与 `signals` 两个项目分别实际生成并接受源码及 Qt Test，再配置/构建，各自 CTest `2/2 passed`。
- Task 7 最终质量复核：Ready to merge，Critical 与 Important 均无；已知 Minor 为完整 SHA-256 测试目标名在 Windows 长构建目录中的路径长度警告，README 已说明使用较短构建目录。
- Task 8 初始 RED：占位接口下导入测试 `2 passed, 25 failed`；初始 GREEN 为 `27/27 passed`，补充六类 Windows junction 后为 `33/33 passed`。
- Task 8 清单降级回归：删除清单及删除后替换源码初始 `2 passed, 2 failed`，修复后导入测试 `35/35 passed`。
- Task 8 独立集成验收：导入 → 蓝图校验 → IR/提示词 → 工程骨架 → 普通候选接受完整链路退出码 0，外部源码及导入清单保持不变。
- Task 8 规格复核：SPEC COMPLIANT；确认缺失清单不再回退到未绑定的直接文件校验。
- Task 8 最终质量复核：Ready to merge，无 Critical、无 Important；非阻断 Minor 为幂等测试使用文件修改时间，在极粗时间分辨率文件系统上敏感度可能降低。
- Task 9 规格复核：SPEC COMPLIANT；确认构建、日志、导出映射、失败清理和范围边界符合计划。
- Task 9 质量复核 RED：14 类受保留 CMake 参数被错误接受，且不存在的 CMake 程序同步失败后构建按钮仍被禁用，共 `15` 个预期失败。
- Task 9 质量修复 GREEN：参数守卫专项 `16 passed`，缺失工具专项 `3 passed`，完整专项二进制 `27 passed, 0 failed, 0 skipped`；完整 CTest `10/10 passed`（46.12 秒）。
- Task 9 恢复分支 RED→GREEN：恢复失败场景最初错误启用导出副本删除，定向测试 `1 failed`；修复后定向 `3/3 passed`，完整专项 `28 passed, 0 failed, 0 skipped`。
- Task 9 最终质量复核：Ready to merge，无 Critical、无 Important、无 Minor；交付前重新完整构建并执行 CTest `10/10 passed`（45.53 秒），独立导出工程实际 CMake 构建退出码 0。

## Task 10 验收记录与边界

- 新 worktree 基线：`b89202c`；完整配置、构建和 CTest `10/10 passed`（46.52 秒）。
- Task 10 专项 Qt Test：3 个业务用例与 init/cleanup 共 `5 passed`，无失败、无跳过；XML 证据位于 `build/task10-end-to-end-results.xml`。
- 实际执行加载 → 校验 → IR/契约提示词 → Fake 异步生成 → 预览 → 逐文件接受 → 导出 → CMake 配置/构建 → 导出项目 CTest；准确发现 3 项模块 Qt Test 和 1 项骨架测试，全部通过。
- 全量构建与 CTest `11/11 passed`（66.54 秒）。设置 `BLUEPRINT_DEMO_OUTPUT_DIR` 后保留的导出位于 `build/login-demo-export`；再次导出到该非空目录得到预期拒绝，24 个文件的 SHA-256 均不变，负向测试日志位于 `build/task10-nonempty-results.xml`。
- 随后的 `150c044` 仅移除测试在目标校验前的多余目录快照；重新构建成功，默认临时导出与指定空目录 `build/task10-reviewed-export` 的两次专项测试均通过，各自实际构建导出项目并执行其测试。
- 规格复核：SPEC COMPLIANT。最终质量复核：Ready to merge，唯一 Minor 已在 `150c044` 解决，无剩余 Critical、Important 或 Minor。
- 窗口交互探针使用 Qt 鼠标事件验证节点拖拽、工具栏按来源/目标连线、属性 Apply 与 Undo/Redo；随后通过窗口按钮实际配置、构建和导出，全部断言通过，退出码 0。
- 已查看窗口渲染截图，节点标题、连线箭头、属性面板和构建/导出成功日志显示正常。截图位于忽略的 `build/task10-ui-check/editor-acceptance.png`，不是已提交的产品资源。
- 候选预览验证当前文件缺失与候选内容的差异，确认接受前工程文件未写入，显式接受后构建成功；候选审核仍是 API 功能，尚无审核窗口，不能据此宣称完成该窗口的人工验收。
- 登录示例使用固定 Fake 响应；真实模型联调和应用入口自动串接业务流程不属于本次验收结果。

## Task 9 实现与边界

- `BuildService` 使用独立 `QProcess` 异步执行 CMake 配置、构建，分别收集 stdout、stderr 和退出码；配置失败不启动构建，同一实例拒绝并发请求，不自动运行生成应用。
- 主窗口新增构建/导出面板，工作目录指向包含 `generated-project/` 的根目录；构建输出需放在源码树之外。构建是显式执行受信任工程，不是模型代码沙箱。
- 导出将 `generated-project/` 展平至目标根部，另带生成清单及原始蓝图；经过契约、哈希和目录清单复验的外部代码映射到 `src/external/<node-id>/`。
- 当前实现文件的人工修改按原始字节保留；生成清单作为历史记录复制，不冒充当前文件全部重新生成或已通过业务验收。候选、工作目录构建产物和其他非映射文件不参与导出。
- 目标必须是现有空目录，且不得与工作目录重叠。先在同级唯一临时目录复制并验证哈希，再通过目录重命名提交；普通失败清理暂存并尝试恢复目标。可信本机单写入者、非断电原子性边界与既有工作目录服务一致。
- Task 9 交付时已按用户要求暂停并提醒切换模式；用户确认合并后，于 2026-09-08 明确要求开始 Task 10。

## Task 8 实现与边界

- `ExternalCodeImporter::importFiles()` 仅复制调用者明确选择的可移植相对路径，接受 `.h`、`.hpp`、`.cpp`、`.cc`，保留嵌套目录及每个文件的原始字节。
- `external/<node-id>/import-manifest.json` 严格记录完整 `ExternalCode` 节点契约、契约哈希、文件清单与哈希，以及 `readOnly` 生成策略；同内容重复导入不写盘。
- `verifyImport()` 重新检查绑定契约、全部文件哈希和目录清单。缺失、额外、替换或篡改内容，以及链接、reparse point 和大小写别名都会使蓝图校验失败。
- Task 8 起外部节点必须由导入器建立并保留有效清单；单独放置源文件不再构成有效外部节点。删除或替换操作由后续调用方显式处理，并须重新导入、重新校验。
- 外部节点仍不属于可生成模块，AI 提示词只接收蓝图中的人工接口契约。生成候选的节点和路径白名单不会接受外部节点或 `external/` 目标。
- 当前仅提供核心服务 API，尚未接入窗口；不自动分析外部源码、修改源文件权限、覆盖已有导入，亦不负责 Task 9 的构建和导出。

## Task 7 实现与边界

- `ProjectScaffolder::create()` 创建 `generated-project/` 下的 CMake、入口、公共类型、模块契约、测试配置与说明文件，以及工作目录中的 `generation-manifest.json`。
- 蓝图快照按节点与边 ID 排序，文件内容和 SHA-256 不依赖绝对路径或时间；改变蓝图内容后需使用新工作目录，本轮不做既有工程迁移。
- `GenerationService` 增加候选保存、当前/候选预览、逐文件接受（包括编辑后接受）、拒绝和取消 API；状态实现位于 `candidate_store.cpp`，文件访问与事务辅助位于 `workspace_io.cpp`。
- 保存候选时重新校验响应；接受时重新读取当前与候选文件并核对哈希。人工修改、旧候选和过期预览不得静默覆盖当前文件。
- 候选仅可进入节点自己的实现和测试子目录，不能覆盖公共契约、骨架、其他节点或外部代码。目录联接、reparse point、大小写别名、穿越和文件/目录前缀冲突均拒绝。
- 工作目录必须已存在；本地可信单写入者是前提。普通 I/O 失败尝试回滚，不承诺断电/进程崩溃时的多文件原子性，也不防御其他进程恶意并发替换目录。
- 输入输出使用 `QVariantMap`；任意自定义类型文本只作契约元数据。生成应用仍为占位窗口，不包含完整业务流程连接；候选审核 UI 和真实服务商联调尚未接入。
- 生成 IR 的 `project.namespace` 与实际 `Blueprint_` 前缀命名空间一致；后续提示词应使用生成 IR 和具体契约，不能用原始 Task 5 IR 覆盖实际命名空间。
- 独立验收已实际生成并编译六节点骨架；反转节点/边顺序时逐文件内容一致。接受新增源码及 Qt Test 后，生成工程再次配置/构建成功，CTest `2/2 passed`；人工编辑后第二批默认接受被拒绝，编辑内容保持不变。

## Task 6 原有边界

- `generate()` 与 `parseAndValidate()` 的结果仍仅保存在内存中；调用者显式调用 Task 7 的候选保存 API 才会写入文件。
- Task 7 已新增 `candidates/<generation-id>/<node-id>/` 路径组织、文件落盘、哈希与逐文件接受，并在写盘前重新检查目录边界。
- HTTPS 地址和模型由构造参数提供；配置界面、本地设置持久化和真实服务商联调尚未接入。API 密钥只从本机环境变量读取。
- JSON 类型和字段严格检查使用 Qt JSON 解析器；重复对象键沿用 Qt 的解析语义，当前不提供独立的重复键拒绝保证。

## Task 4 后续 Minor

- 让“开始/完成/取消连线”的状态提示与实际连线状态保持同步。
- 统一画布与 `BlueprintValidator` 对首尾空白 ID 的规范化策略。
- 加强多选属性禁用、真实框选，以及交错入边/出边删除顺序的 UI 回归测试。

## 恢复工作

1. 当前项目以 `C:\Users\Lenovo\DeskBox\毕业设计相关\毕设\project` 为准，分支为 `feature/issue-15-structured-node-editor`。
2. Issue #13 的 PR #23 已合入 `main`，当前分支已普通合并最新远端基线 `55b9557` 并保留 #13 与 #15 两项功能。
3. Issue #15 已完成实现、文档、全量测试和独立复核，并通过 PR #24 同步远端，等待用户审阅与合并。
4. 每个 Task 完成后更新 README 和进度，运行相关测试与全量 CTest，创建提交并同步对应分支到远端。
5. 不为 Git 身份名称差异再次创建 Issue；原 Issue 由用户主动删除，已明确要求不要重建。

## 约束提醒

- 每次改动必须同步新增或更新测试。
- 每个实施任务必须独立提交。
- 从 Task 6 开始，每个 Task 都必须从最新远端 `main` 新建独立开发分支。
- 每个 Task 完成后必须同步远端；禁止强制推送或改写远端历史，同步受阻时记录 Issue 和进度说明。
- 不提交 `build/` 构建产物。
- API 密钥仅从 `BLUEPRINT_AI_API_KEY` 读取，不写入文件或日志。
