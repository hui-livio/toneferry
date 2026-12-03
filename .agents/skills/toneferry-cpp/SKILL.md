---
name: toneferry-cpp
description: 在 ToneFerry 实现或重构 C++ 功能、修改 Core 契约的实现或平台适配器、选择现代 C++ 写法并构建验证时使用。
---

# 用现代 C++ 开发

遵循[仓库开发约定](../../../AGENTS.md)。从用户操作或公开接口追到 `include/toneferry`、`src` 中的实现和注册该实现的 CMake 目标，先找相邻模块的契约和调用者。

编写示例、实现和测试时都应用仓库的注释规则：`//` 仅用于单行日志相关注释，其他说明使用块注释。

- 可恢复错误优先复用接口现有的结果类型。例如领域层的 `domain::Result<T>` 已基于 `std::expected`，保留调用者依赖的错误码和上下文。
- 连续缓冲区的同步借用可用 `std::span`，时长和时间点用 `std::chrono` 或已有领域类型表达。数据进入队列、异步回调或音频线程时，明确谁持有底层存储以及何时释放。
- 选择 ranges、concepts 或带停止令牌的线程前，对照实际操作：转换序列、约束模板参数或协调退出。把延迟求值的视图生命周期、已有取消契约和音频回调中的分配成本纳入选型。

从 [CMake 预设](../../../CMakePresets.json) 选覆盖改动的目标。默认调试构建依次执行 `cmake --preset debug` 和 `cmake --build --preset debug`；可选适配器使用注册它的预设。交付前按仓库约定审查完整改动，从审查发现设计回归用例。测试启用时，在对应构建运行 CTest，例如 `ctest --preset debug --output-on-failure`。交付时说明审查结论和实际验证结果。
