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

### Windows CI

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
