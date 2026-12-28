# 用 qbg 开发和交付节点插件

这里用 `org.example.demo` 演示如何创建一个节点、验证输入输出和属性约束、交付离线包，再让一个独立的本地测试目录识别它。整个流程只需要 Node.js、qbg 和用于解包的 `tar`。无需打开 Qt 编辑器、配置模型或运行插件代码。

示例节点声明了 `Input` 和 `Output` 两个数据端口。它描述了插件接口，未实现运行时的数据回传。创建、验证和打包都不会安装插件、变更全局配置或自动授信。

## 准备工作目录

按 [qbg 安装说明](qbg.md#安装与快速验证) 构建工具。在仓库根目录运行以下命令，可以先检查[随仓库提供的完整示例](../examples/qbg-plugin-demo/)。若没有运行 `npm link`，这两行中的 `qbg` 可替换为 `node tools/schema-contracts/dist/qbg-cli.js`。PowerShell 若限制运行脚本，可改用 `qbg.cmd`。

```sh
qbg plugins validate examples/qbg-plugin-demo --json
qbg plugins test examples/qbg-plugin-demo --json
```

接下来在仓库旁新建独立目录，保留变量 `repo` 供最后的核验步骤使用。任选一种终端，后续步骤都在同一个终端中执行。若没有运行 `npm link`，请把下文的 `qbg` 换成 `node "$repo/tools/schema-contracts/dist/qbg-cli.js"`。

**Windows PowerShell**

```powershell
$repo = (Get-Location).Path
$work = New-Item -ItemType Directory -Path "../插件 演示" -ErrorAction Stop
Set-Location -LiteralPath $work.FullName
```

**POSIX shell**

```sh
repo="$PWD"
mkdir "../插件 演示" && cd "../插件 演示"
```

## 创建插件

以下两种方式任选其一。请选择尚不存在的目录或已有空目录，父目录须已存在。实际写入需要支持硬链接的本地文件系统，例如 NTFS。预览只检查路径、文件和冲突，不会尝试创建硬链接。请避免 `..`、符号链接、目录联接和已有文件冲突。

### 使用交互向导

直接在终端运行 `qbg plugins create`。按提示依次输入 `demo`、`org.example.demo`、`Demo`、`1.0.0`、`node`。也可在命令中预填部分参数，向导只询问缺失的字段。按 Enter 接受可选字段的默认值。名称、ID、版本或类型填错时，向导会说明原因，只需重填当前项。按 Ctrl+C 可取消。

### 让 Coding Agent 无交互创建

```sh
qbg plugins create demo --id org.example.demo --name Demo --version 1.0.0 --type node --non-interactive --dry-run --json
qbg plugins create demo --id org.example.demo --name Demo --version 1.0.0 --type node --non-interactive --json
```

先检查预览中的 `data.directory`、`data.files` 和 `data.dryRun`，确认后再运行第二行。带 `--json`、`--non-interactive` 或输入输出未连接交互终端时，须提供目录和 `--id`，缺参会立即返回。名称默认使用插件 ID，版本默认为 `1.0.0`，当前模板只支持 `node`。

插件 ID 以点分段，每段以 ASCII 字母或数字开头，后面可使用 ASCII 字母、数字、下划线和连字符。名称是单行显示文本。版本使用语义化版本号。

## 检查声明与测试样例

`demo/` 中有三个 UTF-8 文件。编辑时请保持无 BOM 编码。

| 文件 | 修改时需要一起核对的内容 |
| --- | --- |
| `plugin.json` | 单个 [PluginDescriptor](../schemas/plugin-descriptor-v1.schema.json)。`manifest` 声明 ID、版本、能力和依赖。`nodeDefinitions` 定义节点属性和端口。`types`、`targets` 定义可用类型和目标 |
| `tests.json` | `cases` 中的每项按 `typeId` 和 `nodeDefinitionVersion` 查找节点，再比较端口和校验属性 |
| `README.md` | 随包交付的用途、接口和使用说明 |

```sh
qbg plugins doctor demo --json
qbg plugins validate demo --json
qbg plugins test demo --json
```

- `doctor` 只读检查工具版本、目录、契约、依赖和信任配置。先看 `data.checks` 和 `data.nextSteps`。`checks.trust` 通过表示可以读取并注册所选信任配置。插件本身的授权状态见 `data.trusted`。新插件通常为 `false`，已授权为 `true`，未能完成核对时为 `null`。
- `validate` 检查声明结构、ID 冲突、类型引用和依赖版本。记录 `data.sha256`，它对应 `plugin.json` 的原始字节，换行变化也会改变摘要。
- `test` 使用隔离的声明注册表检查样例。示例的 `label` 要求非空字符串，`"Hello"` 应通过，`42` 应被拒绝。预期结果为 `data.passed = 2`，其中 `data.expectedFailures = 1`。至少保留一个正例，所有正例都要带完整端口列表。`expect: "fail"` 只针对属性校验，错误的节点或端口仍会导致测试失败。

样例中的每个端口都要填写 `id`、`name`、`direction`、`kind` 和 `typeId`。如需检查连接数，还可填写 `minConnections` 或 `maxConnections`。将说明文字等其他字段留在 `plugin.json` 中。

**Agent 的判断顺序**　逐条执行命令，分别读取进程退出码和标准输出中的单个 JSON 对象。只有退出码为零且 `ok` 为真才继续。保留标准错误用于排错。需要依赖其他插件时，给 `doctor`、`validate`、`test` 和 `pack` 传入同一份经核验的 `--trust FILE`，其中须有依赖方要求的准确版本。

可以把下面的任务交给 Agent，在独立的空工作目录里复验整个流程。

> 用 `qbg plugins` 在 `demo` 中创建 ID 为 `org.example.demo`、名称为 `Demo` 的 `1.0.0` 节点插件。所有命令使用 `--json`，创建时加 `--non-interactive`，创建和打包均先用 `--dry-run` 检查写入位置。依次运行 `doctor`、`validate`、`test`，确认两个样例通过且包含一个预期失败，再打包到 `dist`。遇到失败立即停下，报告退出码和诊断。成功时分别报告声明摘要、压缩包路径和压缩包摘要，保留 `trusted: false`，等我审阅。

## 生成离线包

```sh
qbg plugins pack demo --out dist --dry-run --json
qbg plugins pack demo --out dist --json
```

先核对 `data.archive`、`data.files` 和 `data.dryRun`。第二行在 `dist` 生成 `qbg-org.example.demo-1.0.0.tar.gz`。其他插件以返回的路径为准。打包会重新检查声明和样例，只收集上述三个文件和新生成的 `package-manifest.json`。清单记录插件 ID、版本、依赖，以及三个文件各自的路径、字节数和 SHA-256。请在交付前审阅三个文件，移除其中的密钥或其他敏感内容。

**分开记录两个摘要。** `pack` 的 `data.sha256` 用于核对整个压缩包，`validate` 的 `data.sha256` 用于核对插件声明。传给他人时请通过独立可信渠道提供这两个值和已审阅的原件。包内清单本身无法证明发布者身份。

## 解包并复验

本例使用刚生成的本地包，并保留已审阅的 `demo` 目录。接收外部包时，先核实来源并比对独立取得的压缩包摘要。用 `tar -tvzf` 检查列表，应只有四个根目录下的普通文件。遇到摘要不一致、额外路径或链接时停止。

**Windows PowerShell**

```powershell
$archive = "dist/qbg-org.example.demo-1.0.0.tar.gz"
Get-FileHash -LiteralPath $archive -Algorithm SHA256
tar -tvzf "$archive"
```

检查通过后再解包。

```powershell
if (New-Item -ItemType Directory -Path unpacked -ErrorAction Stop) {
    tar -xzf "$archive" -C unpacked
}
```

**POSIX shell**

```sh
archive="dist/qbg-org.example.demo-1.0.0.tar.gz"
sha256sum "$archive"
tar -tvzf "$archive"
```

macOS 可将 `sha256sum` 换成 `shasum -a 256`。检查通过后再解包。

```sh
mkdir unpacked && tar -xzf "$archive" -C unpacked
```

两种终端均可继续执行以下命令。核对 `validate` 返回的声明摘要与原件相同，并确认测试结果一致。

```sh
qbg plugins validate unpacked --json
qbg plugins test unpacked --json
```

## 显式配置本地测试信任

只有在确认原件来源、审阅过原件且完成上述比对后，才继续此步骤。使用仓库中的[示例核验脚本](../examples/qbg-plugin-verify.mjs)。它专用于无外部依赖的 `org.example.demo` 版本 `1.0.0`。第一个参数必须是独立保留的原件，切勿用同一压缩包的第二份解包结果代替。

```sh
node "$repo/examples/qbg-plugin-verify.mjs" demo unpacked demo-trust.json
```

脚本从固定文件名读取内容，逐字节比对原件与解包结果，并核对清单的长度及摘要。成功后在两个目录之外新建 `demo-trust.json`，已有文件不会被覆盖。其 `descriptors` 数组保存已审阅的声明，`trustedLocks` 数组保存独立核对过的 `pluginId`、`package`、`version`、`pluginApiVersion` 与声明原文的 `sha256`。

```sh
qbg plugins validate unpacked --trust demo-trust.json --json
qbg plugins list --trust demo-trust.json --json
qbg plugins describe org.example.demo --trust demo-trust.json --json
```

确认验证结果为 `data.trusted = true`，在 `data.plugins` 中找到 `org.example.demo`，并在 `data.nodeDefinitions` 中找到 `org.example.demo/echo`。该节点的两个静态端口都使用类型 `org.example.demo/text`。

| 端口 ID | 名称 | 方向 | 种类 |
| --- | --- | --- | --- |
| `in` | `Input` | `in` | `data` |
| `out` | `Output` | `out` | `data` |

`--trust` 只为本次命令选择声明集合。省略它会恢复使用内置目录。修改声明后，请重新审阅、校验、测试和打包，再建立新的测试信任文件。

## 常见问题

| 现象 | 下一步 |
| --- | --- |
| 创建时直接报缺参 | 自动化调用同时给出目录和 `--id`。希望使用向导时不要重定向输入输出，去掉 `--json` 和 `--non-interactive` |
| 校验失败 | 查看 `diagnostics` 的文件、`path` 和 `hint`。检查命名空间、类型和目标是否双向对应，依赖版本是否完全匹配 |
| 反例失败或端口不匹配 | 检查 `tests.json` 的节点版本、端口 ID、名称、方向及类型。属性反例必须确实违反属性契约 |
| 写入冲突 | 保留现有内容，改用空目录或新的输出位置。若提示中断恢复，先核对暂存文件再重试 |
| `PLUGIN_CHECK_LIMIT` | 外部声明和样例由独立工作线程检查，单次限时 30 秒。简化属性规则、缩小样例后重试 |
| `DESCRIPTOR_LOCK_MISMATCH` | 对比独立保存的 `plugin.json` 原件和当前文件，检查换行及编码变化。确认来源前保留已有的锁 |
| 已通过测试却无法 `describe` | 检查传给 `list` 和 `describe` 的 `--trust` 是否相同，是否包含当前版本与原始声明摘要 |

详细退出码和 JSON 结构见 [qbg 命令说明](qbg.md#json-输出与退出码)。
