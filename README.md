# 音渡 ToneFerry

ToneFerry 是正在迁移到 Windows x64 桌面的音乐播放器。第一个交付目标是断网也能用随包插件播放样例和本地文件。当前仓库提供桌面播放器、C++ Core、无 UI 测试宿主和独立的 Qt 样例预览。能构建桌面应用不代表已通过发布验收。

- [文档索引](docs/00-文档索引.md)：按问题找产品范围、接口、设计稿、验收和决策。
- [实施计划与当前进度](docs/17-实施计划与任务拆分.md)：哪些链路有代码、哪些还差集成或实机证据。
- [运行离线样例预览](notes/sample-preview.md)：需要 Qt、FFmpeg 和可用的音频会话。

## Windows 迁移

Windows x64 预览版提供双语 MSI（所有用户）和双语 EXE（当前用户），另有便携 ZIP。在 GitHub Actions 的 `ci` 工作流手动运行时勾选 `windows_package_only` 可单独打包。下载和本地制作方法见[Windows 预览版打包](docs/23-Windows迁移与构建.md#windows-预览版打包)。

从 [Windows 迁移与构建](docs/23-Windows迁移与构建.md) 开始。Windows 是主维护平台，使用 VS 2026、clang-cl、本地 Qt 6.12、Fluent-Qt 1.14.3 子模块和 vcpkg。Linux（含 Arch）与 macOS 按精力维护，使用系统包和 vcpkg。完整播放器仍需移植平台服务。

## 旧版 Arch 构建与测试（以下仅供回查）

准备 CMake 4.5+、Ninja 1.11+、支持 C++23 和 `import std` 的编译器／标准库组合、pkg-config、Linux 默认 UUID 后端 libuuid ≥ 2.41、libsodium、libzip、SQLite ≥ 3.35 和 Catch2 v3。Iguana 和 ormpp 由 vcpkg 清单提供。详细约束见[工程设计](docs/03-开发设计文档.md#5-依赖约束)。

Arch Linux 新机器在仓库根目录执行一次安装脚本。它会运行 `pacman -Syu --needed`（包含系统升级，确认前请检查事务），并调用 PATH 中的 vcpkg 读取清单。以普通用户运行，仅安装软件包时调用 `sudo`。已有依赖时可直接配置。`debug` 和 `release` 使用系统 Qt 6（`qt6-base` 含 Widgets 与 DBus、`qt6-svg` 提供播放栏 SVG 解码、Qt 6.11+ 的 `qt6-multimedia` 含 `MultimediaPrivate`、`qt6-multimedia-ffmpeg`）、`ffmpeg`、`libpipewire` 和 `quickjs-ng`，无需指定目录或 RPATH。仅缺 QuickJS-NG 时可执行 `sudo pacman -S --needed quickjs-ng`。

官方插件契约要求 QuickJS-NG **精确匹配 0.18.0**。原生构建启用适配器时，CMake 会编译并运行小型探针，核对头文件与动态库版本。Arch 仓库更新后若版本不符，请用 `pacman -Q quickjs-ng` 核对系统包，使用提供兼容版本的构建环境；安装脚本不会自行降级或放宽版本要求。

```sh
./scripts/install_arch_deps.sh --fluent
cmake --preset debug
cmake --build --preset debug
ctest --preset debug --output-on-failure
```

### 直接运行 Release 和整目录部署

Linux 完整桌面的 `release` 预设默认使用[已签名本地音源](plugins/local_file/local-provider.toneplugin)和[公开验签密钥](keys/official-plugin.pub)。无需私钥、额外安装或手工复制插件。测试使用 `dbus` 提供的 `dbus-run-session` 和 `dbus-send`。

```sh
cmake --preset release
cmake --build --preset release --target toneferry_desktop
./build/release/bin/toneferry
```

WSLg 下使用普通 Release 时，先确保 `pkg-config --exists libpulse` 成功（Arch 开发包为 `libpulse`）。默认环境的 `PULSE_SERVER` 指向 `/mnt/wslg/PulseServer` 时，程序会直接连接 WSLg 音频服务。若此前手动指定了 `QT_AUDIO_BACKEND`，可用 `env -u QT_AUDIO_BACKEND ./build/release/bin/toneferry` 恢复自动选择。WSLg 适配仅支持跟随系统默认输出。正式 PipeWire 构建仍需 PipeWire 输出设备。

兼容入口 `./build/release/toneferry_desktop` 指向同一程序。交付给另一目录使用时，构建完整安装树并复制整个 `portable/`，保留执行权限与符号链接。

```sh
cmake --build --preset release --target toneferry_portable
./build/release/portable/bin/toneferry
```

该目录包含主程序、Worker、数据库维护工具、音源、桌面入口、图标和许可。目标 Linux 系统仍需匹配的共享库及可用音频会话。用户数据保留在用户目录，升级不会覆盖原有的音源停用决定或签名绑定。若已有测试签名配置，使用单独的 `XDG_DATA_HOME` 试运行。目录布局与平台边界见[部署说明](docs/14-版本发布与兼容性设计.md#桌面目录布局)。

仅构建无 UI 宿主可用 `cmake -S . -B build/headless -G Ninja -DCMAKE_CXX_COMPILER=clang++ -DTONEFERRY_BUILD_TESTS=OFF`，再运行 `cmake --build build/headless --target toneferry_core_test_host`。

自有接口通过 `.cppm` 导出。例如，链接 `toneferry::core_audio` 后，在调用方写 `import ToneFerry.Core.Audio;`。其他 Core、展示和可选适配器的入口见[模块接口布局](docs/03-开发设计文档.md#模块接口布局)。

日常开发默认使用 `clang++`。在 VS Code 选择 **Debug (Clang)**，完成上面的配置和构建后，clangd 使用 `build/debug` 中的编译数据库和模块文件。`--preset clangd` 也使用这个目录。已有 GCC 构建放在 `build/debug` 的工作区，先备份旧目录，再运行 Clang 预设。

官方本地音源的签发、备份、转移和恢复见[签名密钥管理](tools/signing_keys.md)。

### 非 Arch Linux 桌面打包

在目标发行版准备好完整桌面依赖后，从仓库根目录执行。非 Arch Linux 的原生完整桌面构建默认启用 CPack。Arch 继续使用 [makepkg 预演](scripts/package_arch_test.sh)，也可显式开启 CPack 验证归档。仅 Core 和演示壳不注册桌面打包目标。

```sh
cmake --preset release -DTONEFERRY_ENABLE_CPACK=ON
cmake --build --preset release --target package
ctest --test-dir build/release -R '^toneferry[.]desktop[.]cpack_archives$' --no-tests=error --output-on-failure
```

默认在 `build/release` 生成 `.tar.zst` 和 SHA-256 文件。归档中保留 `usr/bin/toneferry`、同目录 Worker、维护工具及 `usr/share` 资源，解压工具须保留符号链接和执行权限。运行库由目标系统提供。未配置[独立音源和公钥](plugins/local_file/README.md#桌面-alpha)时包名含 `no-provider`，不能播放。测试公钥对应 `test-only`，禁止发行。

构建后可在构建目录选择其他格式。DEB 和 RPM 分别在对应发行版执行，按目标系统核对 Qt SVG 依赖名。配置时可用 `CPACK_DEBIAN_PACKAGE_DEPENDS` 或 `CPACK_RPM_PACKAGE_REQUIRES` 覆盖附加依赖。DEB 需要 dpkg、dpkg-shlibdeps 和实际维护人信息，RPM 需要 rpmbuild。

```sh
cd build/release
cpack -G 'TGZ;ZIP'
# Debian 系，在环境变量中提供真实维护人姓名和邮箱
cpack -G DEB -D "CPACK_DEBIAN_PACKAGE_MAINTAINER=${DEB_MAINTAINER:?}"
# RPM 系
cpack -G RPM
```

归档回归核对 TZST、TGZ、ZIP 的摘要、文件内容、权限和链接目标。DEB、RPM 仍需在目标发行版验证依赖解析、安装和播放。Arch 上生成的二进制未做跨发行版兼容性验证。

### 持续集成

[CI](.github/workflows/ci.yml) 在 PR、推送至 `main` 或 `master`、每周日 17:41 UTC 和手动触发时运行。同一 PR 的新提交会取消旧运行。所有运行都检查仓库已跟踪 Markdown 文件的本地行内链接、简单标题锚点和 [DB-15 文档 SQL](tests/architecture/test_queue_resume_schema.py)。本地先准备 vcpkg 依赖，再运行：

```sh
python3 tests/architecture/test_ci.py
python3 tools/check_docs.py
python3 tests/architecture/test_queue_resume_schema.py
```

纯文档变更可以跳过编译。范围包括根目录的 `README.md` 和 `AGENTS.md`、`docs/` 与 `notes/` 下的 Markdown、`design/` 直属 Markdown 和 `.agents/skills/*/SKILL.md`。PR 核对合并提交的两个父提交。推送必须能确认旧分支顶端是新提交的第一父提交。强制推送、无法确认完整范围、符号链接和混合变更均执行完整检查。

代码变更先在 Ubuntu runner 上运行 actionlint、ShellCheck 和 clang-format。通过后，Windows 和 Arch 同时开始验证。

- **Windows x64** 使用 `windows-2025`、clang-cl、Qt 6.12.1 和 `win26` 预设。准备好 vcpkg 二进制包后，Debug 和 Release 在独立的 runner 上并行构建和测试。两项都须通过。缓存、报告和本地复验见 [Windows 构建文档](docs/23-Windows迁移与构建.md#windows-ci)。
- **Arch Linux** 按下表选择预设。每个预设独立构建、审计 Core 依赖并以 `ctest --parallel 2` 运行测试。常规 CI 不执行严格离线首播和原生设备验收。

| 变更范围 | 构建预设 | clang-tidy |
|---|---|---|
| PR 仅修改已有的 `src/`、`tests/`、`tools/` 下普通 `.cpp`，可伴随文档修改 | `debug`、`release`、`gcc-debug`、`asan` | 检查通过依赖验证的变更文件，证据不足时全量检查 |
| 其他代码变更、定时或手动运行 | 上述四项及 `gcc-rel` | 全量检查 |

Clang Debug 和 Release 启用完整桌面，其他三个预设验证基础配置。自定义 UUID、示例预览和精简桌面另行构建。各容器在检出前更新一次系统。[安装任务](.github/actions/arch-deps/action.yml)按软件包文件名及 SHA-256 复用五个 LLVM 工具链下载包。只有默认分支的 Debug 任务写缓存。缓存不可用时仍正常安装并由 pacman 校验，构建目录和模块文件不进缓存。

[Debug 检查脚本](scripts/ci_debug.sh)在 CTest 结束后复用构建目录，按 CPU 和内存使用 1～4 个进程运行 clang-tidy。增量检查要求变更文件在编译数据库中存在、每份编译器扫描记录都未提供模块，且 Ninja 记录的消费者恰好对应这些编译命令。新增、删除、重命名、模块接口或构建配置变更走全量路径。分析结束后逐个核对 `run-clang-tidy` 进度日志中的完成路径。缺失、重复、额外路径或无法识别进度格式都会使检查失败。工具升级后若出现此类错误，先核对 `clang-tidy.log` 和解析用例。

[警告门禁](tools/ci_warnings.py)对七项 bugprone 检查按检查名、仓库路径、去掉首尾空白的源码行及出现次数比对[历史基线](tools/ci_warnings.json)。新增命中会失败。修复存量问题时同步删除对应基线项，避免为之后的回归保留额度。其他检查仍保留诊断。任务摘要展示最常见的五类警告。

常规矩阵的 `ci-metrics.jsonl` 按阶段记录配置、构建、测试和静态分析耗时、退出码、提交信息和 LLVM 安装包缓存状态。任务摘要用 `hit`、`miss`、`unavailable`、`error` 区分精确命中、未命中、无法确定缓存键和恢复出错。比较时使用相同预设和分析文件范围，增量记录仅反映所选文件。独立构建记录配置、构建和测试耗时，扩展任务记录测试耗时。共享依赖安装成功后，三个独立配置分别执行，单项失败仍保留其他配置的检查结果。主矩阵构建成功后，即使测试失败，也会继续执行对应的安装和运行库检查。取消任务时停止后续检查，任一必需检查失败仍阻断 CI。

[CTest 报告检查](tools/check_ci_report.py)在测试失败时仍会运行。任务摘要列出退出码和最多 15 条问题，包括失败、漏跑、重复和意外跳过的用例。通过时显示通过数、禁用数及耗时至少一秒的最慢三项。JUnit 与静态分析报告保留 7 天。下载报告后可运行 `python3 tools/check_ci_report.py full-desktop <报告路径>` 复查完整桌面用例。

[Extended CI](.github/workflows/extended.yml) 每周一、四 18:27 UTC 和手动触发时运行 GCC Debug 完整桌面测试。手动勾选 `offline` 时，Docker 准备 Arch 依赖，Ubuntu 24.04 虚拟机上的 Bubblewrap 在断网沙箱内构建并运行[严格离线验收](docs/07-测试与验收文档.md#ci-离线验收与运行库检查)。嵌套网络隔离预检失败会中止任务。

Release 任务检查安装后的三个可执行文件。开发 CI 对桌面经 Qt Multimedia 引入的 Qt Network 记录警告，[D-032](docs/10-设计决策与缺口清单.md) 仍阻塞发布。

`CI result` 汇总所选任务。分支保护若逐个要求矩阵任务，启用文档快速路径时应核对必需检查配置，避免等待未展开的矩阵。[PR 大小标签](.github/workflows/pr-size.yml) 仅供评审参考，按过滤后的增删行数分档，超过 1000 行标为 `size/xl`，不阻断合并。fork 和 Dependabot 触发的 PR 跳过打标签。

## 运行 Fluent-Qt 主窗口

完整桌面播放器依赖 Fluent-Qt，不再提供原生 Qt 控件回退。Fluent-Qt 以 Qt 6 为底层，不在 Arch 官方仓库。`--fluent` 优先复用已安装的 `fluent-qt` ≥ 1.13.5，GitHub Actions 固定使用与开发基线一致的 1.13.5-2。版本不满足时下载并校验上游 x86_64 SDK 1.13.5-2，通过 `pacman -U` 安装（[离线准备](notes/spikes/desktop-shell.md#离线准备d-035)）。

```sh
./scripts/install_arch_deps.sh --fluent
cmake --preset fluent-desktop
cmake --build --preset fluent-desktop --target toneferry_desktop
./build/fluent-desktop/toneferry_desktop
```

`debug`、`release` 与 `fluent-desktop` 使用同一个 Fluent-Qt 无边框播放器。标题栏按 Ctrl+K 搜索本地曲名，点击衣服图标切换主题。打开文件、关于和退出也可从设置页右上角的「…」菜单访问。普通 Release 已默认部署本地音源。未配置音源的调试构建可查看界面和切换主题，但不能播放。测试签名仅供开发验证。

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
