# Qt Blueprint Generator 使用指南

想先看实际界面，可打开[蓝图编辑器操作图解](editor-walkthrough.md)，从启动欢迎页一直看到示例运行。

## 1. 从空画布开始

启动后可在画布中央选择 **体验离线示例…**、**新建工程…** 或 **打开工程…**。首次从源码启动，请先按第 3、4 节准备 Qt、Node.js 和蓝图读取器。

按 Ctrl+N 新建，按 Ctrl+O 打开。也可以从文件管理器将一个本地工程目录或 `blueprint.json` 拖到欢迎页。编辑器会先填入路径，等你选择节点库并确认后再打开。已有生成工作区可从 **视图 → 构建与导出** 进入。

### 先跑通离线示例

1. 点击 **体验离线示例…**，在已有工程和工作区之外选择一个可写的父目录。编辑器会新建 `QtBlueprint-XXXXXX` 文件夹，打开四节点蓝图，自动填入工作区、构建和导出路径。
2. 等待提示“离线示例已就绪”。在工具栏点击 **审阅计算模块**，查看 `compute.cpp`，确认后点击 **接受原候选** 并关闭审阅窗口。再点 **审阅结果页**，同样审阅并接受 `result.cpp`。两份代码均随编辑器提供，无需 API 密钥，也无需点击生成。窗口较窄时可从 **AI** 菜单进入这两项审阅。
3. 按第 3、7 节准备工具链，在 **CMake 选项** 中配置 Ninja 和 Qt 路径，再点击 **构建**。构建成功后，点击工具栏的 **运行…**，核对路径并确认启动。保留示例原代码时，窗口会显示 `P2B runtime` 和数字 `2`。关闭应用窗口或点击 **停止** 即可结束。若运行按钮不可用，见第 9 节。

建议先完成审阅再改动蓝图。重启后打开示例的 `project` 目录，保持 **使用内置 Qt Widgets 节点库** 未勾选，选择与 `project` 同级的 `trust.json`。编辑器识别出原配工作区后会自动关联它，可选中节点并点击 **AI → 恢复审阅**。重开不会重新写入示例候选或覆盖你的修改。若已拒绝候选，可从欢迎页另建一份示例。

保留示例根目录中的 `.qtblueprint-offline-example.json`，它记录工程、工作区、构建和导出目录的身份。重开示例时，编辑器只填入能核实的原目录。旧版示例、复制的副本或被替换的目录可能留有空白项，请在 **输出设置** 中重新选择。离开示例时会清除关联路径。

若初次创建时中断，缺少审阅工作区，重新打开不会自动生成候选。可在欢迎页新建一份示例，原有文件会保留。只要当前工程或工作区属于离线示例，生成计划、在线生成和 AI 返工都会停用。将示例另存到普通空目录后，请为新工程准备独立的输出目录。

