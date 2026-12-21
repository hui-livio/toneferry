# 音渡 ToneFerry

ToneFerry 是面向 Arch Linux 桌面的音乐播放器。第一个交付目标是断网也能用随包插件播放样例和本地文件。当前仓库提供桌面播放器、C++ Core、无 UI 测试宿主和独立的 Qt 样例预览。能构建桌面应用不代表已通过发布验收。

- [文档索引](docs/00-文档索引.md)：按问题找产品范围、接口、设计稿、验收和决策。
- [实施计划与当前进度](docs/17-实施计划与任务拆分.md)：哪些链路有代码、哪些还差集成或实机证据。
- [运行离线样例预览](notes/sample-preview.md)：需要 Qt、FFmpeg 和可用的音频会话。

## 构建桌面应用并运行测试

准备 CMake 4.5+、Ninja 1.11+、支持 C++23 和 `import std` 的编译器／标准库组合、pkg-config、Linux 默认 UUID 后端 libuuid ≥ 2.41、libsodium、libzip、SQLite ≥ 3.35 和 Catch2 v3。Iguana 可使用兼容的系统头文件；如使用仓库锁定版本，先显式执行 `git submodule update --init third_party/iguana third_party/ormpp`。Linux 数据层还需要已锁定的 ormpp 0.2.2 头文件；即使用系统 Iguana 也须准备 `third_party/ormpp`。普通配置与构建不会下载依赖，详细约束见[工程设计](docs/03-开发设计文档.md#5-依赖约束)。

Arch Linux 新机器在仓库根目录执行一次安装脚本。它会运行 `pacman -Syu --needed`（包含系统升级，确认前请检查事务），并初始化上述两个子模块。以普通用户运行，仅安装软件包时调用 `sudo`。已有依赖时可直接配置。`debug` 和 `release` 使用系统 Qt 6（`qt6-base` 含 Widgets 与 DBus、Qt 6.11+ 的 `qt6-multimedia` 含 `MultimediaPrivate`、`qt6-multimedia-ffmpeg`）、`ffmpeg`、`libpipewire` 和 `quickjs-ng`，无需指定目录或 RPATH。仅缺 QuickJS-NG 时可执行 `sudo pacman -S --needed quickjs-ng`。

官方插件契约要求 QuickJS-NG **精确匹配 0.18.0**。原生构建启用适配器时，CMake 会编译并运行小型探针，核对头文件与动态库版本。Arch 仓库更新后若版本不符，请用 `pacman -Q quickjs-ng` 核对系统包，使用提供兼容版本的构建环境；安装脚本不会自行降级或放宽版本要求。

```sh
./scripts/install_arch_deps.sh --fluent
cmake --preset debug
cmake --build --preset debug
ctest --preset debug --output-on-failure
```

将这三个命令中的 `debug` 换成 `release` 可构建 Release 桌面版。要播放文件，按[本地源安装说明](plugins/local_file/README.md#桌面-alpha)配置签名包和公钥，运行暂存前缀内的 `bin/toneferry`。测试使用 `dbus` 提供的 `dbus-run-session` 和 `dbus-send`。

仅构建无 UI 宿主可用 `cmake -S . -B build/headless -G Ninja -DCMAKE_CXX_COMPILER=clang++ -DTONEFERRY_BUILD_TESTS=OFF`，再运行 `cmake --build build/headless --target toneferry_core_test_host`。

自有接口通过 `.cppm` 导出。例如，链接 `toneferry::core_audio` 后，在调用方写 `import ToneFerry.Core.Audio;`。其他 Core、展示和可选适配器的入口见[模块接口布局](docs/03-开发设计文档.md#模块接口布局)。

日常开发默认使用 `clang++`。在 VS Code 选择 **Debug (Clang)**，完成上面的配置和构建后，clangd 使用 `build/debug` 中的编译数据库和模块文件。`--preset clangd` 也使用这个目录。已有 GCC 构建放在 `build/debug` 的工作区，先备份旧目录，再运行 Clang 预设。

[CI](.github/workflows/ci.yml) 使用 GitHub 托管的 Ubuntu runner 启动 `archlinux:base-devel` Docker 容器，编译和测试均在容器内执行，不需要自托管 runner。构建矩阵包括 Clang 的 `debug`、`release`、`asan` 和 GCC 的 `gcc-debug`、`gcc-rel`。每个配置独立构建并运行 CTest。需要在本地复现 GCC 检查时，可将上面三个命令中的预设改为 `gcc-debug` 或 `gcc-rel`。

## 运行 Fluent-Qt 主窗口

完整桌面播放器依赖 Fluent-Qt，不再提供原生 Qt 控件回退。Fluent-Qt 以 Qt 6 为底层，不在 Arch 官方仓库。`--fluent` 优先复用已安装的 `fluent-qt` ≥ 1.13.4，GitHub Actions 固定使用与开发基线一致的 1.13.4-2。版本不满足时下载并校验上游 x86_64 SDK 1.13.4-2，通过 `pacman -U` 安装（[离线准备](notes/spikes/desktop-shell.md#离线准备d-035)）。

```sh
./scripts/install_arch_deps.sh --fluent
cmake --preset fluent-desktop
cmake --build --preset fluent-desktop --target toneferry_desktop
./build/fluent-desktop/toneferry_desktop
```

`debug`、`release` 与 `fluent-desktop` 使用同一个 Fluent-Qt 无边框播放器。标题栏按 Ctrl+K 搜索本地曲名，点击衣服图标切换主题。打开文件、关于和退出也可从设置页右上角的「…」菜单访问。未配置签名包时，可查看界面和切换主题，但不能播放；离屏测试使用测试签名，不能用于发布。

安装后可用 `toneferry --open "第一首.flac" "第二首.flac"` 或文件管理器打开本地 FLAC。首曲起播后整批按顺序进入队列。同一数据目录再次启动会尝试通过用户会话总线转发，空参数激活原窗口。无总线时主窗口可继续使用，第二进程无法转发时退出。用 `toneferry --help` 查看参数。

完整播放器接入用户会话的 MPRIS 服务，可从桌面控制播放、暂停、定位、切歌和音量。服务注册失败时请查看「设置 → 诊断」。本地音源停用成功后，重启仍保持停用。可在首页或「设置 → 音源」重新启用，播放器会重读安装包并验签，随后由你选择是否播放。

GitHub CI 的 Debug 和 Release 配置用经摘要校验的 SDK 复用原有回归；普通本地 CMake 不下载依赖。分发使用静态 Fluent-Qt 的构建时须随包提供 SDK 的许可、第三方声明及对应许可文件。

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
