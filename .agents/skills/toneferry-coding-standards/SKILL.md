---
name: toneferry-coding-standards
description: 在 ToneFerry 编写、重命名或审查 C++ 标识符、注释、模块和构建辅助文件，以及按项目编程规范核对现有改动时使用。
---

# ToneFerry 编程规范

对本次新增或修改的代码、测试和示例应用以下约定。规范以当前检出的 [AGENTS.md](../../../AGENTS.md) 为准，语言基线见根目录 [CMakeLists.txt](../../../CMakeLists.txt)。当前使用 C++23，关闭编译器扩展。工具链支持且符合接口和性能要求时，优先选用能更清楚表达意图的现代 C++ 写法；新用到的标准库设施用受影响的目标实际构建验证。

## 选择名称

| 对象 | 推荐写法 | 示例 |
|---|---|---|
| 项目、CMake Package、类、结构体、枚举及枚举值 | PascalCase | `ToneFerryCore`、`PlaybackState::Playing` |
| C++ 模块与分区 | 每段 PascalCase，层次用点，分区用冒号 | `ToneFerry.Core.Application:Types` |
| 命名空间 | snake_case，与模块职责对应 | `tone_ferry::core::application` |
| 函数、文件、目录 | snake_case | `initialize_audio()`、`application_config.cppm`、`audio_engine/` |
| 变量、形参 | camelCase | `storageAttempted` |
| 自有非静态数据成员 | camelCase 加下划线后缀 | `storageAttempted_` |
| 编译期常量、静态常量 | kPascalCase | `kDefaultTimeout` |
| 宏 | UPPER_SNAKE_CASE | `TONE_FERRY_VERSION` |

重命名前先确认名称归属。标准入口、第三方覆盖方法、插件协议、持久化字段和已有构建开关沿用契约名称。自有模块或公开符号改名时，一并核对声明、定义、导入、调用方和 CMake 登记。

## 书写 C++ 注释

- 普通说明使用 `/* … */`，即使只有一行也如此，包括命名空间结束处已有的说明。
- 接口文档使用 `/** … */`。
- `//` 仅用于单行日志相关注释。

## 编写和审查实现

- 变量和非静态成员优先用花括号初始化，布尔假值写作 `bool flag{};`。保留构造函数重载语义，例如 `std::vector<int> values(4);` 创建四个元素。详见[初始化约定](../../../docs/03-开发设计文档.md#c-初始化约定)。
- 自有接口能用命名模块表达时写入 `.cppm`，调用方使用 `import`。单个翻译单元的实现留在 `.cpp`。只有 C ABI 或外部工具确实需要时才保留最小头文件，并在[模块布局检查](../../../tests/architecture/test_module_layout.py)说明原因。第三方头和宏在接入处包含。
- 资源取得后立即交给 RAII 对象管理，优先值成员和 Rule of Zero。确需动态所有权时按独占或共享选择智能指针。自定义特殊成员函数时核对复制和移动语义。公开类型需要隐藏依赖或稳定布局时评估 PImpl，音频热路径同时考虑分配和间接访问成本。
- 用领域类型、`enum class` 和 `std::chrono` 表达状态与单位，缺省值用 `std::optional`。调用方能处理的失败优先通过 `[[nodiscard]]` 的 `domain::Result<T>` 或 `Result<void>` 返回，由 `std::unexpected` 携带 `ServiceError`。已有专用结果保留其语义，例如 `PlayerResult` 的快照。涉及异常、ABI 或进程终止时，逐项核对[模块边界的错误处理](../../../AGENTS.md#模块边界的错误处理)。
- 模板能力约束优先用 concepts 或 `requires`，序列操作优先考虑 ranges。返回视图或跨线程传递借用数据时核对底层存储寿命。对象拥有的工作线程优先用 `std::jthread`，阻塞等待需要停止请求和唤醒路径。避免持锁调用外部回调。采用协程时明确等待点、帧所有者、恢复位置和取消路径。

## 交付核对

按[审查与测试约定](../../../AGENTS.md#开发完成后的审查与测试)核对完整 diff、受影响的调用路径和已有断言。已确认的 P0/P1 立即在当前对话报告级别、路径、触发条件或证据及建议修法，修复并复查通过后才能交付。按本次授权处理问题；仅要求审查时先报告并等待指示。

纯命名或排版改动通过复查确认。行为问题写明回归用例的触发条件、操作和预期结果。按本次配置的 `TONEFERRY_BUILD_TESTS` 和目标注册情况运行受影响的测试，交付时说明实际结果；测试关闭时保留用例设计并标明未执行。

任务包含 Git 提交时，根据[提交标签清单](../../../.githooks/commit-tags)和暂存区改动填写 `[主标签|模块标签] 中文摘要`，空一行后写正文说明原因及影响。合并提交采用相同格式。
