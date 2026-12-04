# FFmpeg、QuickJS-NG、Qt 音频与 SQLite 依赖验证

**验证日期：** 2026-12-01（FFmpeg、QuickJS-NG、Qt 音频）；2026-12-03（SQLite）

**任务范围：** [S0 决策、环境与技术 Spike](../../docs/17-实施计划与任务拆分.md#s0决策环境与技术-spike)。探针不替代生产模块或发布验收。

## 构建与执行

探针位于 [`tools/spikes`](../../tools/spikes)，是独立的 CMake 工程。各选项默认关闭，主工程和既有 CI 不依赖这些探针。默认 CI 仍检查探针的代码格式；使用主工程编译数据库的 clang-tidy 步骤不扫描 `tools/spikes/`。Arch 环境下按需准备 `ffmpeg`、`quickjs-ng`、`qt6-base`、`qt6-multimedia` 和可用的 Qt Multimedia 音频后端。依赖由系统包提供；自备 QuickJS-NG 安装前缀时通过 `qjs_DIR` 指向包含 `qjsConfig.cmake` 的目录，不在配置或编译时下载。

```bash
cmake -S tools/spikes -B build/spikes -G Ninja \
  -DTONEFERRY_SPIKE_FFMPEG=ON \
  -DTONEFERRY_SPIKE_QUICKJS=ON \
  -DTONEFERRY_SPIKE_QT_AUDIO=ON
cmake --build build/spikes --parallel
ctest --test-dir build/spikes --output-on-failure

# 默认只枚举并核查默认输出；显式指定后才启动设备并提交 200 ms 静音 PCM。
./build/spikes/toneferry_qt_audio_spike
./build/spikes/toneferry_qt_audio_spike --play-silence
```

FFmpeg 探针配置时要求 `libavcodec >= 59.24.100`、`libavutil >= 57.24.100`，确保可用所需的声道布局 API。FFmpeg 和 QuickJS-NG 探针不需要媒体文件、图形会话或音频设备。Qt 探针需要可用的用户音频会话，不作为无图形 CI 的发布门禁。静音提交模式要求设备接受全部整帧、进入空闲状态，并报告达到预期的处理时长（最多允许一帧的舍入误差）；打开失败或三秒内未达到条件时返回失败。该条件只验证 Qt 报告的处理进度，不证明物理设备已发声。

## 实测结果与边界

| 探针 | 实测结果 | 未验证事项 |
|---|---|---|
| FFmpeg | `libavcodec 63.24.100` / `libavutil 61.19.100`。通过 send/receive 把内置 µ-law 包解码为 8 kHz 单声道 S16，帧数、格式和逐样本值与预期一致。 | 容器解复用、受控文件流、重采样、seek 与解码排空。 |
| QuickJS-NG | 系统包 `0.18.0` 的 CMake `qjs` 目标可链接。加载内置 ESM、获取默认导出并调用 `async initialize()`，其 Promise 成功完成。 | 通用 Promise 调度、插件包加载、Host API、资源配额、取消与签名。此次通过不等于正式 Runtime 方案冻结。 |
| Qt Multimedia | `Qt 6.12.1` 在当前 WSLg 的 `RDP Sink` 上协商出 44.1 kHz 双声道输出；`QAudioSink` 推送模式接受 35,280 字节静音 PCM，报告处理了 200,000 µs。 | 不证明原生 Arch 的真实设备已发声，也不覆盖原生音频会话、默认路由变化、固定设备断开或 `QtAudioOutput` 集成。D-002 和 LINUX-01 保持待验收。 |

本地探针均通过。原生 Arch 验收时应在目标音频会话重新运行 Qt 探针，并补齐实际设备和路由记录。后续官方本地插件的 Ed25519 验证另见[签名探针与内存包门禁](plugin-signature.md)。

## SQLite 构建与链接验证（S0）

在安装了 SQLite 开发文件的环境中可以单独运行，不需要其他探针依赖：

```bash
cmake -S tools/spikes -B build/sqlite-spike -G Ninja -DTONEFERRY_SPIKE_SQLITE=ON
cmake --build build/sqlite-spike
ctest --test-dir build/sqlite-spike -R '^toneferry\.spike\.sqlite$' --no-tests=error -V
```

实测头文件与链接的运行库均为 `3.54.1`。在独立的内存数据库中提交一行、回滚另一行，查询仅返回已提交的值，CTest 通过。此结果仅验证系统库可用；未覆盖磁盘持久化、WAL、迁移或恢复，也不向 Core 引入 SQLite 链接依赖。
