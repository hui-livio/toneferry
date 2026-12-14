# 音渡 ToneFerry

ToneFerry 是面向 Arch Linux 桌面的音乐播放器。第一个交付目标是断网也能用随包插件播放样例和本地文件。当前仓库提供桌面播放器、C++ Core、无 UI 测试宿主和独立的 Qt 样例预览。能构建桌面应用不代表已通过发布验收。

- [文档索引](docs/00-文档索引.md)：按问题找产品范围、接口、设计稿、验收和决策。
- [实施计划与当前进度](docs/17-实施计划与任务拆分.md)：哪些链路有代码、哪些还差集成或实机证据。
- [运行离线样例预览](notes/sample-preview.md)：需要 Qt、FFmpeg 和可用的音频会话。

## 构建桌面应用并运行测试

准备 CMake 4.5+、Ninja 1.11+、支持 C++23 和 `import std` 的编译器／标准库组合、pkg-config、Linux 默认 UUID 后端 libuuid ≥ 2.41、libsodium、libzip、SQLite ≥ 3.35 和 Catch2 v3。Iguana 可使用兼容的系统头文件；如使用仓库锁定版本，先显式执行 `git submodule update --init third_party/iguana third_party/ormpp`。Linux 数据层还需要已锁定的 ormpp 0.2.2 头文件；即使用系统 Iguana 也须准备 `third_party/ormpp`。普通配置与构建不会下载依赖，详细约束见[工程设计](docs/03-开发设计文档.md#5-依赖约束)。

`debug` 和 `release` 默认构建桌面播放器 `toneferry_desktop` 及其 QuickJS Worker。在 Arch 上还需准备 `qt6-base`、Qt 6.11 或以上的 `qt6-multimedia`（含 `MultimediaPrivate`）、`qt6-multimedia-ffmpeg`、`ffmpeg`、`libpipewire` 和提供 `qjsConfig.cmake` 的 QuickJS-NG。若 QuickJS-NG 安装在独立前缀，配置时加 `-DCMAKE_PREFIX_PATH=/path/to/quickjs-ng`；若共享库不在系统加载路径中，再指定 `-DCMAKE_INSTALL_RPATH=/path/to/quickjs-ng/lib`，供暂存安装测试加载。

```sh
cmake --preset debug
cmake --build --preset debug
ctest --preset debug --output-on-failure
```

将这三个命令中的 `debug` 换成 `release` 可构建 Release 桌面版。默认编译不嵌入签名 Provider；打包时另行配置 `TONEFERRY_LOCAL_PROVIDER_ARCHIVE` 和 `TONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY`。

仅构建无 UI 宿主可用 `cmake -S . -B build/headless -G Ninja -DCMAKE_CXX_COMPILER=clang++ -DTONEFERRY_BUILD_TESTS=OFF`，再运行 `cmake --build build/headless --target toneferry_core_test_host`。

自有接口通过 `.cppm` 导出。例如，链接 `toneferry::core_audio` 后，在调用方写 `import ToneFerry.Core.Audio;`。其他 Core、展示和可选适配器的入口见[模块接口布局](docs/03-开发设计文档.md#模块接口布局)。

日常开发默认使用 `clang++`。在 VS Code 选择 **Debug (Clang)**，完成上面的配置和构建后，clangd 使用 `build/debug` 中的编译数据库和模块文件。`--preset clangd` 也使用这个目录。已有 GCC 构建放在 `build/debug` 的工作区，先备份旧目录，再运行 Clang 预设。

[CI](.github/workflows/ci.yml) 使用 GitHub 托管的 Ubuntu runner 启动 `archlinux:base-devel` Docker 容器，编译和测试均在容器内执行，不需要自托管 runner。构建矩阵包括 Clang 的 `debug`、`release`、`asan` 和 GCC 的 `gcc-debug`、`gcc-rel`。每个配置独立构建并运行 CTest。需要在本地复现 GCC 检查时，可将上面三个命令中的预设改为 `gcc-debug` 或 `gcc-rel`。

## 运行 Fluent-Qt 主窗口

安装 Fluent-Qt SDK（验证版本 1.13.1，离线准备见 [U0 依赖记录](notes/spikes/desktop-shell.md#离线准备d-035)），再运行：

```sh
cmake --preset fluent-desktop
cmake --build --preset fluent-desktop --target toneferry_desktop
./build/fluent-desktop/toneferry_desktop
```

若依赖解包到独立前缀，配置时传 `-DCMAKE_PREFIX_PATH='/path/to/quickjs-ng;/path/to/fluent-qt/usr'`，按需保留上文的 `CMAKE_INSTALL_RPATH`。也可在原有 Debug／Release 目录配置 `-DTONEFERRY_ENABLE_FLUENT_QT=ON`，继续运行同名可执行文件。两种构建复用同一主窗口与播放会话；不开启 Fluent-Qt 时用 Qt 原生按钮。未配置签名包时，可查看界面和切换主题，但不能播放；离屏测试使用测试签名，不能用于发布。

GitHub CI 的 Debug 配置用经摘要校验的 SDK 复用原有回归；普通本地 CMake 不下载依赖。分发使用静态 Fluent-Qt 的构建时须随包提供 SDK 的许可、第三方声明及对应许可文件。

## 单独运行 Qt 演示壳

此预设仅用于演示内存曲目的 Qt 壳，不编译完整播放器。安装 Qt 6.8 或以上的 Widgets 开发包，然后运行：

```sh
cmake --preset desktop
cmake --build --preset desktop
ctest --preset desktop -R '^toneferry[.]desktop[.]' --no-tests=error
./build/desktop/toneferry_desktop
```

窗口显示内存曲目的播放链路检查结果。关闭窗口会取消并结清在途操作，再保存内存检查点。

开发测试通过不等于离线首播验收通过。发布候选必须在[对应版本的门禁](docs/07-测试与验收文档.md#4-发布门禁)中实际执行所需场景。开发与提交遵守 [AGENTS.md](AGENTS.md)。
