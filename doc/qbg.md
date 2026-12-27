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
qbg plugins list --json
qbg plugins describe org.blueprint.qt --json
```

无需全局链接也能使用。在仓库根目录，把下文的 `qbg` 换成 `node tools/schema-contracts/dist/qbg-cli.js`。在其他目录使用脚本的绝对路径。若 PowerShell 禁止运行 npm 生成的脚本，可使用 `npm.cmd` 和 `qbg.cmd`。开发时修改源码、Schema 或内置目录后，需要重新构建。运行 `npm run typecheck` 和 `npm test` 可在 `tools/schema-contracts` 复验。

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
