# 项目说明与使用指南

## 1. 项目用途

Qt Blueprint Generator 是一个 Qt 6 Widgets 蓝图编辑器。它用节点和有向连线描述桌面应用的页面、业务模块、条件分支及已有代码，再把蓝图编译成稳定的中间表示和 AI 提示词。生成结果先进入候选区，人工确认后才能写入工程。

项目使用 C++17、Qt 6 和 CMake。原 MVP 已具备蓝图模型、静态校验、交互画布、提示词编译、OpenAI-compatible 客户端、工程骨架、候选审核、外部代码导入、构建和导出，并有 legacy v1 离线登录示例。Runtime Assembly Phase 1 已接入 GUI 的新生成路径，支持线性启动链和可选末端页面；使用范围和运行步骤见 8.2。

## 2. 当前能直接使用的功能

| 功能 | 当前入口 | 状态 |
|---|---|---|
| 创建、移动和删除节点 | 编辑器窗口 | 可直接使用 |
| 创建带标签的有向连线 | 编辑器工具栏 | 可直接使用 |
| 编辑节点名称、说明、端口、约束和验收标准 | 双击节点或右侧属性面板 | 可直接使用 |
| 撤销、重做、画布平移、框选和缩放 | 编辑器窗口 | 可直接使用 |
| 恢复属性与构建/导出面板 | `View / 视图` 菜单 | 可直接使用 |
| 画布、节点和连线的右键菜单（含全选、适应视图、重置视图） | 画布空白处、节点或连线右键 | 可直接使用 |
| 中英文界面切换 | `Language / 语言` 菜单 | 可直接使用并记住选择 |
| 亮色 / 暗色主题切换 | `View / 视图` → `Theme / 主题` | 可直接使用并记住选择 |
| AI 服务参数和连接测试 | `AI > AI Settings... / AI 设置...` | 可直接使用 |
| 构建已准备好的工作目录 | 底部构建面板 | 可直接使用 |
| 导出已准备好的工作目录 | 底部导出面板 | 可直接使用 |
| 工作区选择、普通源码编辑与受保护文件只读浏览 | Browse / 浏览按钮及 Workspace Editor 面板 | 可直接使用 |
| 蓝图工程新建、打开、保存、另存为及布局恢复 | File / 文件菜单 | 可直接使用 |
| AI 代码生成、候选对照、编辑和接受/拒绝 | 工具栏、AI 菜单及候选审核窗口 | 可直接使用 |
| 明确的旧版 v1 模块生成及已有工程继续生成 | AI 菜单、节点右键菜单的旧版动作 | 与默认运行时生成分开选择，不自动回退 |
| 工程骨架创建与一致性复验 | GUI 生成流程自动调用 | 可直接使用 |
| 新生成工程的线性运行时装配 | 默认运行时生成；构建后从终端运行 `generated_app` | 适用范围见 8.2 |
| 外部代码导入、验证、只读查看及确认后重新导入 | External Code 节点属性面板 | 可直接使用 |

需要长期保留蓝图时，使用 `File / 文件` 菜单保存工程。关闭前若有修改会提供保存、放弃和取消；程序不会自动保存或自动恢复未保存的蓝图。

## 3. 环境准备

推荐环境：

- Windows 10 或 Windows 11
- Qt 6.9.3 MinGW 64-bit，安装 Widgets、Network、Test 和 LinguistTools
- MinGW 13.1
- CMake 3.22 或更高版本
- Ninja

下面的命令使用本项目已经验证过的 Qt 安装位置。如果 Qt 安装在其他目录，需要修改 `$qtRoot`、`$mingwRoot` 和 `$ninjaRoot`。

```powershell
Set-Location "C:\path\to\project"

$qtRoot = 'E:\Qt\6.9.3\mingw_64'
$mingwRoot = 'E:\Qt\Tools\mingw1310_64'
$ninjaRoot = 'E:\Qt\Tools\Ninja'
$buildRoot = Join-Path $env:LOCALAPPDATA 'QtBlueprintGenerator\build'
$env:PATH = "$qtRoot\bin;$mingwRoot\bin;$ninjaRoot;$env:PATH"
```

项目路径可以包含中文，但建议把构建目录放在纯 ASCII 路径，例如上面的 `%LOCALAPPDATA%\QtBlueprintGenerator\build`。MinGW 和 Qt AutoMOC 在部分中文构建路径下可能无法正确生成文件。

## 4. 构建、测试和启动

在同一个 PowerShell 窗口执行：

```powershell
cmake -S . -B $buildRoot -G Ninja `
  -DBUILD_TESTING=ON `
  -DCMAKE_PREFIX_PATH="$qtRoot"

cmake --build $buildRoot
ctest --test-dir $buildRoot -C Debug --output-on-failure
& (Join-Path $buildRoot 'BlueprintEditor.exe')
```

正常情况下会运行全部已注册的 CTest。测试使用 Fake AI 或离线网络替身，不读取真实 API 密钥，也不会产生模型费用。人工真实集成程序从不注册为 CTest。

以后重新编译只需在已经设置好 `PATH` 的终端运行：

```powershell
cmake --build $buildRoot
& (Join-Path $buildRoot 'BlueprintEditor.exe')
```

## 5. 编辑蓝图

### 界面与布局

编辑器支持统一亮色与暗色主题，菜单、工具栏、属性面板、工作区编辑器、构建面板与 AI 对话框遵循相同配色和控件状态；切换方法见 5.8。界面使用系统字体，代码和构建日志使用系统等宽字体，不需要下载额外字体。

窗口较小时，工具栏中的部分操作会收进溢出入口。属性表格和底部构建表单可滚动；可以拖动面板边界调整空间，也可以从 `View / 视图` 菜单执行 `Reset Layout / 重置布局` 恢复布局。高 DPI 下建议按显示器的实际可用空间调整窗口，不需要修改系统缩放。

样式、键盘焦点、中英文及缩放检查方法见[界面验收指南](visual-style-verification.md)。

### 蓝图工程的打开与保存

`File / 文件` 菜单提供 `New / 新建`（Ctrl+N）、`Open / 打开`（Ctrl+O）、`Save / 保存`（Ctrl+S）和 `Save As / 另存为`（Ctrl+Shift+S）。打开与另存为选择蓝图工程目录；该目录中的 `blueprint.json` 保存现有格式的蓝图语义，`layout.json` 保存节点位置和连线的端口位置。请使用与生成工作区分开的目录，不要保存到生成工程或导出工程的受保护目录。

保存后重新打开会恢复节点、连线、属性和位置。属性面板中的草稿需先点击 `Apply / 应用` 写入蓝图，再保存工程。旧的蓝图工程若只有 `blueprint.json`，会使用默认节点排列；已有 `layout.json` 若损坏或与蓝图版本不匹配，则打开失败并保留当前蓝图。移动节点只修改布局，不改变生成 IR；选择对象、缩放、平移或切换语言/主题不属于蓝图修改。

窗口标题中的 `*` 表示当前语义或布局尚未保存。新建、打开其他工程或关闭窗口前会询问保存、放弃或取消；保存失败或取消时不会离开当前工程。撤销/重做回到最近保存内容时恢复未修改状态。Schema 1 另存为不同目录时，若目录已有蓝图工程文件，需要明确确认替换。Blueprint v2 另存请使用空目录，详见 5.11。

