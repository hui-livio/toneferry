# Arch 0.1.1 许可审查材料

2026-12-25，第 23 轮 P004。按[发布流程](../../docs/14-版本发布与兼容性设计.md#3-发布流程)和[决策清单](../../docs/10-设计决策与缺口清单.md)核对本机 `build/r22-download`。记录供审查者复核，不含法律意见或发布批准。

## 审查对象

Arch Linux x86_64，`toneferry 0.1.1-1`。沿用第 20 轮代码 `08c1b6a` 的安装包，第 22 轮修正 SBOM 许可表达式并更新校验清单。本次以 `63ba107` 的工具复查，未重打包。目录内没有系统包签名，`.PKGINFO` 的打包者为 `Unknown Packager`。以下七个文件的 SHA-256 只绑定内容，无法认证发布者。

```text
f581242f4c1c7e41e0ca7f158548969a044d73d674d21b09eda09c06891a7ef2  SHA256SUMS
3729482b1f7a9d1251d5779a94b3b088f3d4edf0fe90578605bc950a938f68c2  toneferry-0.1.1-1-x86_64.pkg.tar.zst
06c644a90d2e843ebb7726561a7372270e130d439087f9eb2bc6d91e09e47252  install-inventory.json
6e84453c39be6ec8e5036aa0a9f55892006d86b36c28397f4577fe56d6356491  runtime.txt
427818e03812d49dc2c211512074d638a5e216d164eca3ecadfddda9e70e9bd7  sbom.cdx.json
e80998c4923a81ed221b4d906f31b1350a560e1c9082a9821a49befb93e5e9fc  dependencies.txt
d4cc42d44e3b36ef9f78f142dfc5949f79f9a3f177b5a71edf6b480eefec77c0  relink.tar
```

## 逐项核对

安装清单见 `install-inventory.json`。下表中的许可路径相对于包内 `usr/share/licenses/toneferry/`。该目录与 `relink.tar` 内的 `relink/licenses/` 逐文件相同，共 14 个文件。包元数据列出 Apache-2.0、MIT、OFL-1.1 和 LGPL-2.1-or-later。下表记录随附声明，不替审查者选择多许可条款。

| 范围 | 实物和证据 |
| --- | --- |
| 项目及资源 | `LICENSE`、`NOTICE`、`release_assets.json`。安装树含桌面入口、SVG 和六种尺寸的 PNG 图标。资源清单也列出开发预览 FLAC 与生成器，安装树未见单独的曲目、封面或歌词文件。当前主页由用户选取本地文件首播，桌面只关联 `audio/flac`。 |
| 本地插件 | `usr/share/toneferry/plugins/local-file/1.1.0/local-provider.zip`，SBOM 记为 Apache-2.0。包摘要 `a450a402d9fef72d40abd5a0d4067741aa9c4e4f022aef2e89f8eb7385ff0e5e`，验签公钥指纹 SHA-256 为 `a1279b92f5c7505d66819cf9e7f4dd5cc111dc74aadcffd25e15f6c5467a0fdb`。D-004 插件验签范围仅含插件。 |
| 头文件依赖 | iguana `8079084ca28e392816c63bf6e346ef255bea33dd`、ormpp `3db4ad34e0d42ac4da3a6e43e31484f0b810d11e`，分别附 `iguana/LICENSE` 和 `ormpp/LICENSE`，均标 Apache-2.0。 |
| 静态界面库及资源 | fluent-qt 1.13.5-2，`inputs/libFluentQt.a` 的 SHA-256 为 `f7310b7f223a0ae86416dac9d19a5716c9cd837ec4b7cf9abd8b8fcf1a3051bc`。见 `FluentQt/` 下的 `LICENSE`（MIT）、`TRADEMARKS.md` 和 `THIRD_PARTY_NOTICES.md`。Inter 4.1 的 OFL-1.1 文本见 `third_party/inter/LICENSE.txt`，Fluent UI System Icons 1.1.328 的 MIT 文本与署名见同一目录树的 `third_party/fluentui-system-icons/{LICENSE.txt,NOTICE.txt}`。 |
| 静态编解码库 | FFmpeg 9.1，SBOM 记为 LGPL-2.1-or-later。见 `ffmpeg/{COPYING.LGPLv2.1,LICENSE.md,local-build.txt}`。构建记录含 `CONFIG_NETWORK=0`、四个静态库的摘要和源码包 `ffmpeg-9.1.tar.xz` 的 SHA-256 `1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433`。 |

### 系统依赖与 SBOM

`dependencies.txt` 记录 11 个声明依赖的版本。对照 `runtime.txt`，桌面、QuickJS 工作进程和数据库工具合计直接依赖的系统包为 glibc、libgcc、libstdc++、libpipewire、libsodium、libzip、qt6-base、quickjs-ng、sqlite、util-linux-libs。qt6-svg 在播放采样中出现。Qt 由系统动态提供。

`sbom.cdx.json` 的 46 个组件不含顶层应用。40 个 Arch 包包括上述 11 个、传递依赖或运行采样涉及的另外 28 个和静态 fluent-qt。其余六项为两份头文件依赖、两项界面资源、FFmpeg 和本地插件。系统包的许可表达式按[生成脚本](../../scripts/arch_sbom.py)记录，核查时保留 OR、WITH 等连接关系。采样只覆盖已执行的路径。

## 复验方法与结果

在可信归档和匹配的 Arch 构建环境中，从仓库根目录执行。需保留原构建目录和第 22 轮播放采样。下列步骤重算采样报告，不重新播放。运行归档内脚本前须独立确认来源。

```bash
set -euo pipefail
b=build/r22-download
d=$(mktemp -d)
mkdir "$d/stage" "$d/kit"
(cd "$b" && sha256sum SHA256SUMS && sha256sum --strict --check SHA256SUMS)
scripts/prepare_arch_download.sh --release --check "$b"
bsdtar -xf "$b/toneferry-0.1.1-1-x86_64.pkg.tar.zst" -C "$d/stage"
tar -xf "$b/relink.tar" -C "$d/kit"
diff -rq "$d/stage/usr/share/licenses/toneferry" "$d/kit/relink/licenses"
python3 -B tests/e2e/arch_sbom.py build/official-release "$b"
python3 -B scripts/check_release_assets.py --stage "$d/stage" --build build/official-release \
  --provider-pin "$(cat keys/official-plugin.pub)" --local-codec --inventory "$d/install.json"
cmp "$d/install.json" "$b/install-inventory.json"
python3 -B tools/check_runtime_dependencies.py "$d/stage/usr/bin" --local-only \
  --require-phases --playback build/r22/playback-libs.txt | cmp "$b/runtime.txt" -
bwrap --unshare-net --ro-bind /usr /usr --symlink /usr/bin /bin --symlink /usr/lib /lib \
  --symlink /usr/lib /lib64 --dev /dev --proc /proc --tmpfs /tmp \
  --ro-bind "$d/kit/relink" /kit --chdir /tmp --clearenv --setenv PATH /usr/bin \
  --setenv HOME /tmp /usr/bin/python3 -I -B /kit/relink_desktop.py --output /tmp/player
```

六份摘要、下载集检查、许可目录比对、SBOM、资产和插件验签通过，安装清单及运行报告与交付文件逐字节一致。`relink/relink.json` 列出 48 个文件，其中 30 个输入含项目对象、静态库和 FFmpeg 的 avcodec、avformat、avutil、swresample。另有 14 个许可文件、源码压缩包、`build_local_ffmpeg.sh`、`relink_desktop.py` 和 `install-rpath.cmake`。断网使用原输入重链接返回 `original_verified=true`，安装态桌面程序 SHA-256 为 `759660a4e033a67a6fca55dc295b6b45c0111fa67e096938d51744fe8a7593a4`。本次未重新编译或替换 FFmpeg。

## 第二十四轮替换库复验（2026-12-28）

基线 `ec67c4c`，沿用上表下载集。复验入口见 [T13 替换库实测](../../docs/07-测试与验收文档.md#arch-下载制品与双版本回滚)。本机使用 `build/r21-arch/root` 和 `build/r22-download`，输出见 `build/r24/relink.log`、`relink-build.log`。六份摘要、安装清单、正式音源验签、SBOM 和 14 个许可文件比对通过。

按随附配方断网构建时，四个静态库均复现原摘要。为验证替换确实生效，在临时配方中关闭汇编优化，保留原源码、禁网和协议检查。下表为 SHA-256 前 16 位，完整值见日志。

| 静态库 | 原件 | 关闭汇编优化 |
| --- | --- | --- |
| libavformat.a | `3a3300d7f8fdf84e` | `b21f84e742a50eb4` |
| libavcodec.a | `54f48660a7ebd2a7` | `3fad9ac74d8a04d9` |
| libavutil.a | `74b3c89e9522e509` | `3c2d4bdea33390b2` |
| libswresample.a | `8f1a737d47f047de` | `3d4954a857bd5f72` |

逐一移走替换库，四次均拒绝并指出缺失库，未生成输出。原始重链接与安装态桌面程序逐字节一致。补齐替换库后，安装态桌面程序 SHA-256 为 `26da8d30cb1220e79452a5e6895ed99cc4b0aaa42251606c70858c6ed4313ffc`。临时替换版在私有 PipeWire 上通过两种入口的非静音输出、MPRIS 控制、正常退出和重启。原下载集保持不变。

## 第二十六轮嵌入资源复验（2026-12-28）

基线 `fdba9ab`，沿用本页列出的 0.1.1-1 下载集。在 WSL 的 Arch 制包环境按[嵌入资源步骤](../../docs/07-测试与验收文档.md#arch-下载制品与双版本回滚)执行。两次输出逐字节一致。本机 `build/r26/audited.json` 的 SHA-256 为 `b16837aac1701239bf28c16c2854176c3ceef0a882340fcd5a2696b01ff97e60`。报告含包、桌面程序、两段资源数据及 33 项资源的完整摘要。下表摘要取解压后文件 SHA-256 的前 16 位。

| 资源 | 字型或内容 | 摘要前缀 |
| --- | --- | --- |
| FluentQt UI Text | Regular | `96c3bc6af088bfd3` |
| FluentQt UI Text | Semibold | `684502ad4eae3584` |
| FluentQt UI Heading | Semibold | `aa544c986598c1b4` |
| FluentQt UI Display | Semibold | `e97cc147c8333bdd` |
| FluentQt Icons | Regular | `0cea828a8dc5a582` |
| FluentQtIcons.json | 9,558 个目录条目 | `f6177e82cbff025b` |
| FluentQtIconAliases.json | 136 个别名 | `7112166665d76b84` |

四个文字字体的家族名均使用 FluentQt 名称。SDK 声明来源为 Inter 4.1，许可文件署名 The Inter Project Authors。图标字体和目录对应 Fluent UI System Icons 1.1.328，MIT 文本署名 Microsoft Corporation，另附上游通知。每个目录码点都在该图标字体中找到字形，每个别名均指向已有目录项。版本取自 SDK 声明并与 SBOM 对照。安装树与重链接归档的六份 FluentQt 声明和许可文件均与本机同版 SDK 一致。

自有资源共 26 项，含 24 个播放 SVG、一个品牌预览 PNG 和一份设计令牌文件，均与 `release_assets.json` 一致。另核对安装树的一个 SVG 和六个 PNG 应用图标。两个资源根下未见简体中文回退字体或样例 FLAC。桌面程序中出现的字体路径字符串无法单独证明嵌入。本次仅核对这两个资源对象及指定安装路径，不推断系统字体回退、其他构建或界面中的实际展示。

负例见 `build/r26/negative.log`。在临时副本分别改动两段资源各一字节、移走 Inter 许可或图标通知，检查均拒绝。包元数据的打包者仍为 `Unknown Packager`，项目网址为空，未据此确认发布者。

## 待审查者和发布负责人确认

- D-005 依据上述资源清单确认派生字体和图标的命名、署名及通知展示范围。若增加音频、封面或歌词，逐件补齐来源、许可和署名，再对新包复验。
- 结合上述替换库复验，核对 FFmpeg 构建选项、许可选择、源码与重链接交付是否充分。
- D-032 按最终下载件复验系统包版本、传递依赖和动态加载路径，逐项审查多许可选择和例外。环境变更后重采播放记录。
- D-042 发布负责人核实发布者身份和最终下载来源，说明系统包签名状态及本地策略限制，保留同批校验清单、SBOM、许可和重链接材料。正式下载件变化时重新绑定证据。
