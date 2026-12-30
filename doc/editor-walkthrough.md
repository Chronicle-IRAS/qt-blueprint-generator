# 蓝图编辑器操作图解

以下截图来自 Windows 上实际运行的 Qt 6.9.3 编辑器。画布使用[四节点示例](../tests/fixtures/p2b-qt-generation/blueprint.json)和[内置节点库](../examples/blueprint-v2-editor/trust.json)。示例使用内置库的插件锁。生成请求由本地测试客户端返回[示例候选代码](../tests/fixtures/p2b-qt-generation/candidates)，未连接外部 AI 服务。示例工程通过 CMake 和 Ninja 构建，实际启动后再停止。

这些截图记录了早期界面。当前版本请看[首页、工作台与审阅实图](p2g.md)和[使用指南](project-usage-guide.md)。

## 1. 启动欢迎页

图中版本在打开工程前收起编辑工具和属性栏，保留离线示例、新建和打开三个入口。还可以拖入本地工程目录或 `blueprint.json`，在打开窗口选择节点库并确认。

![启动欢迎页](screenshots/editor/01-welcome.png)

## 2. 新建工程窗口

选择内置 Qt Widgets 节点库后，可先检查目标和可用节点，再创建工程。

![新建工程窗口](screenshots/editor/02-new-project.png)

## 3. 完整蓝图画布

这里将四个节点从左到右排好并保存布局。Compute 除了连接控制流，还把 `message` 和 `count` 传给 Result。使用默认的双行布局时，横向回连的线会在行间分开显示。

![完整蓝图画布](screenshots/editor/03-canvas.png)

## 4. 属性编辑窗口

选中 Compute 后点击 **编辑属性…**，即可修改描述、名称和端口显示名称。应用预览后仍需保存。

![属性编辑窗口](screenshots/editor/04-properties.png)

## 5. 生成计划窗口

勾选 Compute 和 Result 后，计划显示两次预计请求。开始前可核对服务地址、模型和工作区。

![生成计划窗口](screenshots/editor/05-generation-plan.png)

## 6. 候选审阅与停止后续生成

右下角的 **停止后续生成** 会跳过后面的模块，保留当前审阅和已接受的文件。相邻的 **取消剩余候选** 会拒绝当前模块尚未处理的候选。新版在没有旧代码时会收起空白栏，长行可横向滚动查看。

![候选审阅与停止后续生成](screenshots/editor/06-review.png)

## 7. 构建与导出成功

日志显示 `generated_app.exe` 已链接，构建退出码为 0。点击工具栏的 **运行…**，核对路径和代码后再确认启动。

![构建与导出成功](screenshots/editor/07-built.png)

## 8. 示例运行期间的编辑器

应用启动后，工具栏显示 **停止**。下方日志给出了本次启动的程序路径。

![示例运行期间的编辑器](screenshots/editor/08-running.png)

[返回使用指南](project-usage-guide.md)