打开文件失败不会清除当前画布或撤销历史。成功切换蓝图后会清空撤销历史、取消旧生成请求并关闭失效的候选审核；这些操作不会接受、拒绝或删除磁盘中的候选文件。请保留同一版本的两个工程文件，避免手工混合不同蓝图的语义与布局。

蓝图工程与生成工作区是独立选择：新建、打开或另存为蓝图不会自动切换 Workspace Root，也不会丢弃工作区编辑器中的源码修改。生成前仍会复验工作区与当前蓝图是否匹配，不匹配时请显式选择新的工作区，不要覆盖旧工程。蓝图与源码同时有未保存修改时，关闭主窗口先询问蓝图，再询问源码；任一提示取消或保存失败都会阻止关闭。蓝图菜单的保存仅保存蓝图，工作区编辑器的保存仅保存当前源码。

若在关闭提示中已明确保存蓝图，随后取消源码提示，已完成的保存不会回滚。首次保存到新目录会按原有另存为规则清理旧的生成、候选审核及外部代码管理上下文；保存到当前蓝图目录不改变项目身份，取消关闭时这些上下文仍保留。两种情况都会保留窗口和未保存的源码。

### 5.1 添加节点

点击工具栏的 `Add node / 添加节点`，选择节点类型：

| 节点 | 用途 |
|---|---|
| `Start / 开始` | 流程入口；一张有效蓝图只能有一个 |
| `End / 结束` | 流程出口，可以有多个 |
| `UI Page / 界面页面` | QWidget 页面或对话框 |
| `Logic Module / 逻辑模块` | 独立业务服务 |
| `Decision / 条件分支` | 根据布尔结果选择后续路径 |
| `External Code / 外部代码` | 已有 C/C++ 代码的只读黑盒模块 |

这张表描述编辑器的六类节点。新 GUI 生成的 Phase 1 运行时只接受一条具有唯一 Start、唯一 End、零个或多个 Logic Module 和可选唯一末端 UI Page 的链；Decision、External Code、多 End 等仍可编辑，但不能用于本阶段运行时生成。

新节点会出现在画布中央附近。拖动节点本体只移动节点；拖动空白画布会平移视图，平移过程中光标显示为闭合手形，松开左键立即结束。鼠标滚轮以鼠标所在位置为中心缩放，范围为 25% 到 300%；平移过程中滚轮缩放仍然可用。按住 Shift 或 Ctrl 拖动空白画布仍然是框选多个节点，按住 Ctrl 或 Shift 点击节点或连线也仍然用于增加或减少选择。画布右键菜单中的 `Fit View / 适应视图` 和 `Reset View / 重置视图` 可以随时框住全部节点或恢复初始视图。

### 5.2 编辑属性

双击画布中的节点会打开 `Edit node / 编辑节点` 对话框，可以在画布上下文中修改名称、说明、输入、输出、约束和验收标准。点击 `Save / 保存` 后，蓝图文档、节点标题和右侧属性面板会立即同步；点击 `Cancel / 取消` 不会修改蓝图。直接编辑产生一条撤销命令，可以使用 Undo / Redo 完整撤销或恢复。

单击一个节点时，右侧 `Properties / 属性` 面板仍会显示同一组字段，可作为 Inspector 和辅助编辑入口；修改后点击 `Apply / 应用`。同时选中多个节点时，属性面板不会修改其中任何一个节点。

输入和输出区域使用表格，每行是一个端口，依次填写名称、类型和说明。点击 `Add input / 添加输入` 或 `Add output / 添加输出` 新增一行，点击该行的 `Delete / 删除` 移除。类型是蓝图中的接口文本，例如 `QString`、`bool` 或项目自定义类型，不要求在编辑时解析为 C++ 类型。Phase 1 运行时会进一步限制类型与绑定规则，自定义类型不能通过运行时生成校验，详见 8.2.1；明确选择旧版模块生成时保留原有接口文本规则。

约束和验收标准区域同样按行编辑。点击 `Add constraint / 添加约束` 或 `Add criterion / 添加验收标准` 新增一项，再直接填写文本。空列表、空字符串、重复项、排列顺序和首尾空白都会原样保留；编辑器不会擅自整理或去重。

两种入口只在点击 `Apply / 应用` 或 `Save / 保存` 时写入蓝图，并各自产生一条完整的撤销命令。切换中英文不会丢失尚未提交的表格内容。

### 5.3 创建连线

直接拖拽是画布上的主要操作方式：

1. 如果需要标签，先在工具栏的 `Edge label / 连线标签` 输入框填写。
2. 按住来源节点右侧的输出端口并拖动，蓝色虚线会跟随鼠标。
3. 移到另一节点左侧的有效输入端口；端口变为绿色表示可以连接。
4. 松开鼠标创建有向连线。松开在无效区域不会修改蓝图，也不会增加撤销记录。

拖拽过程中按 Esc 或点击鼠标右键会取消操作。工具栏中的 `Connect / 连接` 仍然保留：点击后依次点击来源节点和目标节点即可；按 Esc 或点击 `Cancel connection / 取消连接` 可以退出该模式。

Schema 1 中，拖线时从输出端口连到输入端口。松开鼠标后，连线会留在所选端口，保存后重新打开仍会恢复。使用工具栏的 `Connect / 连接` 时，按点击顺序连接节点，默认连到第一对端口。端口位置只影响连线显示，`blueprint.json` 仍按节点记录流程。

条件分支的两条出边应分别使用小写 `true` 和 `false`，其他连线通常留空。系统拒绝自连接，完整流程是否合法需要再由蓝图校验器判断。节点移动后，已有连线会自动跟随。

连接模式会优先解释节点点击；在该模式下双击不会同时打开节点编辑器。需要直接编辑节点时，先按 Esc 或点击 `Cancel connection / 取消连接` 退出连接模式，再双击节点。

### 5.4 删除与撤销

选中一个或多个节点后，点击工具栏的 `Delete / 删除` 或直接按键盘 `Delete` 键即可删除；删除节点时，与它相连的边也会删除。

连线同样可以被选中：单击连线即可选中，不需要精确点在线上，选中的连线使用更粗的高亮颜色显示。此时按 `Delete` 只删除这条连线，两端节点保持不变。

节点和连线可以同时选中，此时 `Delete` 会删除全部选中的对象；其中同时被选中的连线只删除一次，不会与节点删除重复处理。每个被删除的对象各产生一条撤销命令，依次 `Undo` 可以逐条恢复。

只有画布拥有焦点时 `Delete` 才会删除画布对象。焦点在 `Name`、`Description`、连线标签、端口表格或其他文本输入控件中时，`Delete` 仍然是正常的文本编辑键，不会影响画布。

工具栏和 `Edit / 编辑` 菜单都提供 Undo、Redo；移动节点、修改属性、创建连线、删除节点和删除连线均可撤销。

### 5.5 切换语言

打开 `Language / 语言` 菜单：

- `English / 英语` 对应语言代码 `en`
- `Chinese / 中文` 对应语言代码 `zh_CN`

