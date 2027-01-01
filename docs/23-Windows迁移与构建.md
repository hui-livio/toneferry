# Windows 迁移与跨平台构建

[D-038](10-设计决策与缺口清单.md) 确定 Windows x64 为主维护和发布平台。Linux（含 Arch）与 macOS 按精力维护构建兼容，不要求同步发布。当前 Windows 目标包括 Core、测试宿主、Qt 演示窗口、FFmpeg 解码、随包样例预览和 Fluent-Qt 源码库。完整播放会话仍依赖 Linux。

## Windows

准备 VS 2026 的 C++ 桌面工具、Windows SDK、clang-cl 和同版 clang-scan-deps、CMake 4.5.1、Ninja、Python 3。Qt 使用本机 `C:/Qt/6.12.1/msvc2022_64`，包含 Widgets、Concurrent、Multimedia。在 Visual Studio Installer 中安装 C++ Clang 编译器，打开 VS 2026 x64 Native Tools 命令行，在仓库根运行。

```bat
git submodule update --init third_party/fluent_qt
set "VCPKG_ROOT=%VCINSTALLDIR%vcpkg"
set "TONEFERRY_QT_ROOT=C:\Qt\6.12.1\msvc2022_64"
set "PATH=%VCINSTALLDIR%Tools\Llvm\x64\bin;%TONEFERRY_QT_ROOT%\bin;C:\Qt\Tools\Ninja;%PATH%"
clang-cl --version
clang-scan-deps --version
cmake --preset win26 "-DTONEFERRY_QT_ROOT:PATH=%TONEFERRY_QT_ROOT%"
cmake --build --preset win26
ctest --preset win26 --output-on-failure
cmake-build-win26\toneferry_desktop.exe
```

确认两者版本一致，编译目标为 x86_64-pc-windows-msvc。预设直接使用 VS 安装目录下的工具。CI 使用托管 Windows 镜像，缺少 VS 附带的 Clang 时使用镜像中的 LLVM。Qt 位于其他目录时，修改上面的 `TONEFERRY_QT_ROOT`，让 CMake、测试和桌面程序使用同一套 Qt。新开命令行时需重新设置该变量和 `PATH`。切换 Qt 或工具链时使用干净构建目录。

[根清单](../vcpkg.json) 统一安装依赖。Windows 使用 x64-windows 的 MSVC ABI，项目由 clang-cl 编译，vcpkg 按端口规则构建第三方包。Qt 从本地查找，Fluent-Qt 是唯一的 Git 子模块，当前锁定上游 1.14.3。升级时在子模块检出目标提交，在主仓库提交新的 gitlink。注册表的 ormpp 0.2.1 和 QuickJS-NG 0.16.2 低于项目契约，[两个自定义端口](../cmake/ports) 分别锁定 0.2.2 和 0.18.0。注册表提供兼容版本并通过回归后可删除对应端口。安装依赖不代表已启用对应业务功能。

### Windows 预览版打包

在 GitHub Actions 选择 `ci` → `Run workflow`，勾选 `windows_package_only`。这条手动路径仅准备 Windows 依赖、构建 Release 预览版并上传 `ToneFerry-Preview-win-x64`，跳过常规检查和测试。制品保留 7 天，包含双语 MSI、双语 Setup EXE、便携 ZIP 和覆盖这三个文件的 `SHA256SUMS`。常规 CI 的 Package 与 Debug、Release 并行，打包成功不代表通过测试或正式发布验收。

双击 MSI 或 Setup EXE 均可在安装向导开始时选择简体中文或 English，每种格式只需下载一个文件。MSI 使用内置语言选择框，静默安装不弹框。Setup EXE 默认按 Windows 界面语言推荐，命令行可用 `/LANG=zh_CN` 或 `/LANG=en` 指定语言。语言选择只影响安装界面，许可原文和程序名称保持不变。

MSI 默认安装到 64 位 Program Files，供所有用户使用，需要管理员权限。Setup EXE 默认安装到当前用户的本地应用目录。两个安装器独立管理升级和卸载，建议二选一，切换格式前先卸载旧版。发布新版时递增项目版本，保持 x64 预览版的 `CPACK_WIX_UPGRADE_GUID` 不变。

