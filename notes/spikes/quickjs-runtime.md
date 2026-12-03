# QuickJS-NG Runtime 决策与验证记录

**记录日期：** 2026-12-01
**状态：** V0.2 实施候选，S0 尚未完成正式冻结

## 1. 当前候选

- Runtime：QuickJS-NG
- Arch 探针记录版本：0.18.0
- 运行方式：每个插件独立 Context，由一个 Plugin Worker 串行执行
- V0.2 插件范围：官方随包本地 Provider，不开放第三方导入、网络和账号 Host API
- 目标脚本：构建期生成的 JavaScript，运行时不编译 TypeScript

## 2. V0.2 初步约束

| 项目 | 初步规则 | S0 结果 |
|---|---|---|
| 模块入口 | 单入口 ES Module | 待自动化测试 |
| 模块解析 | 仅宿主提供的包内模块 | 待实现并测试路径穿越拒绝 |
| Node.js / DOM | 不提供 | 待 Host API 测试 |
| 任意文件系统 | 不提供；本地媒体必须经过 `LocalMediaHost` | 待 Host API 测试 |
| 网络 | V0.2 不提供 | 待权限拒绝测试 |
| 账号 | V0.2 不提供 | 待权限拒绝测试 |
| Promise | 支持宿主可驱动的异步操作 | 已完成最小 ESM/`async initialize()` 探针 |
| 内存预算 | 需要固定上限和超限错误码 | 待测量与冻结 |
| 指令预算 | 需要固定预算和中断方式 | 待测量与冻结 |
| 取消 | OperationContext 取消后停止脚本工作 | 待端到端测试 |
| 异常映射 | JS 异常映射为稳定 `ErrorCode` | 待代码化 |
| 关闭 | 先拒绝新调用，再取消、等待 Worker、释放 Context | 待生命周期测试 |

## 3. 已知验证结果

`notes/spikes/dependencies.md` 已记录：QuickJS-NG 探针可以链接 CMake `qjs` 目标，加载内置 ESM，取得默认导出并完成异步初始化。

该结果不等于 Runtime 方案已经完成。以下事项仍未验证：

- 当前开发环境可重复安装 QuickJS-NG 的来源和版本；
- `.toneplugin` 包到 ESM 入口的加载过程；
- Host API 注入和 capability 拒绝；
- 内存、指令、deadline 和取消预算；
- Worker 关闭和异常恢复；
- 使用 `VerifiedOfficialPlugin` 接入 QuickJS 实际加载，验证未通过签名检查的包不能执行入口模块；Core Plugin 的 [内存包校验门禁](./plugin-signature.md#s0-内存包门禁2026-12-02) 已完成。

## 4. S0 退出条件

S0 结束前必须完成：

1. 锁定 QuickJS-NG 版本和 CMake 查找方式；
2. 建立最小签名插件测试包；
3. 验证包签名、Manifest、入口模块和 Host API 权限顺序；
4. 为超时、取消、异常、配额耗尽建立稳定错误码；
5. 完成 Plugin Worker 启动、拒绝新调用、取消、等待和释放测试；
6. 将最终选择同步到 `docs/06-JS音源插件与扩展设计.md` 和 `docs/14-版本发布与兼容性设计.md`。

如果任一条件无法在 S0 内完成，V0.2 不扩展插件能力；只保留单文件官方本地 Provider，网络 Host API 和第三方插件继续后置。