切换立即生效，不需要重启。显式选择会写入本机 `QSettings`，下次启动自动恢复。切换语言只修改编辑器界面，不会翻译已有节点名称、蓝图 JSON、提示词、模型回复、构建日志或生成源码。

### 5.6 右键菜单

画布上右键会按点击位置给出对应菜单，顶部工具栏和菜单栏保持不变：

| 右键位置 | 菜单项 |
|---|---|
| 空白画布 | `Add node / 添加节点`（与工具栏相同的节点类型）、`Select All / 全选`、`Fit View / 适应视图`、`Reset View / 重置视图` |
| 节点 | `Edit node / 编辑节点`、`Generate runtime module / 生成运行时模块`、`Generate module only (legacy v1) / 仅生成模块（旧版 v1）`、`Delete / 删除` |
| 连线 | `Delete / 删除` |

- 右键一个尚未选中的节点或连线时，它会替代原选择成为当前操作对象；右键已经在多选中的节点或连线时保留原有多选；右键空白画布不改变当前选择。
- 菜单项的作用范围与顶部入口保持一致：`Delete / 删除` 作用于当前 selection（多选时会删除全部选中对象），`Edit node / 编辑节点` 打开右键点击的那个节点；运行时生成与工具栏、AI 菜单共用默认动作，旧版模块生成与 AI 菜单共用另一个明确动作。
- 运行时生成只对 `UI Page` 或 `Logic Module` 节点可用；旧版模块生成还支持 `Decision`。两者均要求当前恰好选中一个对象：右键 `Start`、`End`、`External Code` 节点或当前是多选时均不可用，生成或候选审核进行中也不可用。
- 默认运行时生成还会校验整张蓝图，包含 Decision 的蓝图不会自动改走旧版；需要仅生成该模块时，由用户明确选择旧版动作。
- 从空白画布菜单添加节点时，新节点出现在右键点击的位置，而不是画布中央。
- `Select All` 选中画布上的全部节点和连线；`Fit View` 按全部节点范围调整视图并保留 25%–300% 的缩放限制；`Reset View` 恢复 100% 缩放和初始位置。

### 5.7 恢复面板与使用工具栏

关闭 `Properties / 属性` 或 `Build and Export / 构建与导出` 面板后，可以从 `View / 视图` 菜单重新显示。`Reset Layout / 重置布局` 会将属性面板恢复到右侧、构建与导出面板恢复到底部，并显示这两个面板；该操作不会修改蓝图内容或当前界面语言。

`Workspace Editor / 工作区编辑器` 也可从此菜单重新打开。重置布局会将其恢复到底部并隐藏；若源码有未保存修改，先询问保存、放弃或取消，取消时不会重置布局。

主工具栏中的 `Build / 构建` 和 `Export / 导出` 与底部面板按钮执行同一操作，使用相同的工作目录、构建目录、导出目录和 CMake 参数。

### 5.8 切换主题

打开 `View / 视图` → `Theme / 主题`，在两项之间选择：

- `Light / 亮色`：默认主题，与之前的界面一致
- `Dark / 暗色`：适合夜间和长时间编辑

切换立即生效，不需要重启：菜单栏、工具栏、状态栏、停靠面板、表单控件、按钮、输入框、表格、菜单、对话框，以及蓝图画布的网格、节点、端口和连线会同时更新为当前主题。当前主题在菜单中显示为选中状态，选择会写入本机 `QSettings`，下次启动自动恢复。切换界面语言不会改变当前主题，`Theme` 菜单的名称与两项文本会随语言一起翻译。

主题只影响界面配色，不会修改蓝图内容、蓝图中保存的颜色或生成代码；切换主题也不会产生撤销记录。

### 5.9 浏览工作区源码

在构建面板填写工作区根目录，或点击旁边的 `Browse / 浏览` 选择目录；中文路径和空目录均可选择，首次生成可使用已有空目录。切换目录复用保存、放弃或取消提示，取消选择或切换时保留活动工作区。从 `View > Workspace Editor / 视图 > 工作区编辑器` 打开文件浏览面板。它只展示该工作区下的 `generated-project/`，不展示工作区的候选目录和生成清单。展开子目录并双击文本文件可查看源码及相对路径；关闭候选审核窗口后仍可从此入口打开。

生成清单有效时，可以在面板中编辑普通工程文本文件，点击 `Save / 保存` 写回。骨架、契约、外部代码及无法确认保护状态的文件仍为只读。修改后文件路径显示 `*`，切换文件或工作区、刷新、关闭面板或主窗口时会询问保存、放弃或取消。保存前会检查文件路径和磁盘版本，发现外部修改时不会直接覆盖。支持 `.cpp`、`.cc`、`.c`、`.h`、`.hpp`、`.cmake`、`CMakeLists.txt`、`.txt`、`.json` 和 `.md` 的 UTF-8 文本；二进制、不支持的类型及超过 1 MiB 的文件会显示提示。

文件树最多检查 2,000 个条目。每条路径最多显示 32 层，过深的文件夹旁会出现警告图标，其他分支在剩余额度内仍可浏览。

可编辑源码的保存上限为 1 MiB，按写入磁盘的 UTF-8 字节数计算，包括原有的字节顺序标记（BOM）和换行符。超限时原文件和草稿都会保留。可以缩短内容后重试，或先复制草稿到其他编辑器。

在审阅窗口的候选代码和可编辑的工作区源码中，Enter 和 Shift+Enter 都会另起一行。工作区会沿用源码已有的换行格式。在工作区里，选中原文中的特殊分隔符再按 Enter，可把它替换成普通换行。要保留原字符，把光标放在它旁边再按 Enter。

切换工作区会加载新工作区的文件树；取消切换会保留原工作区和未保存内容。外部生成或修改文件后可点击 `Refresh / 刷新` 重新加载。点击 `Build / 构建` 或 `Export / 导出` 前，如有未保存修改，会询问保存、放弃或取消；保存失败或取消时不会开始构建或导出。构建失败后仍可在工作区编辑器中修改源码、保存，再次点击构建。此过程不改动候选审核流程或生成清单。

### 5.10 打开 Blueprint v2

Blueprint v2 通过本机 Node 运行 TypeScript Reader、Registry 与编辑服务。Qt 负责交互和展示，编辑服务重新核对每次变更。

请先安装工具约束的 Node 24（至少 24.18.1，低于 25）和 npm 11，并在仓库根目录运行 `npm ci --ignore-scripts --prefix tools/schema-contracts`，然后重新运行第 4 节的 CMake 配置与构建。CMake 的 `blueprint_v2_reader` 目标会将编译后的 JS、机器 Schema 和既有 Ajv 依赖放在可执行文件旁的 `v2-reader` 目录；整目录需一同保留。构建阶段不自动联网安装依赖。缺少运行条件时，v2 打开入口会提示设置方法，原 Schema 1 功能仍可使用。

在 **File → Open Blueprint v2... / 文件 → 打开蓝图 v2…** 选择包含 `blueprint.json` 的工程目录。可以另行选择可信声明 JSON 文件，内容为 `{ "descriptors": [...], "trustedLocks": [...] }`；不选择时 Registry 为空，文档中的插件锁不会自动成为已安装或可信插件。声明文件由用户独立提供，不能把蓝图自身的锁当作来源验证；这一步不安装或执行插件，也不验证实际插件包的文件哈希。

