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

## D-036：ormpp 0.2.2 候选验证（2026-12-09）

**原版后端结论：不直接采用。后续项目侧适配复验见本节末尾。** 独立[探针](../../tools/spikes/ormpp_queries.cpp)使用 ormpp 自带的反射头和系统 SQLite3；不替换生产 `DatabaseService` 的连接，不在主工程引入 ormpp。实测 Clang 23.1.5、CMake 4.5.1、SQLite 3.54.1。测试使用临时磁盘库，不需要桌面或音频设备。

先显式准备候选源码（已有干净检出可复用），核对提交；之后配置、构建及运行均可断网：

```sh
git clone --branch 0.2.2 --depth 1 https://github.com/qicosmos/ormpp.git /tmp/ormpp-0.2.2
test "$(git -C /tmp/ormpp-0.2.2 rev-parse HEAD)" = 3db4ad34e0d42ac4da3a6e43e31484f0b810d11e
unshare -Urn -- sh -ec '
  cmake -S tools/spikes -B build/ormpp-check -G Ninja -DCMAKE_CXX_COMPILER=clang++ \
    -DTONEFERRY_SPIKE_ORMPP=ON -DTONEFERRY_ORMPP_INCLUDE_DIR=/tmp/ormpp-0.2.2
  cmake --build build/ormpp-check
  ctest --test-dir build/ormpp-check --no-tests=error --output-on-failure
'
```

| 同库操作 | 原版实测 |
|---|---|
| `select(all)` 实体读和 `query_s` 联表投影，使用含单引号和 `?` 的键，再查不存在的键 | 两条路径均返回准确值或无错空集；构建器的 `.param()` 生成占位符，后端对值调用 `sqlite3_bind_*`。 |
| WAL 读事务中先读实体，另一连接提交修改，再读投影；结束事务后重读 | 同一事务两次读到 revision 1；提交后读到 2。 |
| 列不存在；首行 `abs` 整数溢出 | 均返回 0 行并置错误标记；后者在 finalize 时报告。 |
| 投影多绑、漏绑；实体多绑 | 三项均返回 1 行且 `has_error()==false`。漏绑的占位符按 SQLite 的 NULL 处理，多绑的失败被忽略。 |
| 第一行成功，第二行 `abs` 整数溢出 | 返回 1 行且 `has_error()==true`。只消费返回容器会发布半截结果。 |

使用 `build/ormpp-check/toneferry_ormpp_spike --upstream` 对照原版时应**失败**，不使用 `WILL_FAIL` 将候选不合格记为通过。后续适配边界须检查实际参数数目和每次绑定结果，区分 `SQLITE_DONE` 与其他终态；出错时丢弃已读行并返回结构化失败。仅在查询后查看 ormpp 的静态错误标记不足以补齐绑定失败。更换候选版本或补齐适配边界后，须按同一组断言复验才可锁版。

### 同一连接的查询适配复验

原版 `0.2.2` 和上游提交 `b2be66593235ba1782a524f00148d8d6a6c9ec14` 均复现上表缺口。现有构建命令默认运行**适配层**而非原版后端：使用未修改的 `0.2.2`，由 `ormpp::dbng<CheckedSqlite>` 转发实体构建器及 `query_s` 投影；项目侧探针借用一个连接，检查参数数目、逐个绑定结果、投影类型和最终 `SQLITE_DONE`。失败只返回操作阶段与 SQLite 码，不交付部分行，不使用共享错误标记。新测试也覆盖绑定长度实际超限、错误后的成功读取、statement 全部回收、空字符串与含 NUL 文本。

**验证范围：** ormpp 构建器配合项目侧后端的查询探针已通过。生产 Repository 留在 B 包接入。探针只支持当前用到的 `int` 和文本；生产接入时通过锁定提交显式准备依赖，把查询错误映射到 `domain::Result`，并继续使用 `DatabaseService` 所有者的连接。构建仅使用预先准备的本地依赖。

复查曾发现读取入口会执行 `UPDATE … RETURNING`。补充用例先复现失败，再以 `sqlite3_stmt_readonly()` 在执行前拒绝写语句，确认之后的数据仍为旧值。Clang 23.1.5、GCC 16.2.1 和 Clang ASan/UBSan 均运行适配探针；GCC 接入处显式包含 `<coroutine>`，用于解析 ormpp 的模板定义。默认主工程回归 256 项通过，两个严格离线用例在此配置禁用。
