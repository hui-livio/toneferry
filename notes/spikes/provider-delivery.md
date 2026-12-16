# TF-P004 本地 Provider 与 Arch 交付核查

2026-12-16，基线 `453ec7f`，Arch Linux 用户空间，使用主工作树现有 Release 全栈产物、独立暂存目录与 offscreen。仅重定向顶层安装脚本的清单输出位置，子目录安装规则和二进制保持原样。未重建、未安装到系统、未做原生设备或正式包验收。

## 暂存结果与平台交接

[桌面安装规则](../../src/ui/desktop/CMakeLists.txt)和[维护工具规则](../../tools/database_maintenance/CMakeLists.txt)的顶层 `ToneFerryDesktop` 组件只安装了以下三个文件。仅运行桌面子目录的安装冒烟不会覆盖数据库工具。

|实际安装|后续验收|
|---|---|
|`/usr/bin/toneferry_desktop`|TF-P003 已确认 Desktop Entry 使用 `Exec=toneferry %U` 与 `TryExec=toneferry`。打包前统一可执行名或提供兼容入口，同步检查测试脚本的固定文件名和二次启动转发。|
|`/usr/bin/toneferry_quickjs_startup_worker`|保持与桌面程序同目录，改名或加入口后复验 Worker 定位。|
|`/usr/bin/toneferry-db`|复验持锁时拒绝并发维护，以及备份、恢复与升级回退。|

