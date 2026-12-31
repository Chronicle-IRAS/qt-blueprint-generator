# 工作区文件访问

宿主用 [Workspace.open](../src/workspace/index.ts) 绑定用户授权的本地绝对目录。会话只持有这一个工作区。工具传入相对路径，使用 `/` 分隔。模型不能选择根目录，也不能批准写入。工程文本始终视为不可信数据，发给远端模型前还要经过[逐次审批](permissions.md)。

## 接口

| 操作 | 用途 |
| --- | --- |
| `Workspace.open(root, signal?)` | 检查根目录及其祖先，记录物理身份。文件系统根目录、UNC 和设备路径会被拒绝。 |
| `ws.assertRoot(signal?)` | 检查原授权目录是否仍是同一目录。重开会话时可比较 `ws.identity`。 |
| `ws.inventory(signal?)`、`ws.list(signal?)` | 分别返回按相对路径排序的元数据或路径。元数据含 `path`、`bytes`、`identity` 和 `modified`，不读取正文。 |
| `ws.read(path, signal?)` | 返回不可变的 `WorkspaceFile`，含上述字段、原文 `text` 和原始字节的 `sha256`。 |
| `ws.assertCurrent(file, signal?)` | 复核同一工作区实例签发的快照、祖先目录、文件身份、时间戳和内容摘要。 |
| `ws.assertEditable(file, signal?, kind?)` | 预览前核对快照和保护规则。预检成功仍需宿主审批。 |
| `ws.applyApproved(file, text, approved, signal?, kind?)` | 宿主经 ProposalStore 确认提案 ID 和前后摘要后调用。仅接受明确的 `true`，一次替换一个现有文件。默认 `source`，仅经 qbg 校验的蓝图提案使用 `blueprint`。 |

这些操作均返回 Promise，可传入 `AbortSignal`。审批后文件有变化时，必须重新读取、预览和审批。工作区身份变化时需重新授权。请保留原快照对象，复制或反序列化的对象无法用于写入。

## 访问限制

- 单文件上限为 256 KiB。仅读写无 BOM、无二进制控制字符的有效 UTF-8 文本，保留原有换行。一次枚举最多返回 2,000 个文件，检查 10,000 个目录项，路径至多 32 层、2,048 个字符。超出枚举预算会返回 `WORKSPACE_LIMIT`。
- [路径策略](../src/workspace/policy.ts)拒绝越界、设备别名、备用数据流、符号链接、Windows 联接或重解析点、多链接文件和特殊文件。枚举跳过不合规名称、链接和超大文件。读取时才检验正文的编码和敏感内容。
- 默认排除隐藏目录、凭据文件、私钥、敏感配置、候选稿和依赖目录。`.qbg-manifest.json` 是允许读取的隐藏清单。名称和正文会检查部分常见密钥特征。这类检测可能漏掉自定义格式或误判示例文字，发送前仍需检查内容范围。
- 通用补丁限于允许的源码和文本扩展名。契约、外部代码、清单、信任配置、入口、工作流控制器及测试脚手架等受保护。Qt 的 `protectedFiles` 和 qbg 的 `generated` 只能额外禁止编辑。蓝图专用写入要求目标目录只有 `blueprint.json`，并检查工作区内的上级目录，避免修改嵌套或生成的蓝图。即使缺少清单，`src/contracts/` 中同时存在 `blueprint.json` 和 `source-blueprint.json` 也会阻止写入。
- Qt 的 `generated-project/` 只有在授权范围内能读取有效的上级 `generation-manifest.json` 时才允许编辑。仅授权该子树、清单缺失或[清单结构与引用检查](../src/workspace/manifest.ts)失败时保留只读。可将工程工作区本身作为授权范围。qbg 默认输出目录 `generated/` 和普通源码目录沿用各自的保护规则。

## 依赖与已知边界

使用 Node.js 24 内置文件 API。Windows 还依赖系统 Windows PowerShell，通过固定的隐藏进程批量读取文件属性，路径以 JSON 经标准输入传入。检查器不加载用户配置，也不执行工程命令。空闲 200 毫秒后自动退出，无法确认安全的路径会被排除或拒绝。

写入时在同目录独占创建暂存文件，核验内容和身份后再次比对原文件，再同步替换。若返回 `WRITE_UNVERIFIED` 或 `CLEANUP_UNSAFE`，请先检查工作区，避免直接重试。与 qbg 相同，Node 的路径接口无法把最后一次检查与替换合成跨进程的原子条件写入。请勿允许不受信任的进程同时改名或替换工程目录。枚举反映扫描期间观察到的状态，实际审批始终重新核对文件。
