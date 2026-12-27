# S4-A1 本地播放输入与设备核对

2026-12-22，TF-P004。按 [第九批分工](19-并行开发计划.md#任务和责任)复核 dev 的 f122684 源码。运行证据来自现有 build/release（Release，TONEFERRY_BUILD_TESTS=ON），未重新构建，不能据此认定新包或正式候选通过。

## 原生 Arch 实机记录（2026-12-22）

**初版实机测试范围已确认。** 现有场景已满足初版需要，本轮实机测试到此结束，暂不增加场景。已知问题继续跟踪，未验证项保留原状态。2026-12-23 再次确认，追加实机验证暂缓，不阻塞首版发布。其他条件见[发布门禁](07-测试与验收文档.md#4-发布门禁)。

基线 `dev@b49f55c`，Arch Linux、KDE Plasma Wayland、PipeWire 1.6.12、WirePlumber。Debug 测试签名构建，桌面版临时安装到 `build/t10-arch/stage`。本轮仅记录，问题均未修复。以下路径相对本机 `build/t10-arch/`，清理构建目录会删除原始证据。

### T10 路由与听感

隔离路由及报告检查 8/8 通过。桌面版默认输出分别使用内置扬声器和 HUAWEI FreeBuds 6i，16 位 FLAC 分别播放 30 秒和 12 秒至自然结束，用户确认两端有声。最初低音量和近静音样例未听见，不计入出声通过。

两种路由由同一 PipeWire 会话测试程序采集。首轮跟随测试使用脚本默认的 0.1 倍振幅，用户只听到耳机，保留失败报告。复测和固定模式使用临时脚本 `normal-gbzEk4/scripts/check_pipewire_route.py`，仅将衰减改为原音量、4 秒渐入。未确定首轮听不到扬声器的原因。

| 本机报告 | 观测与判定 |
|---|---|
| `t10-m3pebich/route.json` | 路由通过，听感失败。扬声器、耳机、扬声器的进度分别为 298、11349、25514 ms。 |
| `t10-xkbf7bir/route.json` | 跟随默认输出通过。255、12287、31701 ms 依次连接扬声器、耳机、扬声器。用户确认切换符合预期。 |
| `t10-o1ycst28/route.json` | 固定耳机通过。7039 ms 断开并暂停，重连仍为 7039 ms，两阶段均无播放链接。显式恢复后 7081 ms，仅连耳机，16200 ms 自然结束。用户确认无漏音、无自播、曲尾正常。 |

后两份 manual 报告的路由与听感标志均为真，[双报告检查器](../scripts/check_t10_reports.py)通过。蓝牙节点实例从 2276 变为 3691，未提供硬件指纹，由用户确认同一副耳机。T11 桌面选择器、正式包和完整 LINUX-01 联合验收仍待验证。

### 桌面播放与待复测项

- **T08**。临时 GIO 关联可启动音渡，系统 FLAC 默认仍为 VLC。用户确认脚本单首、批量播放正常。队列共 6 条，末两条依次为慢速、原速。无参数重启保留顺序并选中末条原速，状态 Paused，手动播放有声。Dolphin 直接打开、窗口单实例复用和精确位置恢复未独立核实。
- **T09**。KDE 托盘暂停时 3775 ms 保持不变，恢复后同一队列项推进至 6613 ms，用户确认声音同步。实体媒体键未验证。已有 [T09-P2 快速连按](19-并行开发计划.md#第九批第九轮进度2026-12-22)仍待复测。上一首、下一首、暂停、继续、拖动均由用户确认正常。另见[两项 UI 问题](18-桌面UI组件审查.md#原生桌面实机反馈2026-12-22)。
- **24 位 FLAC 播放异常，待定级**。用临时关联打开 44.1 kHz 双声道 24 位样例 `quiet.flac`（40 秒）和 `short24.flac`（12 秒），MPRIS 显示 Playing，采样位置持续为 0，CanSeek 为 false。同源 16 位 `s16.flac` 可推进、暂停、恢复和停止。当前[解码器](../src/platform/ffmpeg/src/local_flac_decoder.cpp)要求 S16，状态未反映失败的原因待查。复测时核对解码结果、桌面提示与 MPRIS，支持的输入应推进，不支持的输入应明确报错。

## T11 安装版复验步骤（2026-12-23，待执行）

TF-P006。以下步骤留作后续复验，首版暂不执行。沿用[本地音源交付检查点](07-测试与验收文档.md#本地音源交付检查点)，不改变上轮实机结论。本机为 WSL2，`/dev/snd` 仅有 `timer`。以下步骤留给原生 Arch、PipeWire、WirePlumber 和独立测试账号。记录提交号、安装包 SHA-256、桌面环境、输出节点、样本格式和听感。用同一安装包与同一份测试配置完成重启前后对照，每次重启先确认旧进程已退出。

1. **T08／T09 入口。** 用 Dolphin 的“打开方式”选择[安装入口](../src/ui/desktop/app/toneferry.desktop.in)打开双声道 16 位 FLAC，再打开另一首。核对原窗口复用、进程号不变和当前队列项。用实体媒体键暂停、继续，核对暂停后位置稳定，恢复后同一项有声且位置推进。快速连按另记成功次数、总次数和错误。隔离测试 `toneferry.desktop.installed_open`、`installed_open_playback`、`installed_media_control` 覆盖程序入口与总线，实体操作单独记录。
2. **T11 跟随。** 以系统默认扬声器启动，用键盘进入“设置 → 设备”。选跟随系统默认，等待保存成功，退出并重启。播放时将默认输出切至耳机再切回，逐段核对 PipeWire 播放链接、进度和声音。分别记录保存策略、打开时设备和实际输出，打开时的名称只证明启动结果。
3. **T11 固定。** 保持扬声器为系统默认。播放中改选非默认耳机，确认提示重启生效，当次输出不变。重启后确认选择保留，播放仅连接耳机。持续监视链接，断开耳机应暂停保位且全程无外放。重连同一设备应保持暂停，显式继续后仅耳机有声，进度继续推进，曲尾正常。若重启时耳机缺席，确认未回退外放，能在设置中改回跟随并重启恢复。
4. **T11 保存失败。** 在隔离测试配置中先保存跟随，使用测试替身拒绝下一次固定设备写入。核对失败提示、选中值恢复和重启仍跟随。解除拒写后重试，核对成功提示和重启后的实际链接。保留失败截图或断言记录，避免修改真实用户数据权限。
5. **UI-08／UI-14。** 在 960×600、200% 字号下切换中英文、三种主题及系统外观。用 Tab、方向键、确认和取消操作选择器，核对焦点可见、取消不写入、读屏能辨认设备和保存结果。记录截断、失焦及缺失播报。

## 从播放引用到解码

插件只交回 Host 签发的 PlaybackRef。查询命中或持久化条目 ID 不能直接开流。选播须重新确认授权并获取本次操作的引用。

1. [LocalMediaHost](../src/core/plugin/src/local_media_host.cpp) 在打开前和交付前两次验证操作有效性、Provider、操作 ID、会话、播放代次及父子引用有效期。若撤权或取消先于最终检查生效，丢弃已开的流。已经交付的流有独立的取消路径，不能把引用失效当作已停止输出。
2. [Arch 适配器](../src/platform/arch/src/local_file_host.cpp) 按资产加载宿主记录，用 openat2 禁止符号链接并复核文件身份。替换文件后应拒绝重开。路径、描述符留在宿主。
3. [FFmpeg 适配器](../src/platform/ffmpeg/src/local_flac_decoder.cpp) 用自定义 AVIO 从受控字节流读取，指定 FLAC 解复用器。JS 无须获得路径或设备权限。

| 输入或操作 | 当前判定与回归预期 |
|---|---|
| [预览样例](../assets/audio/sample.flac)，16 位双声道 44.1 kHz，79380 帧 | 用作 B1 首播正例。独立安装后断网播放，确认实际输出及曲终 |
| 原生 FLAC，解码帧为交错 S16、单声道或双声道，采样率为正 | 允许进入输出协商。附带封面不应改变 PCM。非零定位要求流可定位 |
| 解码输出为 S32 或多于两声道 | 返回 Unsupported，不能交付不支持的帧。随后在同进程重试正例，见 [RAL-DEC-03](../tests/component/flac_unsupported.cpp) |
| MP3、AAC、其他容器 | 当前专用解码路径不承诺支持。B4 逐项核对导入、解码、定位、错误恢复后再列入发布范围 |

## 设备和运行库

- D-002 待验。当前环境 /dev/snd 仅有 timer，pw-cli ls Node 仅见 Dummy-Driver、Freewheel-Driver，无 Audio/Sink。B5 在原生 Arch 记录默认输出、固定输出及可拔插耳机的设备标识与协商格式。拔出后检查暂停和位置保留，固定设备缺失时不得静默切换，重连后显式恢复并核对帧消费。
- [D-032](10-设计决策与缺口清单.md) 仍阻塞发布。桌面二进制 SHA-256 为 `5bbe3a364602d113a73a9dbff0775235748566d92952de2e1f18108bc82060d7`。readelf -d 确认桌面直接需要 libavformat.so.63、libavcodec.so.63、libswresample.so.7、libQt6Multimedia.so.6，后者直接需要 libQt6Network.so.6。ldd 确认两项 Qt 库均解析到 /usr/lib。此证据只说明依赖关系。B4 比较隔离输出路线，按[发布门禁](14-版本发布与兼容性设计.md#5-发布门禁)在正式包复核依赖闭包及启动、播放、设备切换期间动态加载的库。

## 本轮回归

以下两组分别通过 8/8 和 11/11，覆盖撤权与迟到交付、引用期限、取消、短读、定位、重采样和输出错误。未执行 RAL-DEC-03 专项、安装首播或实机拔插。复查调用链和断言未发现新增 P0/P1。

```sh
ctest --test-dir build/release -R 'LocalMediaHost|playback references cannot|quickjs.a playback reference|quickjs.cancelling a local provider' --output-on-failure
ctest --test-dir build/release -R 'local FLAC|RAL-RACE-01' --output-on-failure
```

## A2 期间的 B4 依赖对照

2026-12-22，复用现有产物，将 round28-offline 安装至独立临时前缀。安装版桌面 SHA-256 为 `1d2140d7e3e21615b6c345429d95c486b37e93fbdde85048e7bef30ce418c1f9`，Release 摘要与上文一致。两套缓存均开启测试和 TONEFERRY_BUILD_QT_AUDIO_OUTPUT，关闭 TONEFERRY_DESKTOP_PIPEWIRE。

| 检查对象 | 配置与结果 |
|---|---|
| 安装目录 bin/toneferry_desktop | Debug，TONEFERRY_REQUIRE_OFFLINE_ACCEPTANCE=ON。18 个直接依赖，ldd 解析出 167 个不同库名 |
| build/release/toneferry_desktop | Release，TONEFERRY_REQUIRE_OFFLINE_ACCEPTANCE=OFF。直接依赖和 ldd 库名集合均与安装版相同 |
| 安装目录 bin/toneferry_quickjs_startup_worker 和 bin/toneferry-db | ldd 分别解析出 17 和 7 个不同库名，均未见 Qt Multimedia 或 Qt Network |

两个桌面程序均直接依赖 libpipewire-0.3.so.0 和 libQt6Multimedia.so.6，后者仍引入 libQt6Network.so.6。上述对象均无缺失库。复验命令如下，库名按 ldd 含箭头的行去重统计。

```sh
prefix=$(mktemp -d)
cmake --install build/round28-offline --prefix "$prefix"
for exe in "$prefix"/bin/toneferry_desktop "$prefix"/bin/toneferry_quickjs_startup_worker "$prefix"/bin/toneferry-db build/release/toneferry_desktop
do
    sha256sum "$exe"
    readelf -d "$exe" | grep NEEDED
    ldd "$exe" | awk '/=>/ {print $1}' | sort -u
done
readelf -d /usr/lib/libQt6Multimedia.so.6 | grep NEEDED
```

**B4 判断。** 当前两套配置均无法通过 D-032。离线验收开关和 PipeWire 库的存在都不足以证明隔离成功。B1 通过后优先对照仅使用 PipeWire 且移除 Qt Multimedia 链接的安装版，核对默认和固定路由、断开恢复、格式转换及不支持输入后的继续播放。若需更换发布后端或自建 Qt，单列维护成本并重估。此次仅检查 ELF 和加载器解析结果。正式候选须重新固定摘要，核对上述依赖并采集启动、首播及设备切换期间各进程的实际加载记录，含按需加载模块，确认无 Qt Network 后再评估解除阻塞。

## B4 第三轮独立 PipeWire 安装版

Linux 桌面开启 `TONEFERRY_DESKTOP_PIPEWIRE` 时可独立关闭 `TONEFERRY_BUILD_QT_AUDIO_OUTPUT`。两个后端复用 Core 输出缓冲和 PipeWire 编译选项，桌面入口只装配选中的工厂。保留原 Qt 默认配置。双开可继续编译 Qt 对照目标。独立样例预览依赖 Qt Multimedia，此处保持关闭。

本轮使用 Clang Debug、测试签名 1.0.0 和私有 PipeWire 虚拟设备。以下命令在仓库根运行，需可用的 WirePlumber、wpctl、D-Bus 和用户及网络命名空间。

```sh
set -e
b="$PWD/build/s4-pipewire"
prefix="$b/native"
fixture="$PWD/build/round28-offline/independent-provider"
mkdir -p "$b"
cmake --preset debug -B "$b" -DTONEFERRY_DESKTOP_PIPEWIRE=ON \
  -DTONEFERRY_BUILD_QT_AUDIO_OUTPUT=OFF -DTONEFERRY_BUILD_SAMPLE_PREVIEW=OFF \
  -DTONEFERRY_BUILD_TESTS=ON -DTONEFERRY_REQUIRE_OFFLINE_ACCEPTANCE=OFF \
  -DTONEFERRY_LOCAL_PROVIDER_ARCHIVE="$fixture/local-provider.toneplugin" \
  -DTONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY="$(cat "$fixture/test-public-key.hex")" \
  -DTONEFERRY_EXPORT_DEPENDENCY_AUDIT=ON --trace-expand --trace-format=json-v1 \
  --trace-redirect="$b/core-audit-trace.jsonl"
python3 tools/check_core_dependencies.py "$b"
cmake --build "$b" -j4 --target toneferry_desktop toneferry-db toneferry_pipewire_tests toneferry_pipewire_session_tests
ctest --test-dir "$b" -R '^toneferry\.pipewire\.' --output-on-failure
cmake --install "$b" --prefix "$prefix"
python3 tests/e2e/desktop_open.py "$prefix/bin/toneferry" "$PWD/assets/audio/sample.flac"
unshare --user --map-root-user --net -- dbus-run-session -- scripts/with_ci_audio.sh \
  python3 tests/e2e/desktop_open.py "$prefix/bin/toneferry" "$PWD/assets/audio/sample.flac" --playback
export TONEFERRY_CI_PLAYBACK_LIBRARIES="$b/playback.libs"
unshare --user --map-root-user --net -- dbus-run-session -- scripts/with_ci_audio.sh \
  python3 tests/e2e/desktop_media.py "$prefix/bin/toneferry" "$PWD/tests/fixtures/keyboard_seek.flac"
python3 tools/check_runtime_dependencies.py "$prefix/bin" --playback "$b/playback.libs" > "$b/audit.log"
if grep -E 'Qt6(Network|Multimedia)' "$b/audit.log"; then exit 1; fi
```

- 桌面 SHA-256 为 `77f5bdb4c00b4cc2745eb317f8210fc34ce2abb6987f4bfd042b7bcd7c7bf94e`。安装包内 local-provider.zip 与独立输入摘要同为 `42af65eb34375568e1b3f46f6f2e1fc05c3011d076b02dcdc18481f08348c88f`。
- 全新配置未生成 Qt 音频目标，build.ninja 无 Qt6Multimedia 引用。Core 依赖审计通过。PipeWire 无设备、生命周期和固定路由移除 3/3 通过。安装版普通打开、断网打开并播放、断网 MPRIS 均通过。纯 PipeWire 配置未运行依赖 Qt 对照目标的 FIRST-01 和 LOCAL-01。
- 三个安装程序通过无豁免的运行库检查，直接依赖、传递依赖及桌面播放采样的 170 条库名中均未见 Qt Multimedia 或 Qt Network。系统 FFmpeg 配置下仍见 libcurl、libgnutls、libssh 和 libssh2，须另行复验精简解码依赖。当前仅确认本次构建消除了 Qt 引入的网络库，D-032 正式包复验与 D-002 实机验证保留。

## B4 本地专用构建与格式实测

2026-12-22，按本地音源暂不需要网络库的要求，采用原生 PipeWire 和 [FLAC 专用 FFmpeg 9.1](../scripts/build_local_ffmpeg.sh)。仅启用 FLAC 解复用器、解析器和解码器，关闭网络、协议和自动探测，用自定义 AVIO 从授权流读取。准备源码时使用的下载工具不随应用安装。静态库升级需更新源码摘要、重建并复跑边界检查。预留 1～2 人日复核正式包的维护流程、许可证材料和可重新链接交付物，许可条件及设备适配变更另估。

- [严格离线构建](07-测试与验收文档.md)保留 Qt 音频对照测试，安装入口使用原生输出。Arch Debug，测试签名 1.0.0，429/429 通过。独立关闭 Qt 音频的[本地安装步骤](../plugins/local_file/README.md#桌面-alpha)另跑 392/392，FIRST-01 和 LOCAL-01 仅在前述严格配置执行。Clang 23.1.7 初次编译纯 PipeWire 测试时崩溃，测试目标沿用桌面编译选项后重建通过。
- 纯 PipeWire 安装版桌面 SHA-256 为 `c62148e795d8721e6f7333b61bb1ec0f295d04fb1bf87210812ba5d58794e67c`。两套安装版均通过 `--local-only` 直接、传递依赖与播放采样检查。私有 PipeWire、网络命名空间和离屏 Qt 环境下各采到 63 个库名，未见 Qt Network、Qt Multimedia、libcurl、libssh 或 libsrt。保留 D-032 正式候选及设备切换采样，不将此结论外推到普通系统 FFmpeg 构建。
- 按 [RAL-DEC-02/03](22-本地音频系统测试方案.md#ral-dec-02-与-ral-dec-03-复跑) 在 `build/s4-offline` 运行 `scripts/check_flac_boundaries.py`。证据目录 `ral-boundaries-ytsdavru`，7 个样本的解码与桌面两层共 14 项通过。

| CELLAR | 输入 | 观察结果 |
|---|---|---|
| 50、56 | S16 双声道，含大图或 JPG | 成功解码、启动输出 |
| 28、33、37 | 解码输出为 S32 | Unsupported，零帧交付，同进程重播正常 |
| 41、43 | S16 六或八声道 | Unsupported，零帧交付，同进程重播正常 |

此路线仅覆盖首版 FLAC。新增编码格式须显式评审解码组件、依赖清单和恢复证据。

## B5 第四轮固定输出中断与恢复

2026-12-22，私有 PipeWire 会话、WirePlumber 策略和两个虚拟输出。[会话回归](../tests/component/pipewire_playback_session.cpp)经测试签名音源、Worker、受控 FLAC 输入和真实 PipeWire 适配器播放。[路由脚本](../tests/component/pipewire_route.sh)只在私有服务内移除设备，固定阶段持续监视链接，随后单独验证跟随模式。

| 触发与操作 | 结果 |
|---|---|
| 固定耳机播放超过 200 ms 后移除。设备仍缺失时继续一次，再创建同名输出 | 暂停并报告 AudioDeviceUnavailable，重试失败保留已消费位置。同名输出重现后仍暂停，明确继续后位置前进。固定阶段未出现默认输出链接 |
| 固定输出已打开，在首帧之前移除设备，再打开临时曲目 | 修复前进入 Failed（P2）。[会话](../src/platform/arch/src/local_playback_transport.cpp)现在暂停于零，保留本次选择。明确继续时重新验权，从头播放，不提交缺少时间线的定位请求 |
| 两台设备存活时切换系统默认，随后移除新的默认输出 | WirePlumber 将播放链接迁至所选设备，移除后回到剩余默认设备。两次变化后均继续播放，位置各前进超过 250 ms |

在已配置本地专用 FFmpeg 的构建目录执行以下命令。两套配置均启用测试，使用本地 WirePlumber 前缀。严格离线目录的 4 项路由测试连续 3 轮通过，纯 PipeWire 目录另跑 4/4 通过。Qt 对照目标中的模拟设备测试 2 例 404 条断言通过，覆盖暂停后拔出、保存断点及错误分类。

```sh
b=build/s4-offline
cmake --build "$b" -j4 --target toneferry_pipewire_tests toneferry_pipewire_session_tests toneferry_desktop_local_playback_tests
ctest --test-dir "$b" -R '^toneferry\.pipewire\.' --repeat until-fail:3 --output-on-failure
QT_QPA_PLATFORM=offscreen QT_STYLE_OVERRIDE=Fusion "$b/toneferry_desktop_local_playback_tests" 'fixed output timing*,RAL-RACE-07*'
```

**仍待验。** 当前默认输出依赖 WirePlumber 迁移，尚未验证应用层主动重建新播放代次及重建失败处理。D-002 需在原生 Arch 验证实体耳机拔出、扬声器静音、同设备重新识别、显式恢复、实际曲尾和 MPRIS 状态。虚拟链接只能证明本次图中没有默认外放路由。

## T10 第五轮设备证据采集

2026-12-22，新增[路由采集脚本](../scripts/check_pipewire_route.py)。它调用[原生 PipeWire 会话测试](../tests/component/pipewire_playback_session.cpp)，使用测试签名 JS 包和项目样例。测试在临时目录以 FFmpeg 将样例振幅降至原来的十分之一并重复，避免拿静音定位夹具做听感验证。脚本只读取设备图和链接，不更改系统默认值、系统音量或真实节点配置。自动切换和虚拟节点操作仅在[私有测试服务](../tests/component/pipewire_route.sh)内执行。

### 在原生 Arch 上复跑

准备 PipeWire、WirePlumber、Python 3.11 以上、FFmpeg 命令行工具、可拔插耳机和独立的默认输出。关闭其他 ToneFerry 播放会话。已有 B4 构建时沿用其目录。新环境装好项目构建依赖后可用下方独立 Debug 配置，测试程序自行生成临时测试签名，无需正式公钥。先只读枚举，再把示例中的名称换成实际非默认耳机的完整 `node.name`。

```sh
b=build/t10-arch
cmake --preset debug -B "$b" -DTONEFERRY_DESKTOP_PIPEWIRE=ON -DTONEFERRY_BUILD_QT_AUDIO_OUTPUT=OFF
cmake --build "$b" -j4 --target toneferry_pipewire_session_tests
python3 scripts/check_pipewire_route.py "$b/toneferry_pipewire_session_tests" --list
```

#### 跟随系统默认输出（第八轮）

保持扬声器和耳机同时在线，分别调至安全音量。先将扬声器设为系统默认输出，确认 `--list` 显示扬声器为 `default`、耳机为 `fixed candidate`。提前打开系统声音设置，测试期间不拔插设备。

```sh
python3 scripts/check_pipewire_route.py "$b/toneferry_pipewire_session_tests" --follow '耳机的 node.name'
```

1. 输入 `play`，确认样例从默认扬声器播放。
2. 按提示在 **25 秒内**手动将系统默认输出切到耳机，确认声音转到耳机、扬声器停止播放。只切换系统默认输出，勿单独移动应用音频流。
3. 收到下一次提示后，在 **25 秒内**切回原默认扬声器，确认耳机停止播放、扬声器接续播放。两次切换都应保持进度，无重播或意外停播。
4. 仅在听感符合预期时输入 `yes`。保存测试程序旁的 `t10-*/route.json`，核对 `mode` 为 `manual`、`policy` 为 `follow`，且 `route_passed` 和 `listening_confirmed` 均为 `true`。中途失败时记录异常，保留已有报告并手动恢复原默认输出。

跟随模式在三个稳定阶段检查默认节点、两端身份、播放链接与进度。切回后继续播放至少约 2 秒再结束。快照不能排除切换瞬间的短暂异常，请另记听到的停顿、重播或双路出声。

#### 固定耳机断开与显式恢复

重新运行 `--list` 核对耳机名和独立默认输出。此用例保持系统默认扬声器可用，拔出固定耳机后应暂停，禁止转向扬声器。

```sh
python3 scripts/check_pipewire_route.py "$b/toneferry_pipewire_session_tests" --device '耳机的 node.name'
```

1. 核对输出和安全音量，输入 `play`。约 16 秒的样例开始后按提示拔出耳机，记录默认扬声器有无漏音。等待提示再插回同一设备。
2. 设备名称须唯一且与原选择相同，PipeWire 实例编号须变化。若可取得硬件序列号或总线路径，则比对其摘要。若设备仅切换端口而原节点仍存在，此用例不能判定为节点拔插成功。无硬件标识时须人工核实设备身份。
3. 确认同名新实例未自播、扬声器无声后输入 `resume`，检查从原位置继续，听到自然曲尾再输入 `yes`。任一步异常均保留报告并停止确认。脚本检测旁路链接，物理漏音和尾帧完整性仍须由人判断。

每次运行在测试程序旁新建 `t10-*/route.json`，记录 UTC、模式、程序及输入摘要、设备名称摘要、实例变化、各阶段位置、链接目标及听感确认。报告中的 `route_passed` 仅表示采集的链路和会话检查通过。仅人工模式可填写 `listening_confirmed`。

### 蓝牙耳机与双报告复核

使用同一测试程序和同一副耳机跑上述两项。先确认耳机与扬声器是两个独立输出。固定模式按提示断开蓝牙连接或关闭耳机电源，无须取消配对。收到重连提示后在 60 秒内连接原耳机。切换音频配置后若节点改名或没有消失，保留失败报告和操作记录，不把它当作同名重连成功。无硬件摘要时需要人工确认身份。

将两次打印的文件路径传给[报告检查器](../scripts/check_t10_reports.py)，顺序不限。

```sh
python3 scripts/check_t10_reports.py "$follow_report" "$fixed_report"
```

该命令只读核对人工确认、程序与设备摘要、阶段顺序、链接和进度。虚拟运行、不同程序、两份相同策略、确认缺失或路由矛盾均失败。报告一致仅说明所记录的字段相符，仍需结合实际听感判定。若两次使用了不同设备或程序，应分开评审。

### 私有设备回归

第八轮增加 `toneferry.pipewire.follow_evidence`，在私有服务中切换两次默认输出。虚拟设备结果不能代替两项实机听感确认。

```sh
cmake --build "$b" -j4 --target toneferry_pipewire_tests toneferry_pipewire_session_tests
ctest --test-dir "$b" --no-tests=error -R '^toneferry\.pipewire\.' --output-on-failure --repeat until-fail:2
```

第五轮 Clang Debug 启用测试，5 项连续两轮通过，共 24.68 秒。证据目录为 `t10-jf0pgi0f` 和 `t10-d_ghlqjt`。两次均观察到虚拟耳机实例从 51 变为 75。断开与重现时均为 298 ms，无播放链接，明确继续后观察到 361 ms，最后一条播放位置为 7200 ms，随后会话正常结束。监视器记录到的 4 次输出链接添加均指向测试耳机。听感字段保持空值。

本机 PipeWire 只读枚举结果为 0 个输出节点。WSLg 的 PulseAudio 默认输出为 `RDPSink`，实测可写入 100 ms 静音。设备页和 `--list` 无法取得设备名时，仅在 `PULSE_SERVER` 指向 `/mnt/wslg/PulseServer` 的 WSLg 环境暂显 `default`。其他环境显示“没有”（英文界面为 None）。此占位名不作为固定设备 ID，枚举不到输出时仍不能执行固定路由测试。实机 D-002、T10、LINUX-01 和正式包实际音频路径均保留待验。此入口不覆盖设置选择器、MPRIS 或硬件精确排空。

### T10 第六轮只读复验（2026-12-22）

在 WSL2 上，`/dev/snd` 仅有 `timer`，`pw-dump -N` 返回 0 个 Audio/Sink。当前 `PULSE_SERVER=unix:/mnt/wslg/PulseServer`，`--list` 输出 `default`。本轮未打开播放流。

运行 `python3 tests/architecture/test_pipewire_route.py` 通过 3 项。空列表、缺少工具、超时和无效 JSON 均按端点显示占位，路径后缀相似的端点不匹配。真实节点优先。空列表下指定 `--device default` 被拒绝，缺少工具时固定路由保留错误。D-002 仍需在原生 Arch 上按上述步骤核验耳机身份、无外放和显式恢复，T11 继续等待。

## WSLg 输出回归

2026-12-23 在 WSLg 复现普通 Release 启动返回 Unsupported。音源已验签，Qt PulseAudio 输出受既有断连保护限制。WSLg 的 RDPSink 可用，同时 PipeWire 只有驱动节点。修复后 `host.start` 返回 Ok。普通桌面和整目录版均通过静音 FLAC 播放、进度、暂停、定位、切歌、停止及重启检查。测试未判断实体听感。

在 WSLg 默认环境配置 `release` 并构建后执行以下命令。组件测试使用静音 PCM。桌面测试需要 ffmpeg、Bubblewrap 和 D-Bus，会在私有挂载中只断开测试程序自己的 WSLg 连接，要求播放由 Playing 变为 Stopped，退出成功。未改动系统音频服务。

```sh
ctest --preset release -R 'toneferry[.](wslg[.]output|desktop[.]wslg_audio|desktop[.]local_playback[.]startup_ux)$' --no-tests=error --output-on-failure
```

普通 Release 429 项启用测试通过，FIRST-01 和 LOCAL-01 在此预设禁用。官方 PipeWire 预设另跑 6 项通过，含上述两项。没有采用静音后端替代缺失的设备。
