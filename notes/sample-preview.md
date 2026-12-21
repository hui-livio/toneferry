# 离线样例播放预览

本程序用于验证[单人实施计划中的 MOD-07 样例预览](../docs/17-实施计划与任务拆分.md#51-按模块迁移排期)，目标是点击播放样例后出声。这个独立预览程序不是 V0.2 安装包，不替代 `FIRST-01` 或 `LOCAL-01`。

## 构建和运行

在现有 Core 构建依赖之外，预览需要系统提供的 Qt 6（Widgets、Concurrent、Multimedia，最低 6.2）、FFmpeg 开发库（`libavformat`、`libavcodec`、`libavutil`）和 `pkg-config`。Arch 上额外准备 `qt6-base`、`qt6-multimedia`、`ffmpeg` 和可用的 Qt 音频后端。预设使用现有 C++23、Ninja 和 Catch2 配置；纯运行预览时也可配置 `-DTONEFERRY_BUILD_TESTS=OFF`。默认 Core 构建不启用 `TONEFERRY_BUILD_SAMPLE_PREVIEW`，不查找 Qt 或 FFmpeg；所有预设都不会下载源码依赖。

```bash
cmake --preset sample-preview
cmake --build --preset sample-preview --parallel
ctest --preset sample-preview
./build/sample-preview/toneferry_sample_preview
```

在窗口内点击 **Play bundled sample**。播放完成或失败时按钮重新可用；没有可用的默认设备时显示错误，不降级成 Null 输出。`--play-once` 走同一个按钮回调。预览会在样例后追加 1 秒静音，等 Qt 报告已处理到这段静音的末尾（允许一帧的舍入误差）且已过相应播放时长，再走正常停止；失败或关闭时才立即丢弃缓冲。这个有界保护不是硬件播放指针，不能替代人工确认。若后端连续 2 秒没有处理进展，预览会报错，不误报播放完成。

```bash
./build/sample-preview/toneferry_sample_preview --play-once
# 只验证程序内嵌的样例，不初始化图形或音频设备。
./build/sample-preview/toneferry_sample_preview --check-sample
```

## 当前边界

- 音频来自编译进可执行文件的 [原创 FLAC 样例](../assets/audio/README.md)，没有网络、账号、本地文件选择或插件入口。
- 后台线程用 FFmpeg 的内存 AVIO 解封装并解码，拒绝额外 I/O；输入最多 1 MiB，PCM 最多 5 秒。预览只支持 44.1 kHz 双声道 S16，与生产流式解码接口分开。
- Qt 线程以 `QAudioSink` 从有界内存缓冲读取 PCM；不在 UI 线程解码或打开媒体文件。这条临时输出路径不实现生产 `IAudioOutput` 的短写、选路、设备热插拔或播放取消契约。
- 无设备的 CTest 覆盖真实 FLAC 解码、完整且非静音的 PCM、截断和非 FLAC 输入拒绝；`toneferry.sample.embedded_resource` 另外运行预览程序的 `--check-sample`，复用播放时的内嵌资源路径和解码入口。两者都不尝试打开音频设备，不替代 `FIRST-01`。

## 验证记录（2026-12-01）

- Arch Linux 用户空间、WSLg/PulseAudio `RDP Sink`：同一点击路径完成后台解码，Qt 报告处理完样例。使用隔离网络命名空间和本地 Unix 音频套接字重复执行成功。人为指定不可用的音频端点后，程序报告无默认设备并返回非零。
- 用户在开发预览中通过耳机确认听到样例。该结果独立于后端处理进度，不等于在最终 Arch 桌面通过正式验收。
- 隔离网络下，默认 PulseAudio 缓冲和请求 300 / 500 ms 缓冲时均正常完成；请求 1000 ms 时当前 RDP 后端不再推进，预览明确报错，不将后端停滞视为成功。
- 官方签名本地 Provider、受控文件流和目标 Arch 设备上的完整验收仍待后续任务。
- win10 WSLg 平台 archlinux 确定能听到输出音频
