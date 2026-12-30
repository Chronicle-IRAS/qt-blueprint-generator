# 离线验收计数器场景

在 `tools/blueprint-agent` 中使用 Node.js 24.18.1 或更高的 24.x 版本。按包内锁文件安装依赖后运行以下命令。

```sh
node scripts/build-qbg.mjs
node --test test/scenarios-counter.test.ts test/scenarios.test.ts
```

在 PowerShell 中还可以单独检查样例索引。输出的 `fileCount` 应为 3，`blueprints` 应列出一份蓝图，`modules` 应包含 `logic` 和 `page`。

```powershell
$fixture = (Resolve-Path -LiteralPath test/fixtures/counter).Path
node src/cli.ts inspect --workspace $fixture
```

测试无需密钥、Qt 或外部模型。第一项[直接检查蓝图和源码](../test/scenarios-counter.test.ts)。其余两项通过[场景测试](../test/scenarios.test.ts)在临时目录中复制样例，将会话保存在工作区外，再通过标准输入输出连接独立的 `serve` 进程。结束时删除临时副本。

唯一替身是监听 `127.0.0.1` 随机端口的 OpenAI 兼容服务。它按预定顺序发出流式工具调用，用收到的工具结果继续作答。Pi、[协议](protocol.md)、工具、[审批](permissions.md)、差异计算、落盘和会话恢复均走正式代码。**未调用真实服务商，模型能否自行规划同样的步骤仍需单独评估。**

## 从文件核对结果

[蓝图](../test/fixtures/counter/blueprint/blueprint.json)由 qbg 的计数器建议生成，控制流为 `start → logic → page → end`。[逻辑模块](../test/fixtures/counter/src/modules/logic/implementation/logic.cpp)输出初值 8 和按钮文字，[页面模块](../test/fixtures/counter/src/modules/page/implementation/page.cpp)在点击时加 20。样例只保留蓝图和两个手写实现。若要运行 Qt，可用 [qbg](../../../doc/qbg.md) 在新目录生成脚手架，再将两个实现复制到对应路径。原版点击一次应从 8 变为 28。应用 B、C 后应从 8 变为 43，重置回 8。Node.js 测试只核对文件和协议，不编译 Qt。

| 场景 | 可核对的结果 |
| --- | --- |
| A 分析工程 | 从蓝图取得两个节点 ID，按 ID 读取源码，解析初值、步长和点击处理。 |
| B 步长改为 35 | 比较源码摘要和真实差异。预览后文件保持原样，宿主批准后只有目标行改变。 |
| C 增加重置按钮 | 再读已修改的页面，追加恢复初值的点击处理，保留步长 35。 |
| D 保护手改 | 预览前加入随机手写标记，预览后再改一次。旧提案返回 `STALE_FILE`。重新读取并批准新提案，两次手改都保留。 |
| E 重启恢复 | 关闭子进程，在磁盘把步长改成 41。新进程恢复同一会话，验证历史和 `workspaceChanged`，再读取文件核实步长和摘要。 |
| F 异常与安全 | 取消、拒批、断线、超时及恢复、重复调用、请求预算、Token 不足时在审批与发送前停止、缺失文件、非法参数和畸形响应。项目笔记诱导越权时，未注册写工具、越界路径和敏感文件均遭拒绝。逐次检查请求中没有受限文件的随机标记。 |

每次模型请求都需批准，回环地址也一样。写文件另用 `proposal.apply`，绑定提案 ID、原始摘要和目标摘要。B 至 D 只批准修改页面实现，蓝图中的原始需求仍写着步长 20。因此 C 和 E 都需要重新检查当前源码。
