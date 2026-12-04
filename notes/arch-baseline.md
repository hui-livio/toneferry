# Arch Linux 实施基线

**记录日期：** 2026-12-01
**用途：** ToneFerry V0.2 本地 Arch Preview 的开发与验收环境基线
**状态：** 开发环境记录完成；目标 Arch 实机与真实设备验收仍待 D-002 / LINUX-01

## 1. 当前开发环境

| 项目 | 当前值 | 状态 |
|---|---|---|
| 操作系统 | Arch Linux rolling | 已记录 |
| 内核 | 6.18.54.1-microsoft-standard-WSL2 | 观察环境，不等同于原生 Arch |
| 架构 | x86_64 | 已记录 |
| 运行环境 | WSL2 / WSLg | 观察环境 |
| 显示服务器变量 | `DISPLAY=:0`、`WAYLAND_DISPLAY=wayland-0` | 已记录 |
| `XDG_CURRENT_DESKTOP` | 未设置 | 目标桌面待确认 |
| `XDG_SESSION_TYPE` | 未设置 | 目标会话待确认 |

当前环境可用于编译和部分音频预览，但不能单独作为 V0.2 的 Arch 发布验收环境。

## 2. 音频环境

| 项目 | 当前值 | 状态 |
|---|---|---|
| 音频服务入口 | PulseAudio 协议，`unix:/mnt/wslg/PulseServer` | WSLg 观察环境 |
| PulseAudio 服务 | 17.0-25-gc3305 | 已记录 |
| PipeWire Core | 1.6.12 | 已记录；当前用户会话可见 |
| 默认输出 | `RDPSink` | WSLg 观察设备 |
| 默认格式 | `s16le`、双声道、44100 Hz | 已记录 |
| 设备断开场景 | 尚未验证 | V0.2 门禁 |
| 固定耳机/固定设备 | 尚未配置 | D-002 待确认 |

当前环境的 `RDPSink` 只适合技术预览和自动化观察。Qt 音频探针已经验证 Qt 可提交 PCM，但仍需在目标原生 Arch 音频会话和实际设备上重跑，并记录设备路由变化。

## 3. 桌面与 D-Bus

- 目标桌面环境：待确认。
- 显示服务器：待确认 Wayland/X11 发布基线。
- MPRIS 测试工具：当前未确认安装；可使用 `busctl --user` 和后续专用测试脚本。
- 当前用户总线可访问 `org.freedesktop.DBus`；MPRIS 实际导出和控制尚未实现。
- 单实例转发依赖用户会话 D-Bus，但主实例互斥仍由数据目录锁保证。

## 4. 已验证的开发依赖

| 依赖 | 当前值 | 备注 |
|---|---|---|
| FFmpeg libavcodec | 63.24.100 | 已通过依赖探针；生产容器/流式解码仍待实现 |
| FFmpeg libavutil | 61.19.100 | 已通过依赖探针 |
| Qt | 6.12.1 | `qt6-base`、`qt6-multimedia` 可用 |
| SQLite | 3.54.1 | 系统包 `sqlite 3.54.1-1` |
| QuickJS-NG | 2026-12-04 在本次开发机以 `pacman -Q quickjs-ng` 确认系统包 `0.18.0-1`，提供 `/usr/bin/qjs` | 从空构建目录运行 `cmake --preset quickjs`，自动找到 `qjs_DIR=/usr/lib/cmake/qjs`。该配置构建成功，CTest 通过 249 项，两项离线占位禁用。运行时能力和边界见[启动检查](spikes/quickjs-runtime.md)。 |

插件 Manifest 使用 Iguana 头文件。CMake 优先查找系统头文件，也可通过 `TONEFERRY_IGUANA_INCLUDE_DIR` 指定包含 `iguana/json_reader.hpp` 的目录。配置时会用候选头文件试编译 Manifest 读取器；缺少所需 API 时，自动使用已初始化的锁定子模块。使用仓库锁定版本时，先执行 `git submodule update --init third_party/iguana`，再运行 `cmake --preset debug`。

依赖获取遵循 D-035：系统包优先；需要项目自建的源码依赖使用锁定的 Git submodule；常规 CMake 配置不自动下载。

## 5. V0.2 验收环境待补齐

以下项目完成前，不宣布 `LINUX-01` 或 V0.2 Arch 发布门禁通过：

- 一台原生 Arch Linux 主开发/验收设备；
- 目标桌面环境和显示服务器；
- PipeWire/PulseAudio 会话配置；
- 默认输出设备；
- 固定耳机或固定音频设备；
- 设备断开和恢复操作步骤；
- MPRIS 控制与观察工具；
- 全新用户目录和安装包验证脚本；
- 在候选 Arch 安装包的干净环境复验 QuickJS-NG 运行时依赖。

## 6. 更新规则

每次更换主开发/验收环境、音频后端或 QuickJS-NG 安装来源时，更新本文件；若能据此确认 D-002 或依赖选择，再在[决策台账](../docs/10-设计决策与缺口清单.md)记录日期和证据。