编辑器只接受 Blueprint Schema 2。打开旧工程会提示不支持，原文件保持不变。需要维护旧工程或使用 External Code 导入时，请保留 [P2D 版及其说明](https://github.com/Chronicle-IRAS/qt-blueprint-generator/blob/91951fc/doc/project-usage-guide.md)，在独立副本上操作。

## 2. 快捷键与界面

| 操作 | Windows 快捷键 |
| --- | --- |
| 新建、打开 | Ctrl+N、Ctrl+O |
| 保存、另存为 | Ctrl+S、Ctrl+Shift+S |
| 保存并检查蓝图 | F5 |
| 在蓝图中查找节点 | Ctrl+F |
| 查找框中跳到下一个、上一个匹配项 | Enter、Shift+Enter |
| 关闭查找栏 | 查找栏聚焦后按 Esc |
| 让所有节点适应视图 | 画布聚焦后按 Home |
| 撤销、重做 | Ctrl+Z、Ctrl+Y 或 Ctrl+Shift+Z |
| 删除选中的节点或普通边 | 画布聚焦后按 Delete |

可从语言菜单切换简体中文和英文，在视图菜单切换主题或显示构建与导出面板。工程打开期间请等待加载完成。保存或创建期间不能启动构建和导出。

## 3. 环境准备

推荐环境：

- Windows 10 或 Windows 11
- Qt 6.9.3 MinGW 64-bit，安装 Widgets、Network、Test 和 LinguistTools
- MinGW 13.1
- CMake 3.22 或更高版本
- Ninja
- Node.js 24.x（至少 24.18.1）和 npm 11.x（至少 11.16.0），加入 PATH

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
npm --prefix tools/schema-contracts ci --include=dev
npm --prefix tools/schema-contracts run typecheck
npm --prefix tools/schema-contracts test
cmake -S . -B $buildRoot -G Ninja `
  -DBUILD_TESTING=ON `
  -DCMAKE_PREFIX_PATH="$qtRoot"

cmake --build $buildRoot
ctest --test-dir $buildRoot -C Debug --output-on-failure
& (Join-Path $buildRoot 'BlueprintEditor.exe')
```

正常情况下会运行全部已注册的 CTest。测试使用 Fake AI 或离线网络替身，不读取真实 API 密钥，也不会产生模型费用。人工真实集成程序从不注册为 CTest。

正式编辑器和测试都需要 Reader。若提示 `Blueprint Reader unavailable`，先用 `node -v` 核对版本，重新执行上面的 npm 安装及 CMake 配置、构建命令。若切换了 Node 安装路径，在配置命令中加上 `-U BLUEPRINT_NODE_EXECUTABLE`。运行时请保留可执行文件旁的 `v2-reader` 目录，并确保 PATH 中能找到 Node。

仅构建 C++ 库时，可使用独立构建目录跳过 Reader。该模式不提供编辑器或回归测试。

```powershell
cmake -S . -B build-core -G Ninja -DCMAKE_PREFIX_PATH="$qtRoot" -DBUILD_BLUEPRINT_EDITOR=OFF -DBUILD_TESTING=OFF
cmake --build build-core --target BlueprintEditorCore
```

以后重新编译编辑器只需在已经设置好 `PATH` 的终端运行：

```powershell
cmake --build $buildRoot
& (Join-Path $buildRoot 'BlueprintEditor.exe')
```

### 4.1 在 Windows 上生成可直接启动的预览版

在已配置的构建目录上执行以下命令。构建会调用 Qt 的 `windeployqt`，复制编辑器、Qt 运行库和插件、Node 及 Reader，并用随附的 Node 验证 Reader 能读取目录。

```powershell
cmake --build $buildRoot --target stage_windows_editor
```

首次输出到 `$buildRoot/windows-preview`，已有预览版时会新建带时间戳的目录。按构建日志末尾的路径启动 `BlueprintEditor.exe`，请保留整个目录。预览版打开和编辑蓝图无需单独设置 Node 的 PATH。构建生成的应用仍需要本机安装 CMake、编译器、Qt 开发包和构建工具。使用本节开头配置好的 PowerShell 环境时，可先设置 `$env:CMAKE_GENERATOR = 'Ninja'` 和 `$env:CMAKE_PREFIX_PATH = $qtRoot`，再启动预览版。

## 5. 编辑蓝图

<a id="510-只读查看-blueprint-v2"></a>
<a id="510-打开-blueprint-v2"></a>

### 5.1 打开工程

按 Ctrl+O 选择包含 `blueprint.json` 的目录，也可直接粘贴这个文件的完整路径。如果找不到蓝图或声明文件，可以在原窗口中修改路径。打开工程默认不加载插件声明，请根据建图时使用的节点库选择。

| 工程来源 | 打开时的选择 |
| --- | --- |
| 用内置库新建的 Qt 工程 | 勾选 **使用内置 Qt Widgets 节点库**，每次重开都需明确选择 |
| 离线示例或使用外部声明的工程 | 保持复选框未勾选，从工程目录外选择原来的可信 JSON 文件 |
| 缺少可信声明 | 保持复选框未勾选，声明路径留空。仍可查看未知节点，其内部内容只读 |

不要把待打开的工程文件当作可信来源。节点位置、视口和缩放保存在当前用户的应用数据目录中，与蓝图语义分离。

在蓝图中按 Ctrl+F 或点击 **查找节点**，输入名称、节点 ID 或类型的一部分，画布会选中并居中显示匹配节点。用 Enter 和 Shift+Enter 循环查看结果。按 Esc 关闭查找栏，回到画布后按 Home 查看全图。

### 5.2 新建单 Unit 的 Qt 蓝图

1. 按 Ctrl+N，输入工程名称，中文名也可以。编辑器会建议工程 ID，手动指定后改名会保留该 ID。点击 **浏览…** 选择或新建一个空文件夹。
2. 保留默认的内置 Qt Widgets 节点库，确认目标为 `org.blueprint.qt/widgets`，点击 **创建**。编辑器已附带[节点声明](../examples/blueprint-v2-editor/trust.json)，无需下载文件或安装插件。示例锁仅用于本地演示，未验证外部插件包。要使用其他声明，可选择外部 JSON 文件并指定工程目录外的可信文件。选择无插件时没有可用目标，无法创建。
3. 从节点库加入 Start、Logic Module、UI Page 和 End。依次将前一个节点的控制输出拖到后一个节点左侧的输入。拖线时高亮推荐的输入端口。悬停可查看提示，松开后由 TypeScript 核心校验连接，校验失败时不会添加连线。按 Esc 取消拖线。
4. 把逻辑模块的 `message` 和 `count` 数据输出分别连到页面的同名输入。选中模块或页面，编辑名称与描述。
5. 按 F5 **保存并检查**。有蓝图内容修改时，编辑器先保存再编译蓝图。没有内容修改时会重新检查当前蓝图。缺少必要连线时可以继续编辑，生成前需要完整编译通过。
6. 检查通过后，按第 7 节 **准备输出目录…**，再按第 8 节设置 AI、打开[生成计划](#825-blueprint-v2-生成)并[审阅代码](#826-行级审阅与-ai-返工)。完成后按第 9 节构建、运行和导出，检查逻辑模块的输出是否显示在页面上。

删除节点前核对关联边，使用撤销和重做检查修改。撤销历史最多保留 64 个状态，缓存预算为 32 MiB。保存或另存成功会清空撤销历史。布局单独保存。

连线附近空间不足或画布缩小时，编辑器会收起线上的文字。将鼠标停在连线或虚线通道上可查看完整标识、起点和终点端口。虚线通道只提供说明，不能选中或删除。

**漏接数据线时**，保存后等待蓝图编译。如果提示输入尚未连接，点击 **定位输入端口** 即可移到对应节点。可编辑工程中，若控制流的上一个节点只有一个同名、同类型的匹配输出，可点 **连接端口** 补线。检查预览后按 Ctrl+S 保存，保存前可用 Ctrl+Z 撤销。

<a id="511-blueprint-v2-受限编辑与保存"></a>
<a id="511-blueprint-v2-属性编辑与保存"></a>

### 5.3 属性编辑与保存

可保存的 v2 工程必须位于已存在的独立目录，目录内只有 `blueprint.json`。使用外部声明时，请从目录外单独选择。生成工作区、导出工程、Schema 1 工程、链接或不安全路径不能作为保存目标。程序不会清理目录或覆盖其他工程。仓库示例旁有 README 和声明文件，因此可原地浏览，但编辑前请仅将其 `blueprint.json` 复制到另一个干净目录。复制不会迁移格式或安装插件。

属性表单可编辑工程名、可信 KnownNode 已声明的直接标量属性和静态端口显示名。UnknownNode 内部数据、插件锁、端口身份、Channel 和 driverBindings 保持只读。

选择节点后点击 **编辑属性…**。工程名、端口显示名和文本属性直接输入文字，例如 `温度`，无需加引号。数字可填 `12.5`，布尔值用复选框切换，选择空值时无需输入。可用下拉框切换属性类型，预览时会检查是否符合节点声明。表单不支持对象或数组。未知节点仍可保留在图中，允许写入的工程可以修改工程名称。

点击 **应用预览** 提交整批预览，再由 **Save / 保存** 或 **Ctrl+S** 显式写入。预览会更新节点文本、属性、端口和诊断，但不写磁盘；只有保存并重新读取复验成功后，才清除未保存标记并更新磁盘基线。非法属性或不允许的编辑被 TypeScript 拒绝，原文件与已接受的预览不会被部分修改。结构合法但存在其他语义错误的工程仍可保留式保存；这不授予生成能力。

标量修改只替换相应值，节点和边的增删只改动相关数组片段。未修改的未知字段、转义、键顺序与 opaque 数据保留原文。

发现磁盘被外部修改时，保存会报告冲突并保留草稿，不强制覆盖或自动重试。请先核对外部文件，再显式重新加载；重新加载会重新建立基线，不会自动合并两份修改。保存期间不能切换工程、关闭窗口或再次保存。若能确认请求尚未发出（例如 Node 未能启动），界面保留草稿，修复运行环境后可再次显式保存。若进程或通信在请求发出后失败，文件可能已经写入；界面会区分“未写入”和“提交状态未知/复验失败”，后者必须先重新读取检查，不会假称原文件一定没变或盲目回滚。

新建、打开和关闭窗口会检查未保存修改。Save 必须等待异步保存复验成功才继续切换，失败则保留当前工程；Discard 放弃当前草稿，Cancel 保持原状。

## 6. 另存与布局

另存为需要现有空目录。新路径会复制当前节点位置、视口中心和缩放，即使布局已经保存。若新路径已有布局，程序保留目标布局并提示未复制。蓝图已保存，布局仍标记为未保存，可另选空目录保留当前布局。

## 7. 工作区

点击工具栏的 **输出设置** 或 **视图 → 构建与导出** 可展开或收起底部面板，查看路径、CMake 选项和日志。检查蓝图不会自动展开面板。开始构建或导出时，面板会自动显示。

普通工程通过蓝图检查后，选择 **文件 → 准备输出目录…**，或点击 **构建与导出** 面板中工作区旁的同名按钮。在蓝图工程和已有工作区之外选择可写的父目录。编辑器每次都会新建一个 `QtBlueprint-output-XXXXXX` 文件夹，在其中创建以下三个目录并自动填入面板。

要准备另一套输出，请再次选择原来的父目录。编辑器会阻止在已有输出目录、当前指定的工作区、构建目录、导出目录及其子目录中嵌套创建。即使这三个路径是手动指定的独立目录，也会检查。选错目录时，原来的路径和文件都不会改变。

| 目录 | 用途 |
| --- | --- |
| `workspace` | 保存生成工程、候选代码和审阅记录 |
| `build` | 存放 CMake 构建结果和生成的应用 |
| `export` | 接收可独立构建的导出工程，导出前需保持为空 |

要继续上次的审阅，请通过 **视图 → 构建与导出** 打开面板，用 **浏览…** 选回原工作区根目录。也可分别指定三个目录，确保它们与蓝图目录相互独立。首次生成请从空工作区开始，切换前先处理未保存的内容。

准备目录不会安装或配置工具链。请按第 3 节设置 Qt、MinGW 和 Ninja 环境，展开 **CMake 选项** 设置 CMake 可执行文件和配置参数。例如，使用第 3 节的安装位置时，配置参数可填 `-G Ninja -DCMAKE_PREFIX_PATH=E:/Qt/6.9.3/mingw_64`，请按实际路径调整。

## 8. AI、审阅和交付

只做离线回归时无需密钥。测试连接、生成和返工都会向服务商发送请求，可能产生费用。提交前请检查蓝图、评论和候选代码中是否含有敏感信息。

### 8.1 GUI 设置与连接测试

从主窗口打开 `AI > AI Settings... / AI 设置...`。Provider 固定为 `openai-compatible`；默认端点为 `https://api.deepseek.com/chat/completions`，默认模型为 `deepseek-flash`。端点必须是没有用户名、密码、查询串或片段的 HTTPS URL。修改后可先点 `Test Connection / 测试连接`，再决定是否保存非敏感设置。

连接测试只验证当前端点、模型和凭据是否能够完成一个受限请求。成功不表示后续代码一定正确；失败可能来自网络、超时、认证、余额或计费、限流、端点、模型、响应格式或服务暂时不可用。界面不会显示原始服务商响应，也不会保存密钥。

真实模型密钥只从当前进程的 `BLUEPRINT_AI_API_KEY` 环境变量读取。在启动编辑器或人工工具的同一个 PowerShell 窗口中临时设置：

```powershell
$env:BLUEPRINT_AI_API_KEY = '<paste the key only in this terminal>'
```

不要把密钥写入 `.env`、PowerShell/CMD 启动脚本、CMake 参数、蓝图、生成工程、候选、测试夹具或其他项目文件。使用完毕后执行 `Remove-Item Env:BLUEPRINT_AI_API_KEY`，关闭终端也会清除该进程环境。密钥疑似泄露时，应立即在服务商控制台撤销并创建新密钥；不要只修改本地字符串。

<a id="825-blueprint-v2-生成"></a>

### 8.2 生成 Qt 应用

受支持的图是单 Unit 的 Start → 零个或多个 Logic Module → 可选的 UI Page → End。每个数据输入都要通过显式数据边连接到控制流上一个节点的同名、同类型输出。

如果只有 Start → End，准备好工作区后点击 **生成计划…**，确认创建本地工程即可构建，无需配置 AI。运行这个最小工程时，程序执行结束后会自动退出。

1. 若含逻辑模块或界面页，按 F5 保存并检查，按第 7 节选择工作区，完成 AI 设置。点击工具栏或 **AI** 菜单中的 **生成计划…**，核对模型、服务地址和工作区。
2. 勾选要生成的逻辑模块和页面。新模块默认勾选，拒绝过文件或取消过剩余候选的模块需要手动勾选才能重试。每个勾选项预计发送一次生成请求，返工会额外发送请求。确认数量和费用风险后，点击 **开始生成**。
3. 计划一次处理一个模块。检查候选代码，需要返工时按第 8.3 节先提交意见。**只有接受当前模块的全部文件并关闭审阅窗口，才会发送下一个模块的请求。** 拒绝文件或尚未全部接受就退出审阅，计划会停止。
4. 队列中还有其他模块时，可在审阅窗口点击 **停止后续生成**。当前窗口保持打开，已接受的文件和待审阅的候选都会保留。即使已接受当前模块的全部文件，只要尚未关闭窗口，也可以停止后续请求。**取消剩余候选** 则会拒绝当前模块尚未决定的文件并关闭审阅窗口。
5. 中途退出后，可重新打开 **生成计划…**，选中待审阅的模块，点击 **恢复审阅** 查看已有候选。恢复审阅不会重新请求生成。完成后重新打开计划，勾选剩余模块并启动。
6. 接受应用所需的全部模块后，按第 9 节构建、运行和导出。生成期间修改蓝图内容或切换工程会使当前候选失效。若保存后原工作区与新蓝图不匹配，请准备新工作区重新生成。

审阅期间若模型或服务地址发生变化，编辑器会停止队列并阻止本次返工请求。关闭审阅窗口，重新打开 **生成计划…** 核对新的模型和服务地址，再恢复审阅并手动重试。已提交的批注会保留。

只需生成一个模块时，也可以选中逻辑模块或页面，点击 **AI → 生成运行时模块**。离线示例请按第 1 节审阅随附的两份候选。生成和导出读取蓝图原文用于验证，正式文件写入发生在生成工作区与导出目录。画布布局可以独立调整和保存。

<a id="826-行级审阅与-ai-返工"></a>

### 8.3 行级审阅与 AI 返工

可在 Candidate Review 查看本次生成的文件。首次审阅可与当前文件比较，后续轮次可对照上一个候选版本。选择候选侧的代码行或连续行范围，为不同文件分别添加评论。提交前可编辑或删除评论。

开始输入后，草稿锚点固定在原候选版本、文件和行范围。切换视图不会移动锚点。关闭时会尝试保存草稿，保存失败时窗口会保留原文并显示错误，可重试或明确放弃。

1. 先保存或放弃输入框中未保存的评论，再点击 Submit Review，将这一轮的评论、文件、版本、摘要和相关代码上下文一起发给当前 AI Provider。
2. 新候选生成后重新审阅。旧版本和已提交的评论仍可查阅。候选或原文件的摘要变化时，旧锚点会显示为过期。
3. 可以继续评论并提交下一轮。审阅通过后逐项 Accept，需要丢弃的文件可 Reject。正式文件的写入仍经过候选校验和冲突保护。

会话保存在生成工作区。关闭窗口后，选择原工作区和节点即可恢复审阅。移动或备份工作区时，将候选目录、审阅数据和生成清单一起保留。

从 **AI → 恢复审阅** 直接打开旧会话时，查看、接受或拒绝候选均可在本地完成。提交批注或重试返工前，请核对显示的模型、服务主机和端口，勾选确认后再发送。确认只对当前审阅窗口有效。完整服务路径可在 **AI 设置** 中核对。

提交意见前不要先接受或拒绝部分文件。返工要求整批候选仍处于待处理状态。已有评论草稿时，需先处理评论才能决定文件去留。AI 返回的内容需要人工检查，特别是 CMake、依赖及可执行代码。

打开蓝图后，工作区源码浏览器只读。生成使用 Runtime 工作区。旧模块工作区无法就地转换，请为新蓝图指定独立空目录。

## 9. 构建、运行和独立导出

生成应用要求所有相关模块都包含契约中声明的 `createModule_HASH` 工厂函数。单个候选通过检查并不保证整个应用可以链接。遇到未定义符号时，请对照工作区中受保护的模块头文件检查函数签名及所有必需实现，避免修改公共契约来绕过错误。

接受所需模块的全部文件后，确认 **构建与导出** 面板中的目录和 CMake 参数，点击 **构建**。成功后点击工具栏的 **运行…**。程序会以当前用户的权限运行，请核对路径并确认信任代码后再启动。运行期间可点击 **停止**。应用输出、错误和退出状态显示在 **构建与导出** 面板的日志中。

**运行…** 只适用于本次在编辑器中成功构建的 `generated_app`。请使用 Ninja 等单配置生成器，并保留默认输出位置，即构建目录根部的 `generated_app.exe`。重开工程、更改构建路径或参数、替换可执行文件后，请重新构建。多配置构建或自定义输出路径请在终端按实际位置启动。

也可在终端直接构建并启动。以下命令沿用第 3 节的 Qt 和 MinGW 环境，请将路径改为面板中的实际目录。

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

Qt 的 `bin` 与构建所用 Qt 版本、编译器及架构必须匹配。带 UI Page 的应用（包括第 1 节的离线示例）会持续显示窗口，检查页面内容和交互后请手动关闭。纯逻辑链执行完成会直接退出，启动失败返回非零退出码。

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