可直接打开仓库的 [examples/blueprint-v2-readonly](../examples/blueprint-v2-readonly/README.md)。先不选择声明文件，观察 3 个 UnknownNode 及缺失插件诊断；再打开同目录并显式选择其中的 `trusted-declarations.json`，观察 KnownNode、普通 Edge 和声明式 Channel。这个示例复用真实契约 fixture，演示哈希并不代表下载或校验了插件包。

结构合法的图即使缺少插件或存在语义错误，仍会显示全部节点。KnownNode 表示精确定义和可信锁均匹配；UnknownNode 显示原始身份、端口和不可识别原因。属性错误与定义是否可识别分别显示。选择节点可以查看其身份、属性与端口；诊断中保留稳定错误码和来源路径。重复节点 ID 不会合并记录；连接端点有歧义时保留连接记录并说明原因。

画布支持框选、拖动、平移和缩放。布局单独保存在用户数据目录，按工程路径恢复。切换回旧工程时使用 **File → Return to Schema 1 project**。

文件非法、版本不支持、Node 不可用或通信失败会给出错误，并保留当前工程。切换前仍处理当前蓝图和工作区源码的未保存修改；Cancel 不切换。有构建任务运行时请等待它结束。

#### 新建单 Unit 的 Qt 蓝图

准备三个互相独立的目录，分别用于蓝图、生成工作区和导出工程。首次使用时请提前创建空目录。构建输出也应位于蓝图目录之外。

