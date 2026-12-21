# Arch 音频依赖复验（TF-P003，2026-12-21）

**D-032 仍阻塞发布。** 在 Arch 的 qt6-multimedia 6.12.1-1 上，仅枚举输出设备就足以引入 Qt Network。先验证独立输出适配能否从桌面完整依赖树移除这条路径，再确定 T10 后端。保留当前[发布门禁](../../docs/14-版本发布与兼容性设计.md#5-发布门禁)。

## 复验

在目标会话中安装 C++23 编译器、Qt 6 Multimedia 开发文件、pkg-config、binutils 和 glibc 工具。只传入可信的本地构建，ldd 会调用加载器。

```sh
pacman -Q qt6-multimedia
sha256sum build/release/toneferry_desktop
bash scripts/probe_arch_audio.sh build/release/toneferry_desktop
```

[探针](../../scripts/probe_arch_audio.sh)分别对传入的桌面程序和临时编译的最小程序检查 ELF 直接依赖及 ldd 解析结果，再检查各自实际解析到的 Qt Multimedia 库。只有最小程序会进入设备枚举，限时 10 秒。退出 0 仅表示采集成功。任一目标出现 `Qt Network PRESENT` 即说明该目标在加载时已引入 Qt Network。即使 ldd 未检出，正式包仍须复核运行期插件和动态加载。

## 结果和边界

在工作树基线 `7f05881` 使用主树已有 Release 文件，SHA-256 为 `49217fc4464f4f086239149692e64fb3900a47af03f61ba783a63c06c981bfab`。这是文件复验，未重新构建或确认该文件的源码提交。

| 输入 | 直接依赖（仅列两项 Qt 库） | ldd 解析 |
|---|---|---|
| toneferry_desktop | Qt6Multimedia | Qt6Multimedia、Qt6Network |
| QCoreApplication + QMediaDevices::audioOutputs，启用 --as-needed | Qt6Multimedia | Qt6Multimedia、Qt6Network |

两者的 `/usr/lib/libQt6Multimedia.so.6` 均直接需要 `libQt6Network.so.6`。当前 [Arch 输出目标](../../src/platform/arch/CMakeLists.txt)私有链接 Qt6::Multimedia，[输出实现](../../src/platform/arch/src/qt_audio_output.cpp)使用 QAudioSink。仅收紧链接可见性或加 --as-needed 无法解除上述传递依赖。后续探针应同时验证替代目标和完整桌面，避免遗漏其他链接路径。

**D-002 待原生实测。** 当前内核 6.18.58.1-microsoft-standard-WSL2，XDG_SESSION_TYPE 未设置，/dev/snd 仅有 timer。枚举得到 1 个输出，伴随 VDPAU 缺少 libvdpau_nvidia.so 的警告。未启动播放，未证明真实设备可用。移交原生 Arch 后需按 LINUX-01 记录桌面、显示和音频会话，复验默认设备重建、固定耳机断开暂停且不外放、重连及媒体键。

## 主控对照实验 · 直接使用 PipeWire

使用仓库私有虚拟输出，要求 PipeWire、WirePlumber、wpctl、D-Bus 和 libpipewire 开发文件。在仓库根执行，最后一条预期返回 1 且 submitted=0，超时 124 视为失败。

```sh
mkdir -p build
clang++ -std=c++23 notes/spikes/pipewire_output.cpp $(pkg-config --cflags --libs libpipewire-0.3) -o build/pw-probe
ldd build/pw-probe
dbus-run-session -- scripts/with_ci_audio.sh timeout 5 build/pw-probe
dbus-run-session -- scripts/with_ci_audio.sh timeout 5 build/pw-probe --missing
```

PipeWire 1.6.12，使用本地临时前缀的 WirePlumber。Clang 和 GCC 各自编译的[探针](pipewire_output.cpp)均提交 8 块 48 kHz 双声道 S16 静音并收到 drained。目标不存在时均得到 defined target not found，提交 0 块。Clang 探针的 ldd 未发现 Qt。只设 node.dont-fallback 时曾在提交首块后丢失目标，本次同时指定 node.dont-reconnect 和 node.dont-fallback。仍需验证播放中移除目标，不能据此推断耳机断开后无外放。

**建议先验证独立 PipeWire 适配器。** 现有 Arch 目标已经依赖 libpipewire。沿用 [IAudioOutput](../../src/core/audio/audio_output.cppm)，由[桌面入口](../../src/ui/desktop/app/local_playback_main.cpp)选择工厂，Core 不导入平台类型。先用 1～2 人日验证最小桌面链接、运行期加载和输出生命周期。比较路线包括继续使用系统 Qt（已复现阻塞）和单独维护 Qt 构建（需另验可构建性、插件兼容和更新成本）。若独立路线可行，再估算完整替换、设备时钟、短写、取消及关停成本。正式包须通过依赖与断网复验，本次未改变生产链接。

### TF-P003 播放中移除目标

按上文重新编译探针，执行 `notes/spikes/pipewire_disconnect.sh build/pw-probe`。脚本自行创建私有会话，需 pw-cli 和 pw-link。确认原默认节点为 toneferry_ci 后创建第二个虚拟输出 toneferry_backup。探针以 --continuous 连续提交静音，至少提交 8 块、检测到目标链接和备用端口后，仅移除原目标。

2026-12-21 复验，Clang、GCC 各连续运行三次通过。原链接撤销，流报告 defined target not found 并返回 1，备用输出成为默认。pw-link 事件未见备用输出建立链接。脚本要求以上条件全部成立才返回 0，超时作失败。两种编译器另验正常排空 8 块、启动时缺目标提交 0 块。

该结果只覆盖私有会话策略和静音探针。生产播放器的暂停回执、真实耳机拔出无外放与重连仍须按 T10 和 D-002 实测。

### 主控 · 完整桌面链接对照

2026-12-21，在 `8d4e721` 用 Clang Debug 和测试签名包完成对照。仓库根运行 `bash notes/spikes/desktop_audio_control.sh build/ci-offline/tests/support`。需要已初始化的子模块、离线夹具生成的 test-provider.zip 与 test-public-key.hex、私有 PipeWire 环境以及用户和网络命名空间。脚本只编译已提交的 HEAD，结束后清理临时源码与安装树。

[脚本](desktop_audio_control.sh)在临时树移除桌面目标对 Qt 音频适配器的链接，入口注入 Core 静音输出。第一次静音输出立即消费 PCM，第二首进度超过旧曲目定位断言的阈值。临时副本按帧数与采样率模拟消费耗时后，未改动的 [MPRIS 用例](../../tests/e2e/desktop_media.py)在隔离网络中通过。该等待仅用于测试，禁止用于生产音频线程。

[严格检查](../../tools/check_runtime_dependencies.py)未传豁免参数。安装的桌面、Worker、数据库工具直接及传递依赖通过，播放时桌面映射含 Qt Core、DBus、Gui、Widgets 与 FFmpeg，未见 Qt Multimedia 和 Qt Network。构建配置仍查找 Qt Multimedia，采样未覆盖全部动态插件。

**架构结论**：下一批优先在 Arch 层实现可独立选择的 PipeWire 输出，保留现有 Qt 路径作回归对照。先覆盖格式协商、有界写入、设备计时、暂停、停止和关闭，再接入路由切换。设备丢失须回到会话层处理，禁止固定输出自动切换到默认设备。只有实际后端的完整安装版通过依赖检查、断网播放和原生设备复验后才能解除 D-032 的发布阻塞。

## 第三批 · 原生 PipeWire 输出

2026-12-21，Linux 完整桌面预设新增 `TONEFERRY_DESKTOP_PIPEWIRE`，默认关闭。开启后[入口](../../src/ui/desktop/app/local_playback_main.cpp)直接装配[原生输出](../../src/platform/arch/pipewire_audio_output.cppm)，不做运行时后端回退。关闭后恢复原 Qt 工厂。构建环境仍需要 Qt Multimedia 开发包，用于 Qt 对照目标和已有专项测试。

在本地已生成离线测试夹具、可运行 WirePlumber 和用户命名空间的 Arch 环境复验。仅可使用测试签名，不分发该构建。

```bash
set -e
b=build/pw-desktop
fixture="$PWD/build/ci-offline/tests/support"
cmake --preset debug -B "$b" -DTONEFERRY_DESKTOP_PIPEWIRE=ON \
  -DTONEFERRY_LOCAL_PROVIDER_ARCHIVE="$fixture/test-provider.zip" \
  -DTONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY="$(cat "$fixture/test-public-key.hex")"
cmake --build "$b" -j4 --target toneferry_desktop toneferry-db toneferry_pipewire_tests
ctest --test-dir "$b" -R '^toneferry\.pipewire\.' --output-on-failure
prefix=$(mktemp -d)
cmake --install "$b" --prefix "$prefix" --component ToneFerryDesktop
export TONEFERRY_CI_PLAYBACK_LIBRARIES="$prefix/libs"
unshare --user --map-root-user --net -- dbus-run-session -- scripts/with_ci_audio.sh \
  python3 tests/e2e/desktop_media.py "$prefix/bin/toneferry" "$PWD/tests/fixtures/keyboard_seek.flac"
python3 tools/check_runtime_dependencies.py "$prefix/bin" --playback "$prefix/libs"
```

Clang Debug 安装版在私有虚拟输出上通过 MPRIS 用例及严格检查。链接和播放采样均有 libpipewire，未见 Qt Multimedia、Qt Network。Core 依赖审计通过。Clang 三轮、GCC 一轮通过[无服务和生命周期测试](../../tests/component/pipewire_audio_output.cpp)，覆盖立体声 F32、单声道 S16、短写、暂停保留、恢复排空、停止清空和重新打开。关闭后端开关的 Release 继续使用 Qt。配置缺少完整桌面时，显式开启会失败。

当前只支持系统默认输出，按回调消费估算时钟。设备枚举为空，固定路由返回 Unsupported。前一轮的双虚拟设备移除实验仅针对独立探针。真实设备枚举、默认设备切换、固定耳机丢失暂停与重连、正式包动态加载仍需复验，D-032 保持发布阻塞。

## 第四批 · 固定设备启动与移除

2026-12-21，仍需启用第三批的原生输出选项。现在 [LocalPlaybackSession](../../src/platform/arch/local_playback_session.cppm) 和 [CompositionRoot](../../src/core/application/composition_root.cppm) 启动接受 DeviceSelection。默认调用保持原行为，Fixed 失败直接撤销启动，不改选系统默认。桌面入口尚未传入固定选择。

[适配器](../../src/platform/arch/src/pipewire_audio_output.cpp)按 node.name 返回设备 ID，以 WirePlumber 的 default.audio.sink 标记默认设备。固定打开须唯一匹配，按本次 object.serial 连接并核对链接。名称在跨会话或设备配置变化后是否稳定仍需原生设备取证，不能作为永久硬件身份。

复用第三批的构建与 CTest 命令，另需 pw-cli、pw-link、pw-dump、stdbuf 和 Python 3。[固定路由用例](../../tests/component/pipewire_route.sh)在私有服务上先固定默认扬声器，再新建同一服务中的耳机。首轮未固定默认值，WirePlumber 改选新设备，未满足实验前提。修正后按如下顺序验证。

1. 枚举耳机并确认默认仍是扬声器，显式选耳机，等 PCM 消费推进再移除该节点。
2. 计时返回 AudioDeviceUnavailable，写入返回 DeviceUnavailable。独立打开缺失目标失败。重建同名设备，旧流仍拒写和启动。
3. 显式关闭并重新打开后消费恢复。监控期间未观察到流链接默认扬声器。Clang 连续五轮通过。

这里验证的是适配器拒写和显式重开。会话层目前沿用输出失败收尾，尚未验证中断暂停、保留播放位置后恢复、默认设备自动重建或真实耳机无外放。AUDIO-07/08 与 LINUX-01 保持待验。
