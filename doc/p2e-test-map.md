# P2E.0 测试迁移清单

以 P2D `91951fc` 的 CTest 41 项为基线。按被测入口归类，名称中的 v1、v2、Schema1 和候选版本号本身均不构成删测依据。下列数字按 CTest 注册项计，QtTest 的数据行另计。

## 退出产品的测试目标

| 原 CTest 名 | 处理原因 | 继续检查的行为 |
| --- | --- | --- |
| `external_code_gui` | Schema 1 专有 ExternalCode 属性面板与导入窗口退出，旧窗口的选择器、队列、冲突、再导入和关闭行为无新入口 | 不声称 V2 有等价导入窗口。保留 `external_code_importer`、`project_exporter` 对导入、校验与导出文件的检查 |
| `node_properties_editor` | 六类旧节点的动态端口表、字符串集合及类型只读行不适用于可信静态声明 | `blueprint_v2_gui` 验证已声明属性、端口名称、中文对话框、未识别节点只读与原文保留，`blueprint_document` 保留旧模型契约 |
| `blueprint_scene` | 移除旧场景和对应卡片、网格、侧栏、连线模式与 QUndoStack。旧图元几何、绘制像素、分支标签、动态端口、旧面板和布局撤销不再是产品契约 | `blueprint_v2_canvas` 检查建图、端口拖拽与取消、键盘及菜单删除、框选、关联边确认、主题与布局。`blueprint_v2_gui` 检查视口与布局交互。`p2d_editor_integration` 检查真实 Reader 下的属性、拓扑和撤销检查点 |
| `blueprint_scene_fractional_dpi` | 旧场景局部重绘像素不适用于新版图元 | 新注册 `blueprint_v2_canvas_fractional_dpi` 以 125% 缩放运行完整新版画布套件，检查交互和位置恢复，不沿用旧像素基准 |

上述四项退出，一项新增，共注册 38 项。共享诊断对话框、模型、验证器、生成控制器、候选、Runtime、导入器、构建与导出均保留测试。

## 保留目标内的替换

打开工程后工作区源码保持只读。测试通过代码注入残留草稿，检查关闭和切换时仍会提示且无法借机写入。新增 `projectRequestsBlockWorkspaceActions` 检查创建和加载时的操作互斥与关闭取消。构建预检的嵌套加载测试先打开确认窗口再发起加载，以覆盖加载后工具栏已禁用的场景。

| 目标 | 原用例范围及替换 |
| --- | --- |
| `project_exporter` | 启动时面板默认收起，鼠标与焦点测试经视图动作打开面板后继续检查原行为 |
| `blueprint_v2_canvas` | 两个属性按钮合为一个，保留按钮、双击和右键入口的独立触发断言，检查第二个按钮已移除 |
| `blueprint_persistence` | 移除隐式 Schema 1 新文档及可确认覆盖旧工程的断言。改测空窗口、文件动作唯一快捷键、旧目录打开及另存拒绝和两份旧文件原字节、Ctrl+Z/Y/S 和重开。旧切换、布局、回滚、保存后再打开等行为分别由 `blueprint_v2_gui` 的 dirtyV2Transitions、v2Layout 系列、saveTransitionThenReopenHasFreshHistory 和 `p2d_editor_integration` 的另存、冲突用例继续检查。生成中切换、评审关闭、销毁见下两项与 generation_controller |
| `workspace_main_integration` | 原 New/Open 旧项目、第一次隐式 Save As、嵌套 ExternalCode 选择器和旧版不支持节点数据行退出。双草稿关闭、取消、保存失败、关闭评审不写候选、先保存蓝图再取消源文件及 Ctrl+S 所有权改用真实 v2 工程与 Runtime 骨架。切换覆盖由 `workspaceSourceCancelPreservesDirtySource`、`v2LateGenerationReplyCannotCrossProjectSwitch` 补充 |
| `generation_workflow` | 旧生成菜单、Decision、带标签流和主动模块模式不再可触发。保留工作区选择器，改测单一 Runtime 入口、真实四节点的选择与草稿限制、同步响应、过期回复、非法响应、隔离旧清单和骨架冲突。旧编辑器的诊断、上下文变化、取消与多种候选决定继续由 `generation_controller`、`candidate_review_dialog`、`p2c_review_ui` 和 `v2GenerationCompilesReviewsBuildsAndExports` 验证 |
| `blueprint_project_store` | 保留原始文件对、布局、路径、写失败与回滚用例，直接为测试链接历史存储实现。移除旧 sceneReset、手势、场景拒绝与布局信号断言，缺失和部分布局改查加载结果；V2 重载与布局行为由 `blueprint_v2_layout` 和 `blueprint_v2_gui` 检查 |
| `ir_compiler` | 以存储带独立位置的文档再加载替代旧图元 moveNode，继续比较规范化 IR |
| `editor_theme`、`theme_switch` | 移除旧卡片像素与动态端口表尺寸断言。保留通用主题、候选和设置窗口检查，改用 V2 删边前后的源码和真实 Undo/Redo 检查主题切换 |
| `language_switch` | 旧卡片文字、属性侧栏、旧菜单项和旧工具提示消失。检查正式新建动作双语切换、持久化、生成操作和工作区标签，V2 对话框与布局语言覆盖见画布、GUI 套件 |
| `p2c_review_ui` | 仅退役旧主窗口发起审阅和恢复路径。保留直接构造底层模型的用例及真实 Blueprint V2 生成、提交、取消、重试、跨窗口恢复 |
| `p2d_editor_integration` | 旧窗口异步创建期间继续编辑的场景已不可达，转测空编辑器拒绝旧工程。伪造摘要、单 Unit 限制检查保留，旧文件仍不得被改写 |
| `blueprint_v2_gui` | 旧版返回、新旧项目互切、滞留的旧模态编辑器等前提退出。改用空窗口或两个 V2 工程验证加载失败、取消、保存、布局及过期回包。详见 [退役审计](p2e-0-audit.md) |

`tests/editor_fixture.h` 复制测试工程至临时目录，经真实 Node Reader 加载、预览和编译。生成采用离线替身。各测试不修改原始 fixture，也不向产品添加测试专用 API。
