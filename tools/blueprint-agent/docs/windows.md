# Windows x64 独立运行包

## 使用运行包

将完整运行包放到受信任的位置，工程目录和私有会话目录都放在包外。从解压目录打开 PowerShell。运行包自带 `node.exe`，用户无需安装 Node.js、npm、Qt 或 qbg。工作区会调用 Windows 自带的 Windows PowerShell 检查重解析点。

```powershell
$runtime = (Resolve-Path .\node.exe).Path
$cli = (Resolve-Path .\dist\cli.js).Path
$workspace = (Resolve-Path ..\counter).Path
$sessions = Join-Path $env:LOCALAPPDATA 'BlueprintAgent\sessions'
& $runtime $cli --help
& $runtime $cli inspect --workspace $workspace
& $runtime $cli serve --workspace $workspace --sessions $sessions
```

将 `..\counter` 换为已授权的本地测试工程。示例不配置模型。`serve` 等待标准输入，每行接收一条 UTF-8 JSON-RPC 消息。可依次发送以下两行验证协议版本和正常退出。

```jsonl
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":1}}
{"jsonrpc":"2.0","id":2,"method":"shutdown"}
```

## 构建与打包

发布者使用干净检出、受信任的 Windows x64 Node.js `>=24.18.1 <25` 和 npm `>=11.16.0 <12`。从 `tools/blueprint-agent` 执行以下命令。示例将许可目录和新输出目录放在仓库的同级目录。输出目录的父目录必须存在。打包器复制执行该脚本的 `process.execPath`，请先核实它的版本和来源。

```powershell
$licenses = (Resolve-Path ..\..\..\blueprint-licenses).Path
$out = Join-Path (Resolve-Path ..\..\..).Path 'blueprint-agent-win-x64'
node --version
npm ci --ignore-scripts
npm run build
node --test test/packaging.test.ts
npm run package:windows -- "$out" "$licenses"
```

安装阶段由 npm 按锁文件校验下载的归档。之后保持源码、编译目录及 `node_modules` 不变。打包器离线核对包路径、名称、版本、许可证和 Pi 模型目录摘要，无法仅凭 npm 的归档摘要判断解包后每个 JS 文件是否被改动。不要在混有用户文件、密钥或未受信任内容的目录构建。运行包包含以下内容。

- `node.exe`、最小 ESM `package.json`、`dist` 中与当前源码对应的 JS，以及 `vendor/qbg` 的运行模块、蓝图模式和内置信任数据。
- 锁文件中生产包的 JS、包描述和所需 JSON 数据。排除开发包、类型声明、源码映射、独立安装的其他包、测试和本地配置。当前依赖不需要原生扩展，未打包可选 Kerberos 对等依赖。
- 项目 `LICENSE`、第三方 `THIRD-PARTY-NOTICES.txt`，以及列出依赖版本、许可证、相对路径和文件 SHA-256 的 `manifest.json`。清单不包含自己的摘要。发布时保留两份许可文件及源文件内的归属声明。

## 从运行包复验计数器

在本仓库的 `tools/blueprint-agent` 目录中，使用运行包附带的 Node.js 执行场景测试。这个命令只需要测试文件、同目录下的示例和已打好的运行包，无需在源码目录运行 `npm ci`。

```powershell
& (Join-Path $out 'node.exe') test/scenarios.test.ts --packaged
```

`--packaged` 只由这个测试入口识别。它启动当前 `node.exe` 旁边的 `dist/cli.js`，子进程不继承模型凭据和系统工具搜索路径。测试在临时目录操作示例副本，使用本机回环替身，仅自动批准该测试用例的发送和提案。不要将测试脚本用作真实模型的审批客户端。验证范围见[计数器场景 A–F](scenarios.md)。

## 补充许可

把以下上游文件的原始字节放入 `blueprint-licenses`，保持行尾不变。可用 `Get-FileHash -Algorithm SHA256` 核对下表。更换运行时或依赖版本时重新核对相应许可及摘要。

| 文件 | 来源 | SHA-256 |
| --- | --- | --- |
| `node.txt` | [Node.js 24.18.1 完整许可及内嵌第三方声明](https://github.com/nodejs/node/blob/v24.18.1/LICENSE) | `148eacf7863ef4329224a29398623077200a27194aa075569faf4a0a85566ca5` |
| `pi.txt` | [Pi 1.12.0 四个库的 MIT 许可](https://github.com/earendil-works/pi/blob/v1.12.0/LICENSE) | `4780a6e9d4b2213784027092b8f305d49059728495fab1ddb93f3c6fb8b283c7` |
| `proxy.txt` | [proxy-agent-negotiate 1.1.0 的 MIT 许可](https://github.com/TooTallNate/proxy-agents/blob/7ac4cb8843d72f1a3228dfbb063787cf7457ef38/packages/negotiate/LICENSE) | `626a58132caeca2cf0e9352eafbf5d3be47434fe86e2c3eb469d9780899b5052` |

[许可汇总脚本](../scripts/notices.mjs)保留 npm 包附带的许可、版权和内嵌代码声明。`data-uri-to-buffer` 的 MIT 声明来自其 README。`@aws-sdk/credential-provider-http`、`@aws-sdk/credential-provider-login` 和 `@aws-sdk/nested-clients` 使用同一上游 `@aws-sdk/core` 附带的 Apache-2.0 文本及 AWS 版权声明。当前生产包的许可证标识为 MIT、Apache-2.0、BSD-3-Clause 和 0BSD。升级依赖时应复核新增代码及随包声明。

## 验收记录

打包器在临时目录中以空 `PATH`、独立用户目录和无凭据的环境执行两次独立启动，禁用全局模块搜索和原生扩展。`helpMs` 从创建进程计至帮助命令退出，`initializeShutdownMs` 包含服务启动、协议握手和正常退出。两项均校验成功才发布到指定目录。若 Windows 暂时占用目录，发布操作会在约 3 秒内有限重试。发现暂存目录被替换或目标已存在时立即中止，不覆盖该目录。时间包含进程启动和退出开销，不代表模型推理耗时。

在 Windows 交互终端中，`prompt` 退出前先暂停读取，给事件循环一次处理暂停的机会，再关闭 readline。手工验收时，从[终端对话](cli.md)启动一次性测试会话，输入 `/exit` 并按一次回车，检查能否直接回到 PowerShell。另两次分别在输入任务时和等待发送审批时按 Ctrl+C，确认程序退出。无需批准任何外发请求。

标准输出的 JSON 还记录了文件总数、含清单的未压缩字节数、依赖实例数和按包名与版本去重的数量。当前锁文件对应 **88 个运行时依赖实例，87 个不同的包名和版本组合**。重复构建时使用全新输出目录，对比 `manifestSha256`。计时数据保留在标准输出，避免影响清单。

一次 Windows x64 离线打包实测使用 Node.js 24.18.1，所带 `node.exe` 的 SHA-256 为 `ac51903c4c111815d52280b1fdcc8da067cbb37e2fe1a765097b85c3292c8582`。输出含 3,658 个文件，共 120,119,936 字节（114.56 MiB）。空 `PATH` 下帮助命令耗时 3,359 毫秒，初始化到关闭耗时 435 毫秒。逐文件复核清单摘要和长度均一致，未发现清单外文件。这是单次测量，机器负载和文件缓存会影响耗时。