按[安装布局](../../docs/03-开发设计文档.md#图标和资源安装)与 TF-P003 约定，保留 XDG 下小写 `toneferry/`，包括原数据目录与实例锁。应用 ID 为 `io.github.hui_livio.ToneFerry`，包名暂建议 `toneferry`。缺少 PKGBUILD 和以下安装项。

- `/usr/share/applications/<ID>.desktop`、`/usr/share/icons/hicolor/{scalable,16x16,32x32,48x48,64x64,128x128,256x256}/apps/<ID>.{svg,png}`，可缩放图标用 SVG，其余用 PNG。
- `/usr/share/toneferry/plugins/local-file/<version>/` 内的独立签名包，以及正式样例与许可清单。
- `/usr/share/licenses/<package>/LICENSE` 及随实际分发内容提供的第三方许可证、声明和署名。

## T12 安装与停用边界

[入口](../../src/ui/desktop/app/local_playback_main.cpp)读取 Qt 资源中的样例和可选 ZIP。当前 Release 的 `TONEFERRY_LOCAL_PROVIDER_ARCHIVE`、`TONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY` 均为空。实测[安装冒烟](../../tests/component/desktop_local_playback.cpp)中 `[installed-runtime]` 通过 1 例 43 条断言，未配置的桌面启动按预期报告 Forbidden。后续播放由测试进程向同目录 Worker 提供测试签名包和可控输出。这里没有验证正式桌面从独立包加载。

[启停状态](../../src/platform/arch/detail/local_playback_state.cppm)管理停止播放、排队释放、拒绝重叠请求和重新启用。[服务](../../src/platform/arch/detail/local_playback_services.cppm)启动时使用构造时收到的包与公钥，释放时清空歌词缓存并关闭 Worker。当前这条链路未持久化用户停用意图。[首版迁移](../../src/core/data/migrations/0001_initial.sql)已有 plugins、plugin_versions、plugin_storage 与 active_version、previous_version。[存储投影](../../src/core/data/plugin_storage_rows.cppm)要求活动版本匹配且 enabled、Trusted。实测 DB-06 表结构脚本 4 例通过，尚缺真实安装、版本切换及重启闭环。

|后续工作|触发、操作与退出条件|
|---|---|
|T12.1 独立包加载|全新目录安装后以普通用户离线启动。按[官方包门禁](../../docs/06-JS音源插件与扩展设计.md#v02-官方本地包加载门禁)核对官方 ID、公钥绑定、完整包及版本契约。缺包或不兼容时保留诊断，无开发资源兜底。D-004 正式公钥与签名包待交付。|
|T12.2 停用恢复|播放中停用，等待音频与 Worker 收尾，重启仍停用且无输出；显式启用重新验签。验证写入失败、重复操作和关停中的状态反馈。|
|T12.3 候选与回滚|安装 A 后尝试无效 B，A 保持活动。健康 B 激活后保留 A，回滚前停止上下文并复验 A，重启复查版本与数据。模拟写入失败或切换中退出，只恢复一致版本。|

**主控需协调的边界**：系统目录随 pacman 升级可能移除 A，普通用户也不能往该目录写版本槽。实施前明确旧版保留位置、[插件生命周期](../../docs/06-JS音源插件与扩展设计.md)中 active/previous 与数据库的权威关系及中断恢复次序。建议系统目录提供只读分发包，受控用户数据目录保存已验证版本，数据库事务决定活动槽，文件视图可重建。未在本轮变更契约。

## T13 运行库与许可核对

D-032 按 3 个 ELF 的 DT_NEEDED 与本机 pacman 文件归属核对。ldd 无缺库报告。下表记录本机观察，候选包仍需在干净环境复测插件加载及运行时依赖。

|范围|Arch 包|
|---|---|
|三者共有|glibc、libgcc、libstdc++、util-linux-libs|
|桌面与维护工具|sqlite|
|桌面与 Worker|libsodium、libzip|
|仅桌面直接依赖|qt6-base、qt6-multimedia、ffmpeg、libpipewire、libglvnd、libxkbcommon|
|仅 Worker 直接依赖|quickjs-ng 0.18.0-1，运行时按[兼容规则](../../docs/14-版本发布与兼容性设计.md#2-兼容规则)精确核对 0.18.0|

- **发布门禁待核对**。桌面 DT_NEEDED 含 libQt6Network.so.6。系统 Qt 6.12.1 的 Qt6MultimediaTargets.cmake 在 INTERFACE_LINK_LIBRARIES 中声明 Qt6::Network，构建链接行亦包含该库。源码及 CMake 未搜到直接使用 Qt Network 的证据。需按[发布门禁](../../docs/07-测试与验收文档.md#4-发布门禁)明确传递依赖的处理，不能据此签署通过。
- [开发依赖安装脚本](../../scripts/install_arch_deps.sh)含编译器、测试、字体等。额外核对运行时 Qt 平台与多媒体插件、PipeWire 会话、中西文字体，避免整表照搬。Fluent-Qt 1.13.3-2 本次静态链接 libFluentQt.a。核对 /usr/share/licenses/FluentQt 下 MIT、THIRD_PARTY_NOTICES.md 与实际嵌入的字体和图标声明。锁定的 iguana 与 ormpp 子模块 LICENSE 均为 Apache-2.0。
- D-005 已核对[样例来源](../../assets/audio/README.md)及 Apache-2.0，样例 SHA-256 为 `0d682163fdbf9a93283dbd3b7f741d029e7d19f9439773bd866ae681e5aa4737`。本次样例嵌入桌面。正式音频、封面、歌词、品牌图标与独立签名包仍需逐项记录来源、版本、摘要、许可和署名。
- 升级演练须覆盖备份失败停止迁移、安装失败恢复上一包与数据、卸载后重装，按[发布流程](../../docs/14-版本发布与兼容性设计.md#3-发布流程)复查本地插件及播放健康。

## 复查命令

在已构建全栈 Release 的仓库根执行。清单会写入该构建目录，暂存目录可留作比较。最后的 0 仅用于本次未配置签名包的构建，配置后按[安装测试注册](../../tests/e2e/CMakeLists.txt)改用 1。

```bash
set -euo pipefail
b="$PWD/build/release"
stage=$(mktemp -d)
DESTDIR="$stage" cmake --install "$b" --prefix /usr --component ToneFerryDesktop
find "$stage" -type f -printf '/%P\n' | sort
for exe in "$stage"/usr/bin/*; do
    readelf -d "$exe" | grep NEEDED
    ldd "$exe"
    readelf -d "$exe" | sed -nE 's@^.*Shared library: \[(.*)\]$@/usr/lib/\1@p' | xargs -r pacman -Qo
done
sha256sum LICENSE assets/audio/sample.flac plugins/local_file/index.js \
    assets/branding/toneferry-icon.svg assets/branding/icon-sizes/toneferry-{16,32,48,64,128,256}.png
python3 tests/architecture/test_plugin_storage_schema.py
bash tests/e2e/installed_desktop_smoke.sh "$(command -v cmake)" "$b" Release bin \
    "$b/toneferry_desktop_local_playback_tests" 0 '[installed-runtime]' --warn NoAssertions
```

## 第二轮修复与复验（2026-12-16）

上面的三文件结果对应首轮基线。T13 本轮补入[桌面资源安装规则](../../cmake/tone_ferry_desktop_assets.cmake)，顶层 `ToneFerryDesktop` 完整桌面组件新增 7 个图标和 11 个许可、声明及清单文件，使用 GNUInstallDirs，支持 DESTDIR 和前缀覆盖。桌面子目录的冒烟仍只覆盖其自身目标。以关测试的 Release 配置执行根资源安装规则，核对 Arch 默认 SDK 目录及 18 个文件通过。独立 CMake 夹具另验改前缀、缺 SDK 声明及替换文件。

- D-005 按[清单](../../assets/release_assets.json)记录 13 个仓库输入的来源、提交、项目许可、署名和 SHA-256。项目输入按仓库 LICENSE 记录，未据此推断商标权或额外授权。当前样例为 [ToneFerry 原创合成音频](../../assets/audio/README.md)，ffprobe 只见一个 1.8 秒 FLAC 音频流，无附图、歌词标签或独立配套封面和歌词。设计 Token 和图标预览另作 Qt 输入；测试夹具不随包分发。更换正式素材或新增封面、歌词时先逐项复核并更新清单与测试。
- D-004 仅登记 Provider 入口源码，独立包的来源、版本、摘要、官方签名及恢复仍须在 T12 验证。`--build` 检查完整桌面生成的 QRC 输入和别名，拒绝新增未审核资源及 Alpha 内嵌包；不能从 QRC 证明已编译二进制实际内容或独立签名包有效。
- D-032 已覆盖静态 Fluent-Qt 的 LICENSE、第三方声明、商标说明、Inter 字体和 Fluent UI System Icons 的许可与声明，并安装 ormpp 和选用的 Iguana 许可。非标准 SDK 可用 `TONEFERRY_FLUENT_LICENSE_DIR`、`TONEFERRY_IGUANA_LICENSE` 指定来源，脚本对应 `--fluent-licenses` 和 `--iguana-license`。外部许可缺失会产生配置告警，开发构建仍可运行，完整暂存校验会失败。Qt Network 传递依赖、运行时包和正式 SBOM 仍须复查。

在已完成全栈构建的仓库根复查，使用**顶层**构建目录。发布时必须同时核对候选资源与实际暂存内容。新目录可避免旧许可文件掩盖本次漏装。额外媒体检查覆盖 `/usr/share/toneferry` 下常用音频、图像和字幕扩展名，其他位置及格式仍需人工审查。

```bash
set -euo pipefail
python3 tests/architecture/test_release_assets.py
stage=$(mktemp -d)
DESTDIR="$stage" cmake --install build/release --prefix /usr --component ToneFerryDesktop
python3 scripts/check_release_assets.py --build build/release --stage "$stage"
```
