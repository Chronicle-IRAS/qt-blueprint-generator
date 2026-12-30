# Windows 预览版 · Windows preview

## 第一次启动

1. 把 ZIP **完整解压**到可写目录。保留程序旁的 `platforms`、`tls`、`v2-reader`、`qt.conf` 和所有 DLL。
2. 双击 `BlueprintEditor.exe`。打开或编辑蓝图、体验离线示例无需配置 Node.js、开发版 Qt 或 AI 密钥。
3. 如果无法启动，重新解压完整的同一版本。提示缺少 DLL 或 Windows 平台插件时，检查解压工具或安全软件的拦截记录。请勿从第三方网站单独下载 DLL。

### 不联网试用

首页选择 **本地规则**，输入“按钮计数器，初始值 8，每次加二十”，按 Enter 预览。核对改动后，选 **进入工作台** 并确认工程位置。在 **分屏** 里继续说“把步长改为 35”，检查初始值仍为 8，再应用到草稿。先点击画布空白处，让画布获得焦点，再按 Ctrl+Z 撤销，Ctrl+Y 重做，Ctrl+S 保存。蓝图草案需要另行实现或生成模块代码后才能构建。

想试用代码审阅时，选择 **体验离线示例**。在分屏中审阅随附文件，点 **返回画布** 可暂时离开审阅。底部的 **目录** 会列出工程路径和输出位置。拖动底栏上缘可给目录和日志留出更多空间。

### 需要排查启动问题时

在解压目录中打开 PowerShell，执行以下命令。它会在后台检查 Qt 主窗口、Windows Schannel TLS 插件和内置节点库，不打开工程或连接 AI。

```powershell
$check = Start-Process -FilePath '.\BlueprintEditor.exe' -ArgumentList '--check-windows-preview' -WindowStyle Hidden -Wait -PassThru
$check.ExitCode
```

返回 0 表示通过。返回 2 请检查 Windows 插件和 `v2-reader` 是否完整，3 请检查临时目录的写入权限，4 或 5 请重新解压并检查节点库和 Reader，6 请确认完整解压了同一版本的 `tls/qschannelbackend.dll`。其他启动错误请保留完整提示和版本信息。

## 构建生成的应用

预览包仅附带运行编辑器所需的组件。**构建**还需要本机安装 CMake 3.22 或更高版本、Ninja、Qt 6 的桌面开发包和与 Qt 匹配的 C++17 编译器。推荐 Qt 6.9.3 MinGW 64 位套件和 MinGW 13.1。使用 Qt 安装程序或 Maintenance Tool 安装配套组件。

1. 将 CMake、Ninja、编译器和 Qt 的 `bin` 目录加入启动编辑器所用的 PATH。Ninja 使用包含 `ninja.exe` 的目录。修改后重启编辑器。
2. 在同一终端运行 `cmake --version`、`ninja --version` 和 `g++ --version`。命令找不到时先修复对应工具的路径。
3. 打开 **输出设置 → 高级设置**，在生成器中填 `Ninja`，在 Qt 安装目录中填套件根目录，例如 `C:/Qt/6.9.3/mingw_64`。该目录应包含 `lib/cmake/Qt6/Qt6Config.cmake`。CMake 也可填写 `cmake.exe` 的完整路径。
4. 在审阅窗口中检查并接受需要的代码后再构建。更换生成器、编译器或套件后，请选一个新的空构建目录，保留原目录中的文件。

## Quick start

Extract the entire ZIP to a writable folder. Keep all DLLs, `platforms`, `tls`, `v2-reader` and `qt.conf` next to `BlueprintEditor.exe`. Opening blueprints and trying the offline example require no AI key or separate Node.js installation. If startup fails, extract a fresh copy and check for files blocked during extraction.

On the home page, select **Local rules** and click **Button counter** to fill in an initial value of 8 and an increment of 20. Press Enter to preview it, check the changes and choose **Enter workbench**. Confirm the new folder. In split view, ask to change the increment to 35 and verify the initial value is still 8. Apply the suggestion, then press Ctrl+S to save. Use the offline example to review the bundled code without a provider. Drag the top of the bottom panel to see more of the output and paths.

To verify the installation, run the PowerShell check above from the extracted folder. Exit code 0 means the Qt window, Windows Schannel TLS backend and built-in catalog loaded. For 2 check platform and Reader files, for 3 check the writable temporary directory, and for 4 or 5 extract the full package again. For 6, check that `tls/qschannelbackend.dll` came from the same ZIP.

To build generated applications, install CMake 3.22+, Ninja, a Qt 6 desktop development kit and a matching C++17 compiler. For example, use Qt 6.9.3 MinGW 64-bit with MinGW 13.1. Add the tool directories and the Qt kit's `bin` directory to PATH, then restart the editor. Verify `cmake --version`, `ninja --version` and `g++ --version` in the same terminal.

In the advanced output settings, select `Ninja` and enter the Qt kit root containing `lib/cmake/Qt6/Qt6Config.cmake`. You can also specify the full path to `cmake.exe`. Use a new empty build directory when changing toolchains. Review generated code before building and running it.
