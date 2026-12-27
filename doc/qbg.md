# 用 qbg 操作 Blueprint v2

`qbg` 在本地 Node.js 进程内读取蓝图、检查契约和定位错误。运行这些命令无需打开 Qt 编辑器，也不需要 API 密钥。

## 安装与快速验证

使用 Node.js 24.18.1 至 24.x 和 npm 11.16.0 至 11.x。在仓库根目录打开终端，执行以下命令。

```sh
cd tools/schema-contracts
npm ci
npm run build:qbg
npm link
cd ../..
qbg --help
qbg guide
qbg plugins list --json
qbg plugins describe org.blueprint.qt --json
```

无需全局链接也能使用。在仓库根目录，把下文的 `qbg` 换成 `node tools/schema-contracts/dist/qbg-cli.js`。在其他目录使用脚本的绝对路径。若 PowerShell 禁止运行 npm 生成的脚本，可使用 `npm.cmd` 和 `qbg.cmd`。开发时修改源码、Schema 或内置目录后，需要重新构建。运行 `npm run typecheck` 和 `npm test` 可在 `tools/schema-contracts` 复验。

运行 `qbg guide` 可查看初始化、提案、预览和生成步骤。脚本可执行 `qbg guide --json` 读取 `data.text`。需要在客户端中直接使用工具时，请参阅[通过 MCP 调用](#通过-mcp-调用)。

开发节点插件时，执行 `qbg plugins create` 启动向导，或用 `qbg plugins --help` 查看无交互参数。参照[节点插件开发指南](qbg-plugins.md)检查声明、运行样例、打包并核对解包结果。创建和打包都不会自动授信。

## 先了解工程，再判断能否生成

下面的示例从仓库根目录运行。第一次检查时，工具只使用内置节点库，可以查看未知节点和缺失的信任记录。确认示例声明的来源后，再显式传入 `--trust`。

```sh
qbg project inspect examples/blueprint-v2-readonly --json
qbg project inspect examples/blueprint-v2-readonly --trust examples/blueprint-v2-readonly/trusted-declarations.json --json
qbg topology examples/blueprint-v2-readonly/blueprint.json --trust examples/blueprint-v2-readonly/trusted-declarations.json --json
qbg validate examples/blueprint-v2-readonly/blueprint.json --trust examples/blueprint-v2-readonly/trusted-declarations.json --json
```

| 目的 | 命令 | 关注的结果 |
| --- | --- | --- |
| 识别工程 | `qbg project inspect DIR --json` | `data.file`、`sha256`、信任来源、插件锁、构建单元、节点和边 |
| 查找插件 | `qbg plugins list --json` | 可信的插件 ID、版本、目标和节点类型 |
| 查端口契约 | `qbg plugins describe ID --json` | 节点定义、静态端口方向和类型、属性约束及依赖 |
| 跟踪连接 | `qbg topology FILE --json` | 节点、端口、连接端点、跨单元通道和驱动绑定 |
| 检查可用性 | `qbg validate FILE --json` | `schemaValid`、`semanticValid`、错误定位和修复建议 |

`inspect` 按顺序查找 `DIR/blueprint.json`、`DIR/blueprint/blueprint.json` 和 `DIR/project/blueprint.json`。其余文件命令直接接收蓝图文件路径。输入使用无 BOM 的 UTF-8，单个文件最大 8 MiB。不要把密钥、服务配置或未经核实的项目声明当作信任文件。工具不会根据蓝图中的锁自行构造信任，也不会执行插件代码。

结构有效但缺少信任时，仍可用 `inspect` 和 `topology` 看清引用关系。判断语义是否通过请检查 `semanticValid`，或执行 `validate`。仓库的 `tests/fixtures/blueprint-v2/valid` 验证结构，部分夹具使用占位锁，不能凭文件所在目录推断其语义有效。

若插件 ID 或路径以连字符开头，请把所有选项放在分隔符 `--` 之前。例如查询名为 `-local` 的受信插件时，可用 `qbg plugins describe --trust catalog.json --json -- -local`。

大图按列表分页。`inspect` 每页各取 24 项，`topology` 取 16 项，`validate` 取 32 项。将返回的 `data.page.nextOffset` 传给同一命令的 `--offset N`，直到它为 `null`。原始 `sourceIndex` 不随分页变化。节点摘要的长名称会截短并标注 `nameTruncated`。用 `data.counts` 核对总量。

## JSON 输出与退出码

普通命令带 `--json` 时，标准输出只有一条可解析的 JSON。把标准错误单独保留。即使进程返回非零退出码，也要先解析标准输出以取得诊断。下面是一次缺参时的响应示意。

```json
{"ok":false,"command":"validate","exitCode":2,"data":null,"error":{"code":"USAGE","message":"Expected qbg validate <file>"},"diagnostics":[{"code":"USAGE","severity":"error","message":"Expected qbg validate <file>","path":""}]}
```

`data` 保存命令结果或失败时的预览。`diagnostics` 中的 `path` 是 JSON Pointer，空字符串代表整个输入。具体错误可附带 `hint`、节点 ID、端口 ID 或边 ID。未分页的响应最多返回 32 条诊断，截断时顶层 `diagnosticCount` 给出总数。

| 退出码 | 含义 | 建议操作 |
| --- | --- | --- |
| 0 | 命令成功 | 核对数据和诊断 |
| 1 | 内部错误 | 保留复现输入和版本，先核实磁盘状态 |
| 2 | 参数或操作格式错误 | 查阅 `qbg --help` |
| 3 | 文件读取、路径或信任声明错误 | 检查路径、文件和独立声明 |
| 4 | 编码、JSON 或 Schema 错误 | 先修复结构，重复的 JSON 键也会被拒绝 |
| 5 | 语义校验失败 | 核对锁、节点定义、端口、方向和连接 |
| 6 | 编辑冲突或写入保护 | 检查 `writeState` 后重新读取，先预览再决定是否提交 |
| 7 | 编译失败 | 检查构建单元、目标支持及生成限制 |

## 初始化与无损修改

### 从需求到第一次提交

在仓库旁新建一个空目录，进入该目录后执行以下命令。这里假设仓库名为 `qt-blueprint-generator`，已构建并链接 `qbg`。未执行 `npm link` 时，可在这个目录用 `node "../qt-blueprint-generator/tools/schema-contracts/dist/qbg-cli.js"` 替代命令中的 `qbg`。

```sh
qbg init stations --name "观测站" --json
qbg project inspect stations --json
```

`init` 接受空目录，或在已存在的父目录下新建工程。默认用目录名命名工程，`--target` 可指定受信插件提供的目标 ID。目录结构沿用桌面工程选择器。默认 Qt 0.2 节点库支持多步工作流。下面的观测站示例使用该版本。工程根目录的 `trust.json` 记录初始化时的插件声明和锁，蓝图的 `pluginLocks` 记录相应版本和摘要。请将操作文件放在 `blueprint/` 外，该子目录只存放 `blueprint.json`。

将下面的代码保存为 `draft.mjs`。第一次运行会把建议中的 `data.ops` 数组通过标准输入送给 `apply`，用 `data.sha256` 锁定建议所依据的蓝图。示例脚本将已预览的操作和原始摘要保存到 `plan.json`。第二次运行时复用同一份提案。

```js
import { spawnSync } from "node:child_process";
import { readFileSync, writeFileSync } from "node:fs";

const [bin, action] = process.argv.slice(2);
const write = action === "--write";
const file = "stations/blueprint/blueprint.json";
function qbg(args, input) {
  const p = spawnSync(process.execPath, [bin, ...args, "--json"], { input, encoding: "utf8" });
  if (p.error) throw p.error;
  if (p.status !== 0) throw new Error(p.stdout || p.stderr);
  return JSON.parse(p.stdout).data;
}

const { ops, sha256 } = write
  ? JSON.parse(readFileSync("plan.json", "utf8"))
  : qbg(["suggest", file, "--prompt", "读入观测站列表，去重，按海拔排序，显示结果"]);
const args = ["apply", file, "--ops", "-", "--expect-sha256", sha256];
if (!write) args.push("--dry-run");
const result = qbg(args, JSON.stringify(ops));
if (!write) writeFileSync("plan.json", JSON.stringify({ ops, sha256 }, null, 2), { flag: "wx" });
console.log(JSON.stringify(result, null, 2));
```

```sh
node draft.mjs ../qt-blueprint-generator/tools/schema-contracts/dist/qbg-cli.js
```

检查 `plan.json` 和预览结果。这个示例增加 6 个节点和 11 条连线。确认内容符合预期后再执行下列命令。最后一条只提出下一轮修改，预期仅调整排序节点的说明。

```sh
node draft.mjs ../qt-blueprint-generator/tools/schema-contracts/dist/qbg-cli.js --write
qbg validate stations/blueprint/blueprint.json --json
qbg suggest stations/blueprint/blueprint.json --mode modify --prompt "把排序改成按名称降序" --json
```

`suggest` 在本机为语义有效、只有一个生成单元的 Qt Widgets 工程生成提案，返回 `ops`、`changes` 和受影响的节点及连线 ID。它不会写盘或请求付费模型。提示词须非空，最多 4096 个 UTF-16 代码单元。收到澄清提示时补充需求再试。

- `--mode draft` 用于空画布，默认在没有节点时选用。
- `--mode modify` 用于已有节点的局部修改，是非空画布的默认模式。
- `--mode connect` 用于补线。可用 `--prompt "input.items-out -> stage-1.items-in"` 指定两个已有端口，前提是该连接尚未建立。

### 批量操作

`qbg apply <file> --ops <path|-> [--dry-run] [--expect-sha256 HASH]` 接收 1 至 256 个操作组成的 JSON 数组。文件和标准输入均使用无 BOM 的 UTF-8，操作数组不超过 8 MiB。可直接把 `[{"kind":"project-name","value":"站点列表"}]` 存成 `ops.json` 并传入 `--ops ops.json`。示例脚本中的 `plan.json` 还包含摘要，使用其中的 `ops` 数组即可。

每个操作都需要 `kind`。下表中 `?` 表示字段可省略。使用唯一 ID 定位目标，操作按数组顺序解析，后续操作可以引用本批新建的节点。连续的标量操作不能重复改写同一字段。

| `kind` | 其他字段 | 约束 |
| --- | --- | --- |
| `project-name` | `value` | 工程名字符串 |
| `add-node` | `nodeId`, `unitId`, `typeId`, `properties?` | 节点 ID 必须唯一。已有单元必须支持该受信类型。自动填入声明的静态端口和默认属性 |
| `node-property` | `nodeId`, `property`, `value` 或 `valueLiteral` | 只改已声明且已存在的直接标量属性。`valueLiteral` 是包含 JSON 标量的字符串，例如 `"\"新名称\""` |
| `remove-node` | `nodeId`, `edgeIds` | 列出当时全部关联边 ID，不能重复。无边时给 `[]`。通道引用该节点或单元仍有驱动绑定时不能删除 |
| `port-name` | `nodeId`, `portId`, `value`, `portIndex?` | 修改静态端口显示名，保留端口 ID。给定索引时须与 ID 对应 |
| `add-port` | `nodeId`, `portId`, `name?` | 从受信节点声明恢复缺失的静态端口 |
| `update-port` | `nodeId`, `portId`, `name?` | 按声明修正现有端口契约，省略 `name` 会保留原名 |
| `remove-port` | `nodeId`, `portId` | 端口不能被边或通道引用，最终端口仍须满足节点声明 |
| `add-edge`、`update-edge` | `edgeId`, `from`, `to` | 两端均为 `{"nodeId":"…","portId":"…"}`。连接从输出到输入，类型及连接数要符合契约。更新时保留边 ID |
| `remove-edge` | `edgeId` | 删除唯一匹配的连线 |
| `remove-selection` | `items` | 非空数组，只接受 `remove-edge` 与 `remove-node`。每个子项和每个列出的关联边各计一项，整批最多 4096 项。展开后的删除操作也计入 256 个操作上限 |
| `add-driver-binding` | `binding` | 对象包含 `id`、`unitId`、`mode`、`interfaceContract` 和 `files`。`mode` 为 `Snapshot` 或 `Reference`，`files` 为含 `path` 与 `sha256` 的记录数组 |
| `update-driver-binding` | `bindingId`, `changes` | 在 `changes` 中指定要替换的 `unitId`、`mode`、`interfaceContract` 或 `files`，至少一项。只改记录，不访问驱动文件 |
| `remove-driver-binding` | `bindingId` | 删除绑定后不能留下悬空引用 |

`node-property` 和 `port-name` 还可用从 0 开始的 `sourceIndex` 代替 `nodeId`。提供两者时必须一致。操作对象的字段须符合上表，不能使用重复 JSON 键。无法安全往返的输入数字会被拒绝。蓝图中未修改的字段、原始转义、换行和不透明 JSON 值都会保留。

### 审阅与恢复

- 先用 `--dry-run` 查看 `data.diff`。其中 `projectName` 表示名称是否变化，`nodes`、`edges`、`ports`、`driverBindings` 分别列出 `added`、`modified` 和 `removed`。端口按节点 ID 与端口 ID 成对标识。
- 预览只在内存中编辑。实际提交前去掉 `--dry-run`，继续使用原始 `data.originalSha256` 作为 `--expect-sha256`。成功写入后，`data.writeState` 为 `verified`，`data.sha256` 应与预览的 `data.proposedSha256` 一致。无变化时可返回 `not-written`。
- 一批操作只提交一次。若候选蓝图仍有语义错误，只有纯 `project-name` 批次允许提交，并保留诊断。检查 `data.semanticValid` 再继续。
- 发生冲突时重新检查蓝图和提案。示例脚本拒绝覆盖旧的 `plan.json`，重新预览前请先另存该文件。若返回 `committed-unverified`，先检查实际文件、信任声明及 `retainedTempPath`（如有），核实写入结果后再决定如何恢复，避免重复提交。

### 在 P2E 桌面运行器中使用旧版节点

P2E 桌面运行器只支持原有 Qt 0.1 节点。需要这一兼容性时，请单独初始化工程，并在后续命令中显式传入同一份已核验的声明文件。新建的 `legacy` 工程与上面的 `stations` 相互独立。

```sh
qbg init legacy --trust "../qt-blueprint-generator/examples/blueprint-v2-editor/trust.json" --json
qbg plugins describe org.blueprint.qt --trust "../qt-blueprint-generator/examples/blueprint-v2-editor/trust.json" --json
qbg validate legacy/blueprint/blueprint.json --trust "../qt-blueprint-generator/examples/blueprint-v2-editor/trust.json" --json
```

## 编译与生成 Qt 工程

接着上面的观测站示例，先看变更清单。默认目录是 `stations/generated`。独立蓝图文件可通过 `-o` 指定新的输出目录。用 `--dry-run` 时，即使目标目录不存在也不会创建。

```sh
qbg compile stations/blueprint/blueprint.json --dry-run --json
qbg compile stations/blueprint/blueprint.json --json
```

编译器核对原始摘要和独立信任声明，检查 Schema 与语义，再将单个构建单元转换为 Qt Widgets 目标 IR。命令输出 `data.unitId`、`data.targetId`、`data.steps`、`data.hasUiPage` 和 `data.files`。结构和语义都正确的蓝图仍可能缺少可执行入口，或包含当前目标不支持的多个构建单元。这类编译失败返回 7。

`compile` 生成可构建的 C++17 骨架，包括 CMake 工程、目标 IR、类型、模块契约、入口和各模块的初始实现。生成时无需 Qt 或模型服务。业务规则需在 `src/modules/<nodeId>/implementation/` 中实现。例如观测站示例还需实现读取、去重、排序和显示。初始程序通过运行测试只说明模块能按类型接通。

每项生成计划包含相对路径 `path`、手写保护标志 `protected` 和动作 `action`。

| 动作 | 执行时发生什么 |
| --- | --- |
| `create` | 创建缺失的文件，含首次生成的手写实现 |
| `preserve` | 保留已有的手写实现，接口变更后由开发者对照新契约调整 |
| `unchanged` | 保持现有文件 |
| `update` | 只有与上次记录一致的自动生成文件才会更新 |
| `conflict` | 发现手工修改或来源不明，整次停止并返回 6 |

`.qbg-manifest.json` 保存自动生成文件摘要。保留该文件，避免把现有代码当作可覆盖的生成物。工具不会自动清理失去引用的文件。遇到冲突时，先输出到另一个空目录再比较。若出现 `OUTPUT_RECOVERY_REQUIRED`，保留 `.qbg-stage`，按 `data.recovery` 的路径核对原文件和暂存副本，恢复前先另行备份。

### 在本机编译并运行测试

安装 Qt 6 Widgets、匹配的 C++17 工具链、CMake 3.22 或更高版本和 Ninja。将 Qt 的 `bin` 加入当前进程的 PATH，把示例中的 `/path/to/Qt` 替换为对应的 Qt 安装目录。使用独立的构建目录。

```sh
cmake -S stations/generated -B stations/build -G Ninja -DCMAKE_PREFIX_PATH="/path/to/Qt"
cmake --build stations/build
ctest --test-dir stations/build --output-on-failure
```

程序目标名为 `generated_app`。内置 `blueprint_runtime` 测试以离屏模式启动程序。运行前先审查 C++ 源码，特别是上次保留的手写实现。

## 通过 MCP 调用

让本地客户端通过标准输入输出（stdio）启动 `qbg mcp --root <目录>`。客户端管理进程，无需启动 Qt、监听端口或添加 `--json`。

### 连接本地客户端

先把示例中的三条路径替换为本机的 Node 可执行文件、已构建的脚本和已有的工作目录。Windows 可用 `node -p "process.execPath"` 查找 `node.exe`。每个参数独占一个数组元素，路径中有空格也无需再加引号。若已有其他服务，保留它们并加入 `qbg` 项。

使用 **[Codex](https://learn.chatgpt.com/docs/extend/mcp?surface=cli)** 时，在 `~/.codex/config.toml` 中加入以下配置。

```toml
[mcp_servers.qbg]
command = "E:/Node/node.exe"
args = ["E:/qt-blueprint-generator/tools/schema-contracts/dist/qbg-cli.js", "mcp", "--root", "E:/Blueprints"]
```

**[Claude Code](https://code.claude.com/docs/en/mcp#project-scope)** 使用项目根目录的 `.mcp.json`，**[Cursor](https://cursor.com/guides/coding-agent-mcp)** 使用项目中的 `.cursor/mcp.json`。两者都可以使用以下 JSON。

```json
{
  "mcpServers": {
    "qbg": {
      "command": "E:/Node/node.exe",
      "args": ["E:/qt-blueprint-generator/tools/schema-contracts/dist/qbg-cli.js", "mcp", "--root", "E:/Blueprints"]
    }
  }
}
```

在客户端确认并启用服务。其他 stdio 客户端可复用相同的 `command` 和 `args`。连接后，`tools/list` 应返回下列八个工具。先用空参数对象 `{}` 调用 `plugins`，确认能列出内置插件。

`--root` 默认取进程的工作目录。建议只指定要操作的工程所在目录。工具的相对路径从这里解析，输入和输出都须在范围内，避免使用符号链接、目录联接或硬链接。若要使用经独立核验的插件声明，可在启动参数末尾追加 `"--trust", "E:/Catalog/trust.json"`。服务启动时读入该文件，更新后须重启服务。工具调用无法替换信任来源。

### 工具与写入确认

| 工具 | 必填参数 | 可选参数及结果 |
| --- | --- | --- |
| `inspect` | `dir` | `offset`，查看工程、锁、节点和摘要 `data.sha256` |
| `plugins` | 无 | 传 `pluginId` 查看节点、端口与类型契约 |
| `topology` | `file` | `offset`，查看连线和跨构建单元依赖 |
| `validate` | `file` | `offset`，检查结构与语义，定位错误 |
| `init` | `dir`、`confirm: true` | `name`、`target`，创建空白工程和信任文件 |
| `suggest` | `file`、`prompt` | `mode` 可取 `draft`、`connect` 或 `modify`，返回本地提案 |
| `apply` | `file`、`ops` | `expectedSha256`、`dryRun`，按序处理 1 至 256 项操作 |
| `compile` | `file` | `output`、`dryRun`，预览或生成 Qt 工程骨架 |

**通过 MCP 调用时，`apply` 和 `compile` 默认只预览。**

1. 用 `inspect` 查询工程。若 `data.page.nextOffset` 有值，将它作为下一次调用的 `offset`。用 `data.file` 作为后续工具的 `file`。
2. 把 `suggest` 的 `data.ops` 数组原样传给 `apply`，并把同一份提案的 `data.sha256` 传给 `expectedSha256`。核对 `data.diff` 后，保留这些参数并显式设 `dryRun: false` 才写入。
3. 调用 `validate` 后再用 `compile` 预览文件清单。查看 `data.files` 中受保护的路径后，用相同参数加 `dryRun: false` 生成。独立蓝图文件需指定 `output`。

工具结果可从 `result.structuredContent` 读取，`result.content[0].text` 也提供同一份 JSON。遇到 `result.isError: true`，先看 `error.code` 和 `diagnostics`。若摘要已过期，重新读取并预览，保留冲突现场。中断已开始的写入后，先检查磁盘状态再重试。

### 协议边界

服务仅支持本地 stdio。每行一条 UTF-8 JSON-RPC 消息，输入每条上限 8 MiB。启动失败时查看标准错误。无效的协议请求会返回 JSON-RPC `error`。

客户端可按 [MCP 版本协商规则](https://modelcontextprotocol.io/specification/2026-07-28/basic/versioning) 使用 `2026-07-28` 的逐请求元数据和 `server/discover`，也可通过 `initialize` 协商 `2025-11-25`、`2025-06-18`、`2025-03-26` 或 `2024-11-05`。仅 `2025-03-26` 允许在初始化后批量传入 JSON-RPC 请求。通常将多项修改放入一次 `apply` 的 `ops` 数组即可。
