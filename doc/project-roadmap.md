# 项目方向与后续路线

## P2E 产品化路线

以 [#74](https://github.com/Chronicle-IRAS/qt-blueprint-generator/pull/74) 合入的 P2D（`91951fc`）为起点。首次使用时只需学习一套操作，可信插件、编译诊断和人工审核继续服务专业场景。当前仅实施 P2E.0，其余各项为待评审计划，P3 暂停。

| 阶段 | 目标 | 验收重点 |
| --- | --- | --- |
| P2E.0 | 退役双编辑器 | 空画布启动，统一文件与编辑动作，拒绝旧工程，保护运行时与候选 |
| P2E.1 | 首次使用与项目引导 | 新用户能从欢迎页找到示例、选择可信声明并新建工程 |
| P2E.2 | 工作区布局 | 小屏和高 DPI 下能找到画布、属性、构建日志并恢复布局 |
| P2E.3 | 画布交互 | 节点检索、放置、连线反馈和撤销结果清楚可见 |
| P2E.4 | 属性与诊断 | 常用属性有表单引导，专业用户可根据诊断定位契约问题 |
| P2E.5 | AI 生成与审阅 | 用户能核对请求范围、成本与返工状态，保留人工接受 |
| P2E.6 | 分发与可用性验收 | 在独立 Windows 环境验证安装、样例和导出重建，汇总试用反馈 |

## 平台方向

长期目标是通用、插件优先的蓝图平台。插件提供节点定义、属性 Schema、稳定的强类型端口、连线校验、目标 IR 与代码生成；同一蓝图可以容纳多个插件，各节点明确归属独立 Build Unit。跨 Unit 或跨 Target 只能经过显式 Bridge/Channel，即便两端都是 Qt，也不能用普通边隐式连接。该方向是 Architecture B 的 Draft；P0.2 已独立校验通用多 Unit 语义，P1.1 已有独立的声明 Registry，尚无插件执行、多 Unit 生成或通信。

Qt Desktop Editor 承担毕业设计要求的 Qt 图形界面、画布和本地工程交互；Qt Target Plugin 承担 Qt 目标工程生成。未来 Embedded Target Plugin 采用受支持的芯片、SDK 和工具链适配器，允许用户驱动作为黑盒接口绑定。毕业范围要求真实交叉编译有效的目标工程，不要求烧录或硬件运行。工作区继续服务于生成、人工评审和返工，不扩展为完整 IDE。

当前能力已有蓝图编辑与工程持久化（语义与布局分开）、可信静态节点、Qt Runtime 生成、候选审核、Workspace Editor 安全编辑、构建和导出。Runtime Assembly Phase 1 的 PR #50 已于 2026-10-11 合入 `main`，合并提交为 `843138c0a5f295eefaf1799a4a8e92656275f301`；真实 Runtime v2 有限样例验收于 2026-10-12 完成。PR #69 已完成行级评论与 AI 返工闭环。

## P1.2E · Blueprint v2 交互画布与布局

KnownNode 和 UnknownNode 都可在 Qt 画布上移动。用户可框选多个节点、平移和缩放视图，并通过“保存布局”记录位置、视图中心与缩放倍率。布局按蓝图路径保存在当前用户的应用数据目录，B1/B2 的独立工程目录仍只包含 `blueprint.json`。手动复制或移动工程时，新路径使用独立布局。通过 P2D 另存为时，编辑器会复制当前布局并保留目标已有布局。

重复 ID 的节点在当前会话中按源索引区分，保存时跳过这些有歧义的位置。布局文件损坏或与打开时的内容冲突时，编辑器报告错误并保留磁盘内容。修复文件后重新打开蓝图可重新读取布局。交互步骤见[示例说明](../examples/blueprint-v2-readonly/README.md)。

## Runtime Assembly Phase 1 当前范围

默认运行时生成使用 `startRuntime()` / `createRuntime()`，创建 generation manifest v2 工程。确定性生成器负责受保护的 `main.cpp`、WorkflowController、CMake 和公共契约，AI 负责当前节点 `implementation/` 与 `tests/`，必须定义契约声明的固定 `createModule_HASH` factory，返回保护契约类的 `std::unique_ptr`；装配器不猜测 AI 的具体类名。manifest 严格保留 `version`、`blueprintSha256`、`modules`、`protectedFiles`、`files`、`batches` 六字段，只接受版本 1 或 2。

桌面只提供 Runtime 生成。旧模块模式保留在底层和历史工具中。两种生成清单不互迁，运行时失败不会回退。Blueprint Schema 2 经编译后仍复用 C++ 模型与内部快照。详见[四种版本的归属](p2e-0-audit.md#四种版本的归属)。

支持 `Start → 零个或多个 LogicModule → 可选的唯一末端 UiPage → End`，按 Flow 连线执行一次启动链。第一个模块的 Inputs 为空；后续仅从直接前驱 Outputs 绑定同名且声明类型相同的输入，没有重命名、默认值、转换或全局上下文。端口类型限定为 `bool`、`int`、`double`、`QString`、`QByteArray`、`QStringList`、`QVariantList`、`QVariantMap` 和 `QVariant`；输出键必须与声明一致，值必须有效，除接受任意有效值的 `QVariant` 外必须匹配精确 Qt 类型。末端 UiPage factory 接收 Inputs 并复制页面后续使用的数据；控制器显示并持续持有页面。End 只表示启动链终点，有页面时进入 Qt 事件循环，仅逻辑链执行后直接退出。

Phase 1 不支持 Decision、ExternalCode 运行时、连线标签、分支、合流、环、并行、多页面、非末端 UiPage、UiPage 输出、Start/End 端口、外部初始输入、自定义类型和隐式转换；GUI 六类节点编辑仍保留。使用流程是支持的线性蓝图、空工作区、逐节点 Generate 与人工 Candidate Review / Accept、完整 Build、从匹配 Qt 运行库环境运行 `generated_app`、Export 后独立构建运行。Accept、CMake configure、模块库或 smoke 测试均不能代替完整应用构建；缺少 factory 会链接失败。本阶段不增加 GUI Run、行级 Review、AI 返工、前端框架或 Agent 框架。

离线 `runtime-linear` fixture 已验证实际启动、顺序、传值、窗口及导出重建；fixture 自行退出，普通生成应用没有自动退出逻辑。新增真实验收使用 `Start → LogicModule → UiPage → End`：生产 DeepSeek `deepseek-flash` 两次调用均 HTTP 200，原始 C++ 未修改即经人工审核接受，首次完整构建通过；原工程和独立 Export 工程均实际执行、传值、显示 QLabel 并正常退出 0。生成工程测试仅各有 `scaffold_smoke` 1/1，不能称为 AI 模块专用测试。此样例不代表任意蓝图可靠性，详细 Token、完整 main 回归与中断记录见[最新实现进度](implementation-progress.md)。

操作步骤见[使用指南](project-usage-guide.md)，各阶段真实验收记录见[实现进度](implementation-progress.md)。原 MVP 单个 LogicModule 的真实验收和 `manual_ai_integration` CLI 属于 legacy v1，不能与这次 v2 验收混用。

## 后续阶段与进入条件

P1.2C 的桌面查看入口已连接 TS Reader/Registry：可打开 v2 工程、查看已知/未知节点、端口、连接、属性与诊断；缺失插件和普通语义问题不丢弃结构合法的数据。P1.2D 接入工程名、KnownNode 既有声明标量及静态端口显示名的预览与安全保存，复用 B2/B1，并保留未经修改的原文片段。默认零插件，可信声明由用户独立选择；无安全存储基线的目录仅浏览。此后 P1.2E 接入布局，P2B 接入生成与构建导出，P2D 开放单 Unit 拓扑编辑。见[工程操作](project-usage-guide.md#510-打开-blueprint-v2)和[保存与冲突处理](project-usage-guide.md#511-blueprint-v2-属性编辑与保存)。

以下阶段是顺序收敛的 Draft 计划，各阶段需独立实现、验证和审核。参考[平台架构](architecture/plugin-platform.md)、[蓝图 Schema v2](architecture/blueprint-schema-v2.md)和[Plugin API v1](architecture/plugin-api-v1.md)。新核心服务、protocol、NodeRegistry、IRCompiler、AIProvider 优先评估 TS/Node；现有 C++/Qt 保留不迁移，Cordis 仍是候选，Python 仅按具体 SDK/tool 需求评估，不预设 Worker。新协议仍未冻结。

1. **P0 契约基础**：P0.1 已完成 Blueprint v2 结构 Schema，P0.2 已完成独立只读语义校验。P0.3 增加 [Plugin Descriptor Contracts](architecture/plugin-descriptor-contracts.md) 与可信上下文装配，校验声明式 Manifest、精确依赖/版本、所有权、静态节点/属性/端口、类型、节点与 Target 双方支持及 Bridge 映射，见[API](../tools/schema-contracts/README.md)。协议仍 Draft；Host、动态 ID 历史、显式复制转换仍待实现。C++ 可写模型保持 Schema 1，P1.2C 通过 TS 读取 v2。
2. **P1 最小插件注册与 Qt GUI 接入**：P1.1 已实现[独立 TS Registry](../tools/schema-contracts/README.md#minimal-plugin-registry)，复用 P0.3 做原子批量登记/注销、依赖与引用复验、节点/类型/Target/Bridge 发现与精确查询，提供不可变快照、零插件与只读图验证。P1.2A 新增[独立 v2 JSON 文本读取 API](../tools/schema-contracts/README.md#read-only-blueprint-document-reader)，复用现有结构/语义/声明校验，返回原文、不可变解析数据及带 sourceIndex 的 KnownNode/UnknownNode 展示信息。缺插件、缺定义或锁不可信时保留节点；普通属性/端口语义错误不等于定义未知。所有读取结果均关闭生成。P1.2C 提供 Qt 查看与一次性 Node 通信，P1.2D 接入 B2 字段的受限预览/保存；静态节点编辑见 P2D，动态执行仍未实现。Cordis/完整 Sidecar Host 仍为候选，不预建通用调度框架。
3. **P2 Qt Target 适配器**从可信 Blueprint v2 文档构造 CoreGraphIR，按 Unit 投影后生成 Qt TargetIR。验收覆盖规范化摘要、独立 Unit 摘要、完整线性控制流及直接前驱的同名同类型绑定。P2E.0 移除 Schema 1 编辑器入口，Blueprint v2 经 P2B 复用 Runtime v2 生成器。转换边界见[架构说明](architecture/blueprint-schema-v2.md#p2-的-qt-转换边界)。
   - **P2B Qt 生成闭环**将已保存的 v2 工程经 TargetIR 转换成 Runtime v2 内存输入。桌面端复用生成器、人工候选审阅、Build 和 Export。导出的工程可独立构建。见[使用说明](project-usage-guide.md#825-blueprint-v2-生成)。
   - **P2C AI 代码审阅**接入 Qt 行级 Diff 和评论，将一次提交的意见交给现有 AI Provider 返工。会话在工作区保存候选版本与评论锚点，每轮生成均需用户重新审阅。P2C 已在 PR #69 合入。
   - **P2D 基础拓扑编辑（已集成，待主分支审核）**。#70–#73 已合入 `feature/p2d-blueprint-editor`。单 Build Unit 支持从空目录新建、通过可信节点库建图、静态端口连线、属性编辑、撤销重做和安全另存。Windows 已验证真实 AI 生成、行级返工、人工接受、构建、导出及独立重建运行。见[集成验收记录](implementation-progress.md#p2d-集成验收)。动态端口、跨 Unit 通信、完整 Plugin Host 和复杂分支运行时另行规划。
4. **P3 首个 Embedded Target（暂缓）**：后续选择一套明确支持的芯片/SDK/工具链和首批节点，验证完整目标工程及可审查产物，目前不预定具体选型。用户驱动 Snapshot 拟复用当前导入器的复制及哈希机制，Reference 模式需另行设计；AI 只接收接口摘要。
5. **P4 实际演示与产品验收**：在同一个 Qt 桌面编辑器选择 Qt 或 Embedded target，每份毕业演示蓝图执行一个 Build Unit，同 Unit 可包含多个与目标兼容的插件。分别实际验证 Qt 工程和首个 Embedded 完整工程的交叉编译；烧录、硬件运行及广泛芯片支持不作为毕业条件。P0.2 的 API/可读诊断只证明独立校验实现，不等于这些产品路径已验收。
6. **后续多 Unit 生成与通信**：Core 长期保持多 Unit 和显式 Channel 合法；未来 generation capability 对尚不支持的 multi-Unit/channel 明确拒绝，该限制不放进当前 Core validator。独立工程、构建和物理通信另行实现与验收。

毕业范围优先收敛为 Qt GUI、可复用插件边界、Qt 目标适配和首个 Embedded 目标真实交叉编译。多 Unit 通信另行验收。

P1.2B1 提供独立的 [v2 保留式文档存储](../tools/schema-contracts/README.md#preserving-blueprint-document-store)：原始 JSON 文本按 UTF-8 创建、显式另存为或经 SHA-256 冲突检查覆盖，随后重读复验。缺失插件、未知定义及其他语义问题不会导致数据被删除或阻止保留式保存；结构非法仍拒绝，生成始终关闭。安全范围是独立目录中的单个 `blueprint.json`，不包含布局、GUI 或旧工程迁移。

P1.2B2 增加[受限局部编辑](../tools/schema-contracts/README.md#restricted-blueprint-document-edits)：仅修改工程名称、KnownNode 既有且直接声明的标量属性，以及已有静态端口的显示名称。节点按 sourceIndex 定位，端口同时核对数组位置和声明 ID；批量操作整体验证，失败不返回可保存的候选文本。只替换原文中的授权值范围，其余片段保留原始 UTF-8 字节；重复 JSON 键或不确定定位拒绝编辑。保存复用 B1 的原文件哈希与文件事务，并检查 Registry 授权快照。P1.2D 接入受限 GUI，不增加嵌套属性、节点/端口增删、任意 JSON 编辑、布局或生成能力。

## 迁移与信任约束

现有 `blueprint.json` / `layout.json` 不做自动升级或降级；未来转换必须显式复制到新工程，给出诊断并保留原文件、布局、未知字段与 opaque 插件 payload 原始字节，不要求新 JSON 文件整体字节一致。旧读取器拒绝未知版本。P1.2A 提供独立 TS 文本解析和只读占位数据；P1.2B1 保存未修改文本；P1.2B2 仅在上述授权标量值替换之外保留原始片段，不提供通用编辑后的无损重建。P1.2C 提供只读占位，后续布局与拓扑编辑已在 P2D 验收。文件路径检查和提交前摘要复验不能彻底消除恶意并发路径替换，不宣称跨文件或系统崩溃原子性。

多 Unit 产物索引采用独立 Draft 元数据，不能向严格六字段的旧 generation manifest 添加字段。插件 capability manifest 只是能力声明，不是 OS 沙箱；初期只加载可信插件，未经验证隔离的不可信插件被拒绝。可信服务拥有 Candidate 写入、Accept、scaffold 和 Build 授权；Sidecar 进程本身不能证明文件权限隔离，构建执行也不是代码沙箱。生成/接受上下文最终应绑定项目、文档、Unit、插件版本及驱动/受保护文件哈希，变化或取消后拒绝旧结果。

每阶段只做支持当前目标的最小实现，不引入 React、Electron、Monaco、新网络服务、完整 IDE 或通用运行时 Decision 调度。