本地沿用上方 VS x64 环境，安装 Python 3、PowerShell 7（`pwsh.exe`）和 Inno Setup 6.7.3。构建时从两套 WiX 界面资源生成单个 MSI，用户安装时无需 PowerShell。仓库已附带 [Inno Setup 6.7.3 社区简体中文翻译](https://github.com/jrsoftware/issrc/blob/is-6_7_3/Files/Languages/Unofficial/ChineseSimplified.isl)及[许可](../packaging/windows/inno/LICENSE.txt)。在仓库根目录执行以下命令。

```bat
cmake --preset win26 -B cmake-build-win26-package -DTONEFERRY_BUILD_TESTS=OFF
cmake --build cmake-build-win26-package --target toneferry_windows_package
```

输出按项目版本分目录，例如 `cmake-build-win26-package\dist\0.1.1\`。同版本重新打包时，待全部制品生成后，只替换对应的 MSI、EXE、ZIP 和 `SHA256SUMS`。旧版独立的 `*-win-x64-zh-CN.msi` 仅在与原清单哈希一致时移除，保留解压目录和其他文件。发布时先移走旧校验清单，最后写入新清单。替换失败时尝试恢复原文件，恢复不完整时报告备份位置。

同一构建目录中，每个版本同一时间只允许一个进程发布。若遇到 `Publication already in progress`，请在另一个进程结束后重试。锁覆盖备份、替换和回滚，不同版本可独立发布。

只需本地部署时可构建 `toneferry_portable`，每次整体替换构建目录下的 `portable`，请勿在其中保存个人文件。两种目标发布成功后，若旧备份因文件占用未能清理，打包仍成功，警告会列出残留目录的位置。

若找不到 Inno Setup 编译器，配置时追加 `"-DTONEFERRY_ISCC=C:/path/to/ISCC.exe"`。CPack 首次制包时下载 WiX 3.14.1 并核对 SHA-256。离线制包可提前把[同版工具压缩包](https://github.com/wixtoolset/wix3/releases/download/wix3141rtm/wix314-binaries.zip)放到构建目录根部，保留文件名 `wix314-binaries.zip`。

两个打包目标都用 LLVM 的 `llvm-readobj` 检查所有 EXE 和 DLL 的架构、导入表，以及运行时加载的必要插件。缺失时可用 `-DTONEFERRY_READOBJ=路径` 指定工具。打包不启动应用或测试进程。要单独验证打包和升级逻辑，在启用测试的 win26 构建中运行 `ctest --preset win26 -R "architecture.windows_" --output-on-failure`。升级用例需要 Inno Setup，仅操作临时样本目录。

Setup EXE 会拒绝覆盖更高版本。升级时按 `installed-files.sha256` 清理新版已移除且内容未变的文件。若旧文件因占用无法读取或删除，安装器会将原始摘要保留在新清单中，下次升级时重新比对并尝试清理。首批 0.1.1 没有随安装保存清单，使用[原始制品的文件摘要](../packaging/windows/preview-0.1.1.sha256)比对。其他构建产生的不同文件会保留。

预览版未签名。开始菜单中的 ToneFerry Preview 打开内存曲目演示，ToneFerry Sample Preview 播放内嵌样例。可从 Windows 已安装的应用卸载。两个入口共用 Qt、MSVC 运行库和插件目录。Qt Multimedia 使用 Windows 后端，样例解码使用 vcpkg 的 FFmpeg，避免与 Qt 随附的同名 DLL 混用。完整本地音源、干净机器离线验收及正式分发材料仍待完成。

### Windows CI

Release 测试任务检查 `toneferry.architecture.windows_msi` 和 `toneferry.architecture.windows_upgrade` 已注册。前者使用 WiX 生成临时 MSI，在 Windows Installer 会话中核对两种语言的向导、进度、错误和帮助文字，不执行安装。后者使用 Inno Setup，在临时目录和独立的随机 HKCU 测试项中验证占用重试、旧版迁移与降级拦截，结束后清理。Package 任务保持测试关闭，单独打包无需等待 Release 测试。

[常规 CI](../.github/workflows/ci.yml) 在非纯文档 PR 上并行验证 Debug 和 Release。一项失败时另一项继续运行。`win26` 本地默认仍为 Release。要在同一工作区复验 Debug，先按上文设置开发环境，再使用独立构建目录。

```bat
cmake --preset win26 -B cmake-build-win26-debug -DCMAKE_BUILD_TYPE=Debug "-DTONEFERRY_QT_ROOT:PATH=%TONEFERRY_QT_ROOT%"
cmake --build cmake-build-win26-debug --parallel 4
ctest --test-dir cmake-build-win26-debug --parallel 2 --no-tests=error --output-on-failure
```

Windows 依赖任务按 MSVC 工具集、CMake 和 PowerShell 版本、根清单及自定义端口匹配 vcpkg 二进制缓存。清单或端口变化时，先恢复同一工具链的旧缓存，再由 vcpkg 按包的 ABI 补建依赖。`x64-windows` 同时提供两种配置的库。两个构建任务都通过 CMake 重新执行清单安装，缓存未命中时仍能从源码构建。

Qt SDK 按版本、架构、Multimedia 模块和 aqtinstall 提交单独缓存。任务摘要列出缓存命中情况和配置、编译、测试耗时。`tests-win26-Debug` 和 `tests-win26-Release` 分别保留 7 天，包含已生成的阶段计时、CTest JUnit 报告和失败用例清单。

## Linux 与 macOS

系统包管理器提供 CMake、Ninja、支持 C++23 模块与 import std 的 LLVM 和标准库、pkg-config、Qt、Catch2 v3、libsodium、libzip。Linux 另需 SQLite。按上文准备 Fluent-Qt 源码，导出 VCPKG_ROOT，必要时通过 CMAKE_PREFIX_PATH 指向系统 Qt。使用 `cmake --preset linux`、`cmake --build --preset linux`、`ctest --preset linux`；macOS 先执行 `export LLVM_ROOT="$(brew --prefix llvm)"`（或指定上游 LLVM 18.1.2 及以上的绝对安装路径），再将 linux 换为 macos。预设从同一目录选择 clang++ 和 clang-scan-deps，避免误用 AppleClang。两者均通过 vcpkg 获取 Boost.UUID、Iguana 和 ormpp。旧 Arch 专用预设沿用系统 libuuid、音频和插件库，先在仓库根执行 `vcpkg install --triplet x64-linux`。

## Windows 剩余工作

1. 接通 SQLite 数据层，验证中文路径、队列恢复与迁移失败回滚。
2. 移植 QuickJS 工作进程与本地文件授权，检查签名失败、超时退出和句柄隔离。
3. 将 FFmpeg 和 Qt Multimedia 接入完整播放会话，验证设备切换、断开恢复及媒体控制。
4. 接通 Fluent-Qt 播放器主窗口与单实例，部署运行库和 Qt 插件，在干净系统断网复验 FIRST-01、LOCAL-01 及升级回滚。验收见 [07](07-测试与验收文档.md#windows-迁移验收)。
