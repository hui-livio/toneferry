# QuickJS-NG Runtime 决策与验证记录

**记录日期：** 2026-12-01
**状态：** 已验证签名包启动、本地 Provider 会话关停和本地媒体 Host 调用，生产装配待接入

## 1. 当前候选

- Runtime：QuickJS-NG
- Arch 探针记录版本：0.18.0
- 运行方式：每个插件独立 Context，由一个 Plugin Worker 串行执行
- V0.2 插件范围：官方随包本地 Provider，不开放第三方导入、网络和账号 Host API
- 目标脚本：构建期生成的 JavaScript，运行时不编译 TypeScript

## 2. V0.2 初步约束

| 项目 | 初步规则 | S0 结果 |
|---|---|---|
| 模块入口 | 单入口 ES Module | 已用签名包验证默认导出及 `initialize(ctx)` |
| 模块解析 | 仅 `./` 开头、精确匹配包内 `.js` / `.mjs` 的静态导入 | 已验证多级相对导入；拒绝穿越、绝对路径、裸 specifier、非空的静态导入属性和动态导入；静态 `with {}` 等同于无导入属性。模块源码不允许原始 NUL 或会生成 NUL 的转义 |
| Node.js / DOM | 不提供 | 不注册 CLI 标准库；夹具验证无 `require`、`process`、`document` |
| 任意文件系统 | 不提供；本地媒体必须经过 `LocalMediaHost` | 模块只从验签后内存读取；媒体 Host API 待接入 |
| 网络 | V0.2 不提供 | 启动适配器不注入网络 API，拒绝 URL 导入 |
| 账号 | V0.2 不提供 | 启动适配器不注入任何账号 API |
| Promise | 等待模块求值和 `initialize()` 的返回值（含 thenable），成功前处理剩余微任务并核对未处理拒绝 | 已测返回值拒绝、独立 Promise 拒绝、稍后捕获、无任务可推进及队列预算；最多保留 256 个未处理拒绝 |
| 内存预算 | 启动检查限制 QuickJS 堆 64 MiB、栈 512 KiB | 超过堆配额返回 `PluginFailure` / `plugin.runtime_heap_budget_exceeded`；栈上限不使用此消息键 |
| 执行预算 | 512 次引擎中断检查、4096 个 Promise job | 已测死循环和过量 job；中断检查次数不是精确指令计数 |
| 取消 | 宿主从发起时起监控取消和 deadline，等待响应最多 5 s；超时或取消时请求终止，未退出的进程交后台回收 | 已测预取消、过期、同步到进程创建或原生函数阻塞阶段后的取消/超时，以及发送终止信号失败 |
| 异常映射 | JS 异常映射为脱敏的 `PluginFailure` | 已测编译、模块求值及初始化失败 |
| 关闭 | 启动检查结束时回收子进程。Provider 会话保留原实例直到关停 | 会话测试覆盖可选 `dispose`、重复关停、阻塞时取消或超时及后台回收 |

## 3. 已知验证结果

`src/platform/quickjs` 的 `check_official_plugin_startup` 使用宿主配置的绝对路径启动 `toneferry_quickjs_startup_worker`，不继承宿主进程的环境变量。父进程用私有 socket 发送内存包和公钥，在等待期间检查 `OperationContext` 的取消与 deadline；整个检查另有 5 秒上限，不依赖 QuickJS 的原生函数主动轮询。后台监督线程执行进程创建，不让调用线程卡在 `posix_spawn()` 中。如果取消或超时时尚未拿到 PID，调用返回后由监督线程清理迟到的子进程，且不会向它发送包。已启动的子进程会收到 `SIGKILL`；调用不阻塞等待其退出。错误可带 `workerCleanup=pending_launch`、`workerCleanup=pending_reap` 或 `workerCleanup=signal_failed`。后台监督为在途启动检查和待回收子进程共享预留 8 个槽，容量用尽时返回 `Busy`，且不会创建新子进程。只有子进程链接 QuickJS，且先验签、用 `JS_GetVersion()` 检查兼容性，再创建 Runtime/Context。JS 值、异常原文和 Host API 不穿过进程边界。`ctx` 暂为空对象，启动结果不创建可供业务调用的 Provider 实例。

64 MiB 堆配额在 QuickJS 的底层分配回调中记账，包含引擎向宿主申请的 arena 和分配头。它不是子进程 RSS 上限，不涵盖签名包缓冲区、libc 开销等其他内存。配额拒绝一旦发生，本次启动即失败，即使 JS 捕获异常或拒绝发生在清理阶段；不会根据异常文本猜测，也不把系统分配失败当成配额超限。签名夹具覆盖模块求值、初始化属性读取、累计分配、微任务中捕获的扩容失败，以及缩小和释放缓冲区后复用配额。

`LocalProviderSession` 使用同一个 Worker 程序和监督器。初始化通过后，会话保留已加载的 JS Context 并占用一个监督槽。显式关停发送关停指令，等待原实例执行可选的 `dispose` 并退出。关停等待上限为 5 秒，并受调用方的 deadline 与取消令牌约束。启动检查和会话均由监督器负责进程回收，其他线程不得自动回收这些 PID。

在 Linux 上安装支持 `posix_spawn_file_actions_addclosefrom_np` 的 libc（glibc 2.34 起）以及提供 `qjsConfig.cmake` 的 QuickJS-NG `0.18.0`，运行：

```bash
cmake --preset quickjs                        # 非系统安装可传 -Dqjs_DIR=/path/to/lib/cmake/qjs
cmake --build --preset quickjs
ctest --preset quickjs -R '^toneferry\.quickjs\.'
```

默认构建不寻找或链接 QuickJS；CI 在独立的可选配置中用固定的上游 `0.18.0` 源码构建适配器并运行 Worker 测试，同时审核 Core 仍不链接 QuickJS。会话业务测试从签名包调用 `LocalMediaHost`，生产文件后端、正式公钥和 Provider 安装仍待接入。

## 4. 这些证据在哪个阶段使用

本记录保存探针结果，阶段放行以[单人实施计划](../../docs/17-实施计划与任务拆分.md#5-里程碑与日期)为准：

- **S0 架构：** 核对 `0.18.0` 的安装来源、CMake 查找方式、签名夹具、入口／权限校验顺序，以及超时、取消、异常、配额的错误映射。只有会改变接口边界的问题才补探针；运行时选择和兼容条件归 [06](../../docs/06-JS音源插件与扩展设计.md) 和 [14](../../docs/14-版本发布与兼容性设计.md)。
- **S1 骨架：** 用测试工作项验证 Plugin Worker 执行域能启动、拒绝新调用、取消、等待和释放。一次性子进程的检查不能代替执行域装配的 [G1 验收](../../docs/17-实施计划与任务拆分.md#g1框架就绪验收)；G1 不要求生产 JS Provider 已经能播放。
- **S2 本地首播：** G1 通过后才接入实际 Host API、持久业务 Worker 与官方本地包，验证真实链路上的生命周期和授权；不得用测试公钥或验签后空 `ctx` 的启动成功冒充生产接入。若运行时集成超出预算，先收敛为单文件官方本地 Provider，不放宽验签、权限或取消约束。V0.2 不开放网络 Host API 或第三方导入。