1. 新建 Blueprint v2 工程，选择一个空目录。单独选择[示例声明](../examples/blueprint-v2-editor/trust.json)，指定工程 ID 和名称，选择 `org.blueprint.qt/widgets`。示例锁用于本地演示，未验证外部插件包。
2. 从节点库加入 Start、Logic Module、UI Page 和 End。依次将前一个节点的控制输出拖到后一个节点的控制输入。
3. 把逻辑模块的 `message` 和 `count` 数据输出分别连到页面的同名输入。选中模块或页面，编辑名称与描述。缺少必要连线时可以继续编辑，生成前需要完整编译通过。
4. 混选节点和连线后按 Delete，确认框会分别列出随节点移除的连线和单独选中的连线。同一条连线只列一次。撤销一次即可恢复这次删除的全部节点和连线。撤销历史最多保留 64 个状态，缓存预算为 32 MiB。保存或另存成功会清空撤销历史。布局单独保存。重开时选择原声明文件。
5. 选择与蓝图目录分离的空工作区。逐个生成逻辑模块和页面，在接受任何文件前提交需要返工的行级意见。审阅最新版并逐项人工接受。若修改了拓扑或属性，重新保存并等待编译，原工作区不匹配时选择新工作区。
6. 构建并运行生成的应用，检查逻辑模块的输出是否显示在页面上。导出到预先创建的空目录，再从导出目录单独配置 CMake、构建并启动应用。详见 [Blueprint v2 生成](#825-blueprint-v2-生成)和[行级审阅](#826-行级审阅与-ai-返工)。

### 5.11 Blueprint v2 属性编辑与保存

可保存的 v2 工程必须位于已存在的独立目录，目录内只有 `blueprint.json`，可信声明文件从目录外单独选择。生成工作区、导出工程、Schema 1 工程、链接或不安全路径不能作为保存目标；程序不会清理目录或覆盖其他工程。仓库示例旁有 README 和声明文件，因此可原地浏览，但编辑前请仅将其 `blueprint.json` 复制到另一个干净目录。复制不会迁移格式或安装插件。

属性表单可编辑工程名、可信 KnownNode 已声明的直接标量属性和静态端口显示名。UnknownNode 内部数据、插件锁、端口身份、Channel 和 driverBindings 保持只读。

选择节点后点击 **Edit v2 values…**，在专用表单中修改工程名称和该节点的可编辑字段。工程名及端口显示名按普通文本填写；属性值按 JSON 标量填写，例如 `"温度"`、`true`、`12.5`、`null`，不接受对象或数组。UnknownNode 不显示内部编辑字段，仍可在允许编辑的独立工程中修改工程名称。

点击 **Apply preview (not saved)** 提交整批预览，再由 **Save / 保存** 或 **Ctrl+S** 显式写入。预览会更新节点文本、属性、端口和诊断，但不写磁盘；只有保存并重新读取复验成功后，才清除未保存标记并更新磁盘基线。非法属性或不允许的编辑被 TypeScript 拒绝，原文件与已接受的预览不会被部分修改。结构合法但存在其他语义错误的工程仍可保留式保存；这不授予生成能力。

标量修改只替换相应值，节点和边的增删只改动相关数组片段。未修改的未知字段、转义、键顺序与 opaque 数据保留原文。

发现磁盘被外部修改时，保存会报告冲突并保留草稿，不强制覆盖或自动重试。请先核对外部文件，再显式重新加载；重新加载会重新建立基线，不会自动合并两份修改。保存期间不能切换工程、关闭窗口或再次保存。若能确认请求尚未发出（例如 Node 未能启动），界面保留草稿，修复运行环境后可再次显式保存。若进程或通信在请求发出后失败，文件可能已经写入；界面会区分“未写入”和“提交状态未知/复验失败”，后者必须先重新读取检查，不会假称原文件一定没变或盲目回滚。

New、Open、返回 Schema 1 和关闭窗口会处理 v2 未保存修改。Save 必须等待异步保存复验成功才继续切换，失败则保留当前工程；Discard 放弃当前草稿，Cancel 保持原状。原 Schema 1 和工作区源码的保存提示与流程不变。

**另存为**时选择已存在的空目录。编辑器会保留原工程，并为新路径单独保存当前节点位置、视口中心和缩放比例。即使布局已经保存，也无需先移动节点。若目标路径已有布局，编辑器会保留该文件并提示布局未复制。此时新工程的蓝图已写入，当前布局仍标为未保存。要保留当前布局，可另存到其他空目录。

## 6. 运行离线登录示例

这一节保留原 MVP 的 legacy v1 模块工程示例。它会读取 `tests/fixtures/login-demo/blueprint.json` 和固定 Fake AI 响应，创建工程、接受候选、构建、导出并运行导出项目自己的测试，全程不访问模型服务。示例含 Decision 与多个 End，其测试调用模块并验证登录流程；它不通过新的 Phase 1 运行时生成校验，也不表示生成入口自动执行该图。新运行时离线测试见 8.2.4。

只做临时验收：

```powershell
ctest --test-dir $buildRoot -C Debug -R '^end_to_end$' --output-on-failure
```

要保留导出结果，准备一个已存在的空目录：

```powershell
$demoOutput = 'C:\bp-login-demo'
New-Item -ItemType Directory -Path $demoOutput -ErrorAction Stop | Out-Null
$env:BLUEPRINT_DEMO_OUTPUT_DIR = $demoOutput

try {
    ctest --test-dir $buildRoot -C Debug -R '^end_to_end$' --output-on-failure
    if ($LASTEXITCODE -ne 0) { throw 'Login demo acceptance failed' }
} finally {
    Remove-Item Env:BLUEPRINT_DEMO_OUTPUT_DIR -ErrorAction SilentlyContinue
}
```

同一个目录不能重复用于导出。需要再次运行时，应删除旧目录后重新创建，或者换一个新的空目录。导出成功后可以单独构建：

```powershell
$demoBuild = 'C:\bp-login-build'
cmake -S $demoOutput -B $demoBuild -G Ninja `
  -DBUILD_TESTING=ON `
  -DCMAKE_PREFIX_PATH="$qtRoot"
cmake --build $demoBuild
ctest --test-dir $demoBuild -C Debug --output-on-failure --no-tests=error
```

示例账号是 `demo`，密码是 `secret`。它只用于离线测试，不连接真实认证服务。

## 7. 构建和导出已有工作目录

底部 `Build and export / 构建与导出` 面板用于处理已经由 `ProjectScaffolder` 创建好的工作目录。工作目录至少包含 `generated-project/` 和 `generation-manifest.json`；产生候选或导入外部代码后，还会出现相应目录：

```text
workspace/
├─ generated-project/
├─ candidates/             # 有候选批次时出现
├─ external/               # 导入外部代码后出现
└─ generation-manifest.json
```

面板字段的含义：

| 字段 | 填写内容 |
|---|---|
| Workspace root | 包含 `generated-project/` 的工作目录，不是 `generated-project/` 本身 |
| Build directory | 独立的绝对构建目录；不要放在源码目录内部 |
| Empty export directory | 已存在的绝对空目录 |
| CMake executable | `cmake` 或 `cmake.exe` 的完整路径 |
| Configure arguments | CMake 生成器和 Qt 路径等参数 |

MinGW/Ninja 示例参数：

```text
-G Ninja -DCMAKE_PREFIX_PATH=E:/Qt/6.9.3/mingw_64
```

点击 `Build / 构建` 后，程序依次执行 CMake 配置和编译，日志区显示标准输出、错误输出和退出码。点击 `Export / 导出` 会把当前工程复制到空目录，并携带 `generation-manifest.json`、蓝图快照和已复验的外部代码。候选目录和工作目录中的构建产物不会导出。

构建操作会执行工作目录中的 CMake 和源码。来源不明的生成代码应先人工审查。

## 8. AI 设置与人工真实集成

### 8.1 GUI 设置与连接测试

从主窗口打开 `AI > AI Settings... / AI 设置...`。Provider 固定为 `openai-compatible`；默认端点为 `https://api.deepseek.com/chat/completions`，默认模型为 `deepseek-flash`。端点必须是没有用户名、密码、查询串或片段的 HTTPS URL。修改后可先点 `Test Connection / 测试连接`，再决定是否保存非敏感设置。

连接测试只验证当前端点、模型和凭据是否能够完成一个受限请求。成功不表示后续代码一定正确；失败可能来自网络、超时、认证、余额或计费、限流、端点、模型、响应格式或服务暂时不可用。界面不会显示原始服务商响应，也不会保存密钥。

GUI 生成与候选审核复用以下核心入口：

- `OpenAiCompatibleClient`：向 HTTPS Chat Completions 接口发送请求。
- `GenerationService::generate()`：发起异步生成并校验响应。
- `GenerationService::persistCandidate()`：把有效结果保存为候选批次。
- `previewCandidate()`、`acceptCandidate()`、`rejectCandidate()` 和 `cancelCandidate()`：完成候选审核。

真实模型密钥只从当前进程的 `BLUEPRINT_AI_API_KEY` 环境变量读取。在启动编辑器或人工工具的同一个 PowerShell 窗口中临时设置：

```powershell
$env:BLUEPRINT_AI_API_KEY = '<paste the key only in this terminal>'
```

不要把密钥写入 `.env`、PowerShell/CMD 启动脚本、CMake 参数、蓝图、生成工程、候选、测试夹具或其他项目文件。使用完毕后执行 `Remove-Item Env:BLUEPRINT_AI_API_KEY`，关闭终端也会清除该进程环境。密钥疑似泄露时，应立即在服务商控制台撤销并创建新密钥；不要只修改本地字符串。

### 8.2 从窗口生成与审核代码

工具栏默认使用 `Generate runtime module / 生成运行时模块`（v2）。AI 菜单及节点右键菜单另有 `Generate module only (legacy v1) / 仅生成模块（旧版 v1）`，可在新空目录或与蓝图匹配的已有 v1 工作区继续生成 Logic Module、UI Page、Decision 的模块候选。旧版动作保留原通用校验和文件保护，不装配执行流程，也不要求 v2 factory。运行时失败不会自动回退；每个动作均拒绝复用另一版本的工作区。下面步骤描述默认运行时流程，旧版共享候选审核步骤，但 Build 后的主入口仍为原占位窗口。

1. 在底部构建面板填写工作目录的绝对路径，或使用 `Browse / 浏览` 选择目录。目录必须预先存在；首次使用建议选择专门的空目录，不要使用源码仓库或存放其他重要文件的目录。
2. 完成符合 Phase 1 的线性蓝图，例如 `Start → Logic Module → UI Page → End`，填写模块说明、端口及验收标准，并选中一个 Logic Module 或末端 UI Page。第一个模块不能声明输入，后续输入按 8.2.1 绑定。选中 Decision 时默认运行时动作不可用，只有明确的旧版模块动作可用；未选中、选中多个对象或选中 Start、End、External Code 时，两种生成入口均不可用。
3. 通过工具栏或 AI 菜单发起运行时生成。窗口显示当前节点和请求状态；生成期间可以取消。真实生成最多等待 180 秒，失败时显示经过脱敏的错误类别，不显示服务商原始响应。
4. 生成成功后会打开候选审核窗口。选择文件查看逐行差异，需要返工时先添加行级意见并提交审阅，再对最新候选逐项作出决定，详见 8.2.6。
5. 逐个选择文件：可以接受原候选、编辑候选后接受，或拒绝文件。拒绝不会改写当前工程。接受仅写入所选文件，并记录候选状态和文件哈希。
6. 如果显示 Conflict，说明当前文件与生成基线不一致。仔细检查手工修改，只有明确确认后才会覆盖。审核后文件又被其他程序修改时，旧预览不能继续接受；先刷新预览，再重新检查和确认。
7. 取消剩余候选不会回滚已经接受的文件。候选内容和审核记录保留用于追溯。对链中的每个 Logic Module 和 UI Page 分别 Generate，并人工审核、接受所需实现与测试，确认各节点的固定 factory 已定义。
8. 按第 7 节点击 Build，构建包含 `generated_app` 的完整工程；通过后按 8.2.3 从终端运行，再 Export 到空目录并独立构建运行。编辑器没有 Run 入口，不会自动执行模型返回的代码。

生成请求固定绑定发起时的蓝图、节点和工作目录，之后切换选择不会把结果写到另一个节点。修改蓝图语义或工作目录会使进行中的请求和打开的审核失效。仅拖动节点或切换界面语言不会改变生成内容。

工作目录中的骨架和契约必须与蓝图和生成模式匹配。初始化失败会显示具体原因，例如不支持的运行时蓝图、v1/v2 工作区模式不匹配、受保护文件变化或缺失；失败时不会开始 AI 请求，也不会自动清空或覆盖旧工程。蓝图变更或切换模式后旧工作目录不会自动迁移；出现不匹配提示时，请使用新的空工作目录。不要手工修改受保护的契约、主入口、控制器、占位文件或 CMake 骨架以绕过校验。

重新启动编辑器后，打开原工程，选择原工作区和节点，使用 **Resume review / 恢复审阅** 继续审核。

#### 8.2.1 支持的启动链与数据契约

运行时支持 `Start → 零个或多个 Logic Module → 可选的唯一末端 UI Page → End`。必须恰好有一个 Start、一个 End，全部节点都处于同一条连通链。页面若存在，必须直接连接 End，且没有数据输出端口；Schema 1 的 Start 和 End 不能声明数据端口。Blueprint v2 使用静态控制端口连接这两个节点，见 8.2.5。按 Flow 连线的方向执行，不按节点 ID、JSON 数组顺序或画布位置执行。核心 `createRuntime()` 接受只有 Start / End 的空链；GUI Generate 需要选中一个可生成模块，因此窗口内的生成步骤至少包含一个 Logic Module 或 UI Page。

第一个模块的 Inputs 为空。每个后续输入必须在直接前驱的 Outputs 中有同名、同声明类型的端口；控制器仅传入该节点声明的输入键，不保留所有前序输出为全局上下文。不支持重命名、默认值、外部初始输入和转换；即使 `int` 可以转成 `double`，或者一个端口声明为 `QVariant`，两端声明类型不同仍不能绑定。

`Inputs` 和 `Outputs` 使用 `QVariantMap`，可声明的端口类型为 `bool`、`int`、`double`、`QString`、`QByteArray`、`QStringList`、`QVariantList`、`QVariantMap` 和 `QVariant`。同一输入列表或输出列表中的端口名称必须非空且唯一。Logic Module 返回的输出键必须与声明精确一致，不能缺少或多出键；每个值必须有效，并匹配声明的精确 Qt metatype。声明为 `QVariant` 的输出接受任意有效 QVariant，但不接受无效值。缺失、无效、类型错误、空 factory 结果或模块异常均使应用启动失败。

末端 UI Page factory 消费传入的 Inputs，并在构造页面时复制后续使用的数据；Inputs 引用只在 factory 调用期间有效，不能保留给异步事件或回调。控制器实际调用 `show()`，并以 `std::unique_ptr` 持有页面跨 Qt 事件循环；factory 接收空 parent，不能另设父对象、建立第二个所有者或自行删除返回对象。控制器关闭 `WA_DeleteOnClose`，避免窗口自行删除与所有权冲突。End 表示启动链装配完成；有页面时继续事件循环，普通窗口由用户关闭，仅逻辑链执行完成后直接退出。

本阶段不支持 Decision、External Code 运行时、带标签连线、分支、合流、环、并行、多页面、非末端页面、页面数据输出、Start/End 数据端口、外部初始输入、自定义端口类型或隐式转换。

#### 8.2.2 固定 factory 与文件保护

GUI 的默认运行时动作使用 `GenerationController::startRuntime()` 和 `ProjectScaffolder::createRuntime()`。每个 v2 节点的受保护契约声明一个固定的 `createModule_HASH` factory，HASH 来自节点 ID；实际名称、命名空间和参数应以当前 `contract.h` 为准。Logic factory 接收 `QObject *parent`，UI Page factory 接收 `const Inputs &inputs, QWidget *parent`，都返回该保护契约类的 `std::unique_ptr`。Logic 实现必须重写 `execute(const Inputs &)`。AI 可自行命名具体实现类和文件，装配器通过固定 factory 调用，不猜测这些名称。

factory 必须在当前节点 `src/modules/<node-id>/implementation/` 的 `.cpp` 或 `.cc` 文件中定义，使用契约中的精确命名空间和签名；默认参数只保留在受保护声明，定义中不要重复。AI 候选只能写入该节点的 `implementation/` 或 `tests/<node-id>/`，扩展名限定为 `.h`、`.hpp`、`.cpp`、`.cc`；每个测试 `.cpp` / `.cc` 都是独立可执行程序，需提供自己的 main。主入口、WorkflowController、CMake、公共类型、节点契约和保护占位文件由系统生成并保持只读，候选不能接管它们。

Accept 只表示所选内容已写入并记录哈希，不能证明 factory 存在或业务正确。CMake configure、`blueprint_modules` 编译或 `scaffold_smoke` 成功也不能证明完整应用可构建；缺少任意 factory 时，`generated_app` 会在链接阶段失败。应人工检查候选，再构建完整应用并实际运行。

#### 8.2.3 构建、运行与独立导出

完成全部节点的人工 Accept 后，在 Build and Export 面板选择独立构建目录并执行 Build。终端也可显式构建应用 target；以下路径应与实际工作区和面板配置一致，并沿用第 3 节的 Qt / MinGW 环境：

```powershell
$runtimeWorkspace = 'C:\bp-runtime-workspace'
$runtimeBuild = 'C:\bp-runtime-build'
$runtimeProject = Join-Path $runtimeWorkspace 'generated-project'
$env:PATH = "$qtRoot\bin;$mingwRoot\bin;$ninjaRoot;$env:PATH"
cmake -S $runtimeProject -B $runtimeBuild -G Ninja `
  -DBUILD_TESTING=ON `
  -DCMAKE_PREFIX_PATH="$qtRoot"
cmake --build $runtimeBuild --target generated_app
& (Join-Path $runtimeBuild 'generated_app.exe')
```

Qt 的 `bin` 与构建所用 Qt 版本、编译器及架构必须匹配。带 UI Page 的普通应用不会像离线 fixture 那样自动退出；检查页面内容和交互后关闭窗口。逻辑链执行完成会直接退出，启动失败返回非零退出码。

在 GUI 中 Export 到已存在的空目录后，可独立构建和运行导出工程。以下 `$runtimeExport` 指向导出目录本身：

```powershell
$runtimeExport = 'C:\bp-runtime-export'
$runtimeExportBuild = 'C:\bp-runtime-export-build'
cmake -S $runtimeExport -B $runtimeExportBuild -G Ninja `
  -DBUILD_TESTING=ON `
  -DCMAKE_PREFIX_PATH="$qtRoot"
cmake --build $runtimeExportBuild
ctest --test-dir $runtimeExportBuild --output-on-failure --no-tests=error
& (Join-Path $runtimeExportBuild 'generated_app.exe')
```

Windows 开发诊断需要捕获 Qt 启动错误时，可在当前终端临时设置通用 Qt 环境变量 `QT_FORCE_STDERR_LOGGING=1`，将 `qCritical` 等日志送入 stderr；使用后移除该环境变量。它用于开发日志诊断，不是生成应用的生产测试开关，也不会使窗口自动退出。通过 Qt Creator 设置项目环境变量的方法见 [Qt Creator 官方说明](https://doc.qt.io/qtcreator/creator-how-set-project-environment.html)。

#### 8.2.4 v1 兼容与验证边界

`generation-manifest.json` 仍严格包含六个字段：`version`、`blueprintSha256`、`modules`、`protectedFiles`、`files` 和 `batches`，仅接受版本 1 或 2。GUI 的明确旧版动作调用原 `ProjectScaffolder::create()` 与 `GenerationController::start()`，保留 module-only v1 的原字节产物和占位入口；默认运行时动作使用 v2。两种模式不会自动迁移、互相复用工作区或在失败时自动回退。已有 v1 工程可继续在 GUI 生成候选、审核接受及 Build / Export；要生成新运行时，请选择新的空工作区。

新增离线 `tests/fixtures/runtime-linear/` 使用固定 Fake AI 响应，经生成控制器和 Candidate Review 人工接受入口构建应用；测试实际启动 `generated_app`，检查 Flow 顺序、传值、真实页面显示和持有，并独立构建运行导出结果。fixture 为验证而自行退出，不能将其退出行为当成普通应用行为。可运行专项测试：

```powershell
ctest --test-dir $buildRoot -C Debug -R '^runtime_(assembly|end_to_end)$' --output-on-failure
```

第 6 节登录示例和 8.3 的人工集成工具使用 legacy v1。Blueprint v2 的真实模型生成、行级返工、构建与导出验收记录见[实现进度](implementation-progress.md)。

#### 8.2.5 Blueprint v2 生成

通过「打开 Blueprint v2」选择已保存的工程和独立可信的声明包。受支持的图是单 Unit 的 Start → LogicModule* → 可选末端 UiPage → End。每个数据输入由控制流直接前驱的同名、同类型输出通过显式数据边绑定。编译失败时，界面显示诊断。

1. 在 Build / Export 面板中选择独立的生成工作区、构建目录和空导出目录。路径应与蓝图工程目录分开。
2. 配置 AI Provider，选中一个 LogicModule 或 UiPage，再点击 Generate。需要生成多个模块时分别处理。
3. 在 Candidate Review 检查每个文件，再点击 Accept 或 Reject。生成期间修改蓝图语义或切换工程会使候选上下文失效。语义编辑保存后，编辑器会重新编译新基线。
4. 接受所需模块后点击 Build，再点击 Export。构建与导出要求工作区与当前编译结果匹配。蓝图语义变更导致工作区不匹配时，请选择新工作区重新生成。导出目录内含可独立配置和构建的 CMake 工程。

生成和导出读取蓝图原文用于验证，正式文件写入发生在生成工作区与导出目录。画布布局可以独立调整和保存。

#### 8.2.6 行级审阅与 AI 返工

Schema 1 和 Blueprint v2 均可在 Candidate Review 查看本次生成的文件。首次审阅可与当前文件比较，后续轮次可对照上一个候选版本。选择候选侧的代码行或连续行范围，为不同文件分别添加评论。提交前可编辑或删除评论。

开始输入后，草稿锚点固定在原候选版本、文件和行范围。切换视图不会移动锚点。关闭时会尝试保存草稿，保存失败时窗口会保留原文并显示错误，可重试或明确放弃。

1. 先保存或放弃输入框中未保存的评论，再点击 Submit Review，将这一轮的评论、文件、版本、摘要和相关代码上下文一起发给当前 AI Provider。
2. 新候选生成后重新审阅。旧版本和已提交的评论仍可查阅。候选或原文件的摘要变化时，旧锚点会显示为过期。
3. 可以继续评论并提交下一轮。审阅通过后逐项 Accept，需要丢弃的文件可 Reject。正式文件的写入仍经过候选校验和冲突保护。

会话保存在生成工作区。关闭窗口后，选择原工作区和节点即可恢复审阅。移动或备份工作区时，将候选目录、审阅数据和生成清单一起保留。

### 8.3 构建和运行人工集成工具

`manual_ai_integration` 是真实请求的人工验收路径，默认 `BUILD_MANUAL_AI_INTEGRATION=OFF`，因此普通配置和构建不会创建它。准备一个独立的 ASCII 构建目录，并显式开启：

```powershell
$manualBuild = Join-Path $env:LOCALAPPDATA 'QtBlueprintGenerator\manual-ai'
cmake -S . -B $manualBuild -G Ninja `
  -DBUILD_TESTING=OFF `
  -DBUILD_MANUAL_AI_INTEGRATION=ON `
  -DCMAKE_PREFIX_PATH="$qtRoot"
cmake --build $manualBuild --target manual_ai_integration

$env:BLUEPRINT_AI_API_KEY = '<paste the key only in this terminal>'
try {
    & (Join-Path $manualBuild 'manual_ai_integration.exe')
} finally {
    Remove-Item Env:BLUEPRINT_AI_API_KEY -ErrorAction SilentlyContinue
}
```

默认使用 DeepSeek 端点和 `deepseek-flash`。可按服务商当前文档覆盖端点、模型和总等待时间：

```powershell
$manualWorkspace = 'C:\existing-empty-manual-workspace'
New-Item -ItemType Directory -Path $manualWorkspace -ErrorAction Stop | Out-Null
& (Join-Path $manualBuild 'manual_ai_integration.exe') `
  --endpoint 'https://provider.example/v1/chat/completions' `
  --model 'provider-model' `
  --timeout-seconds 90 `
  --workspace $manualWorkspace
```

不传 `--workspace` 时，工具创建隔离的临时工作目录。显式覆盖时，目录必须在调用前已经存在、为空且为绝对路径；从该目录到文件系统根的任一级都不能是 symlink、Windows junction 或其他 reparse point。工具不会创建、清空或复用不合格的覆盖目录，拒绝时不会改动链接目标。成功后的目录不再为空，因此不能原样用于下一次运行。

工具先检查密钥和工作目录边界，再校验内置 Blueprint，调用 `ProjectScaffolder`，从脚手架 IR 和模块契约编译真实提示词；提示词明确把候选限制在 `src/modules/manual_logic/implementation/` 或 `tests/manual_logic/`，并只允许 `.h`、`.hpp`、`.cpp`、`.cc`。随后通过 `OpenAiCompatibleClient` 和 `GenerationService` 请求并严格校验响应，最后调用 `persistCandidate()`。成功时会保留并输出工作目录和候选批次 ID，方便人工检查。它只保存 `active/pending` 候选，从不调用 `acceptCandidate()`，所以 `generated-project` 不会因本次模型回复被自动覆盖。

固定退出码约定：`0` 成功；`2` 参数错误；`3` 缺少环境密钥；`4` 内置蓝图校验失败；`5` 工作目录或脚手架失败；`6` 提示词准备失败；`7` 非超时的网络或服务商失败；`8` 客户端超时、HTTP 408 或工具总等待超时；`9` 模型响应未通过严格校验；`10` 候选持久化失败。输出只包含固定安全摘要，不包含密钥、Authorization 头、完整提示词、原始响应正文，模型返回的节点 ID、文件路径或校验错误也不会回显。

真实请求可能产生服务商费用，即使最终响应校验失败也可能计费。运行前确认账户、模型价格、配额和数据处理政策；遇到认证、余额、限流、模型或端点错误时，先在 GUI 的连接测试中验证相同设置，再查服务商控制台。不要为了“跑通”而放宽 HTTPS、响应结构、路径、大小或候选边界。

模型返回内容必须是项目规定的 JSON 格式，并通过文件数量、大小、扩展名和相对路径校验。允许的源码扩展名是 `.h`、`.hpp`、`.cpp` 和 `.cc`。未经接受的候选不会覆盖工程文件，接受候选也不代表代码已经通过编译或业务验收。

开发者可从以下测试查看完整调用示例：

- `tests/tst_generation_service.cpp`：请求、网络响应和安全校验。
- `tests/tst_project_scaffolder.cpp`：工程骨架与候选生命周期。
- `tests/tst_end_to_end.cpp`：蓝图到导出工程的离线完整链路。

## 9. 外部代码导入

1. 在底部 Build and Export 面板填写一个已存在的绝对 `Workspace root / 工作目录`。它是生成工作区，不是保存 `blueprint.json` 的蓝图工程目录。
2. 选中 External Code 节点，在属性面板填写名称、说明、输入/输出端口、约束和验收标准，并先点击 Apply 应用契约。
3. 打开外部代码管理窗口，选择源代码根目录，再分多次添加头文件或源文件到待选列表。例如先从 `include/` 选择 `api.h`，再次添加时从 `src/` 选择 `api.cpp`，最后统一点击导入。支持 `.h`、`.hpp`、`.c`、`.cpp`、`.cc` 和 `.cxx`，保留源根目录内的相对目录层级，不会自动扫描或导入未选中的文件。添加、移除或清空待选列表都不写入工作目录；取消选择保留原列表，确认更换源根目录会清空旧待选列表。
4. 全新节点显示中性的“未导入”。导入成功后，文件保存在 `external/<node-id>/`，现有 `import-manifest.json` 记录接口契约和 SHA-256。通过已导入文件列表只读查看源码，通过 Verify 验证契约、哈希及完整文件清单。已有关联导入的清单缺失或损坏仍显示错误；验证失败时不会继续展示旧源码为有效结果。
5. 原源码或已应用契约变化后，将同一组相对路径再次加入待选列表，明确确认重新导入并重新绑定当前契约。它不会删除文件，也不会接管未知文件、损坏的清单或其他节点的数据。移除待选条目不会删除已导入文件；重新导入不能增删原清单中的路径，文件集变化请使用新的工作区，不要手动删除保护文件来绕过检查。

源目录和工作区本身可包含中文，但导入文件的相对路径仍遵守现有可移植路径规则：文件名及子目录名使用 ASCII 字母、数字等安全字符，不使用空格、中文、保留设备名或大小写别名；链接、重解析点、路径穿越及根目录外文件会被拒绝。失败会显示导入器的具体错误，不会自动删除工程。

管理操作使用已应用的节点契约，不会自动提交属性草稿。导入、验证和查看不改变蓝图语义、布局或 Undo/Redo；修改契约后旧导入会验证失败，Undo 回原契约可恢复验证。切换项目、节点或工作目录后旧管理上下文失效，需重新打开。生成或候选审核进行中不允许写入外部代码。

外部模块不会作为 AI 生成目标；相邻模块的提示词只包含人工填写的接口契约，不把外部源码发送给模型。查看器只读；候选接受不得写入外部文件。导入不等于自动链接或运行外部库，Runtime Assembly Phase 1 不支持 External Code 运行时装配；包含外部模块的蓝图仍可编辑和管理导入，但不通过新 GUI 运行时生成校验。

专项测试：

```powershell
ctest --test-dir $buildRoot -C Debug -R '^external_code_(importer|gui)$' --output-on-failure
```

## 10. 常用测试

```powershell
# 所有测试
ctest --test-dir $buildRoot -C Debug --output-on-failure

# 画布交互
ctest --test-dir $buildRoot -C Debug -R '^blueprint_scene$' --output-on-failure

# 结构化节点属性编辑
ctest --test-dir $buildRoot -C Debug -R '^node_properties_editor$' --output-on-failure

# 中英文切换
ctest --test-dir $buildRoot -C Debug -R '^language_switch$' --output-on-failure

# AI 请求与响应校验
ctest --test-dir $buildRoot -C Debug -R '^generation_service$' --output-on-failure

# 工程骨架与候选流程
ctest --test-dir $buildRoot -C Debug -R '^project_scaffolder$' --output-on-failure

# 线性运行时契约与实际应用启动
ctest --test-dir $buildRoot -C Debug -R '^runtime_(assembly|end_to_end)$' --output-on-failure

# 构建、导出和恢复
ctest --test-dir $buildRoot -C Debug -R '^project_exporter$' --output-on-failure
```

## 11. 常见问题

### 提示缺少 `Qt6*.dll`

启动程序的终端没有包含 Qt 的 `bin` 目录。重新执行环境准备中的 `$env:PATH` 设置，再从同一终端启动。CTest 已自动为测试补充 Qt 运行库路径。

### AutoMOC 或编译器在中文路径报错

把构建目录改到纯 ASCII 路径，例如 `%LOCALAPPDATA%\QtBlueprintGenerator\build`。源码目录仍可保留中文路径。

### 点击 Build 后提示找不到源码

`Workspace root` 必须指向工作目录根部，其中要有 `generated-project/`。不能直接填写导出后的工程目录，也不能填写当前编辑器仓库。

### Export 拒绝目标目录

导出目录必须已存在、为空、使用绝对路径，且不能与工作目录重叠。为避免误覆盖，程序不会导出到非空目录。

### 无法生成，或提示工作目录与蓝图不匹配

先确认正在运行最新构建，并检查是否只选中了一个可生成节点、所选动作与工作区版本是否一致、工作目录是否为已存在的绝对路径。默认运行时动作还要求蓝图符合 8.2.1 的线性限制；已有 v1 工程请明确选择旧版模块动作，要使用 v2 时另选新的空目录。已变化的蓝图也需匹配的新工作区，已有目录只接受与其契约和模式一致的蓝图，不会自动回退或覆盖。认证失败或缺少密钥时，在设置好环境变量的终端中重新启动编辑器，再检查 AI 设置。

### Accept 或 smoke 已成功，为什么完整 Build 仍报 `createModule_...` 未定义？

Accept 只写入文件，smoke 只检查骨架；它们不会替代应用链接。检查每个节点实现目录内是否在 `.cpp` / `.cc` 中定义了对应受保护契约的 factory，并核对命名空间、参数和返回类型。仅有具体类、头文件声明或模块测试成功仍不足以完成应用链接。补齐实现后重新配置和构建完整 `generated_app`。

### 应用启动后没有窗口，或提示输出类型错误

仅 Logic Module 的蓝图正常执行后直接退出。要显示窗口，使用唯一末端 UI Page 并生成、接受其 factory。启动失败时，检查每个 Logic Module 的输出是否包含精确声明的键、有效值和精确 Qt 类型；`int` / `double` 等不会隐式转换。第一个模块 Inputs 为空，后续只从直接前驱同名、同声明类型端口取值。Windows 下需要捕获 Qt 错误日志时，按 8.2.3 临时设置 `QT_FORCE_STDERR_LOGGING=1`。

## 12. 相关文档

- [README](../README.md)
- [MVP 实施计划](mvp-implementation-plan.md)
- [实现进度](implementation-progress.md)
- [中英文界面切换计划](plans/2026-09-09-bilingual-ui.md)
- [C++/Python 混合开发后续规划](multilanguage-development-design.md)
