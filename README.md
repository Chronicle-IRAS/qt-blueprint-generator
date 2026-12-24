# Qt Blueprint Generator

基于 Qt 桌面的可视化、AI 辅助软件开发平台。通过蓝图描述模块、接口和连接关系，将设计转化为可审查、可构建、可导出的 Qt 应用工程。

项目以蓝图为主数据源，由确定性生成器维护公共契约和工程骨架，AI 实现模块内部代码。工作区面向生成与人工评审，不以开发完整 IDE 为目标。

## 主要功能

- **蓝图编辑**：节点、端口和连线编辑，属性配置，撤销与重做。
- **工程持久化**：新建、打开、保存与另存为，恢复节点、连接、属性和画布布局。
- **AI 辅助生成**：支持 OpenAI-compatible 服务；候选代码经过人工审核、接受或拒绝后，再进入正式工程。
- **外部代码复用**：导入 C/C++ 文件，绑定接口契约，验证 SHA-256 完整性；外部代码保持黑盒保护。
- **源码工作区**：浏览和编辑普通源码，保护系统维护文件，处理未保存修改。
- **构建与导出**：使用真实 CMake 工具链构建，查看日志，导出可独立重新构建的工程。
- **桌面体验**：支持简体中文与英文、明暗主题和可调整的停靠面板。

## 生成流程

蓝图设计 → 校验 → 生成 Candidate → 人工 Review → Accept / Reject → Build → Export

AI 不会未经确认直接覆盖正式代码。公共契约、入口、构建配置等受保护内容由确定性系统维护；构建需要显式触发，生成失败不会自动覆盖或清空旧工程。

## 界面预览

以下截图来自旧版模块工程的演示，展示候选审核与构建导出的交互，不代表 Runtime v2 的运行结果。图片可点击查看原图。

### 候选代码审核

对照当前文件与候选代码，查看差异，并逐文件选择接受、编辑后接受或拒绝。

[![候选审核窗口：左侧为当前文件，右侧为候选代码，底部提供接受、拒绝与草稿操作](doc/screenshots/candidate-review.png)](doc/screenshots/candidate-review.png)

### 构建与导出

在独立工作区中显式触发构建和导出，查看 CMake 配置、编译及导出结果。

[![构建与导出面板：工作区、构建和导出目录，以及 CMake 编译与导出成功日志](doc/screenshots/build-export.png)](doc/screenshots/build-export.png)

## 当前支持范围

当前桌面应用主要面向 C++17 / Qt 6 Widgets / CMake 工程。线性运行时支持 `Start → 零个或多个 Logic Module → 可选的唯一末端 UI Page → End`，可执行模块逻辑、传递结果并显示页面。

分支、循环、并行、多页面和 External Code 的运行时装配尚未开放。生成的代码需要人工审阅，并通过实际构建验证。

编辑器通过 [Plugin Registry](tools/schema-contracts/README.md#minimal-plugin-registry) 查询和校验可信节点声明。可以在没有插件的情况下启动，缺失插件时会显示诊断。登记声明不会安装或运行插件。

在桌面编辑器中可以[新建或打开 Blueprint v2 工程](doc/project-usage-guide.md#510-打开-blueprint-v2)，用可信节点库搭建单个构建单元（Unit），拖动静态端口建立控制线和数据线，再[编辑属性并保存](doc/project-usage-guide.md#511-blueprint-v2-属性编辑与保存)。缺少插件时仍可查看未知节点和诊断，未知节点的内部数据与插件锁保持只读。

蓝图编译通过后，可为逻辑模块和页面[生成候选代码](doc/project-usage-guide.md#825-blueprint-v2-生成)，[逐行审阅、返工并接受文件](doc/project-usage-guide.md#826-行级审阅与-ai-返工)，再构建或导出独立 Qt 工程。数据输入须显式连接到控制流直接前驱的同名、同类型输出。

`main` 保留 Schema 1 编辑入口。`feature/p2e-productization` 开发分支只打开 Schema 2 工程，维护旧工程时请保留兼容版本。

Blueprint v2 协议仍为草案。多构建单元、嵌入式目标生成与跨目标通信属于后续规划。

## 技术栈

- **桌面编辑器与现有运行时**：C++17、Qt 6 Widgets / Network、CMake。
- **新增协议与独立验证工具**：TypeScript、Node.js、JSON Schema、Ajv、Vitest。
- **目标输出**：Qt / C++ 工程；后续通过插件扩展其他目标，不改写现有稳定 Qt 路径。

## 文档

- [项目使用指南](doc/project-usage-guide.md)：安装、构建、AI 设置及操作说明。
- [契约验证工具](tools/schema-contracts/README.md)：Blueprint 与插件声明的离线校验。
- [插件平台架构](doc/architecture/plugin-platform.md)：职责边界与 Draft 设计。
- [项目路线](doc/project-roadmap.md)：后续方向与尚未实现的能力。

## 开源许可

本项目原创代码与文档采用 [MIT License](LICENSE)。Qt、其他第三方依赖和用户导入代码仍遵循各自的许可证；本仓库的许可不替代它们的授权要求。
