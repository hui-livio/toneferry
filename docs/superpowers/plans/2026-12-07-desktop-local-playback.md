# S2 桌面本地首播 Implementation Plan

> **For agentic workers:** Use superpowers:executing-plans to implement this plan task-by-task.

**Goal:** 从桌面播放经授权的文件或随包样例。

**Architecture:** 组合根依次在 Plugin 和 Audio 域导入解析、开流输出；主线程只选择文件和交付 UI 状态。

**Tech Stack:** C++23 命名模块、Qt Widgets/Multimedia、QuickJS Worker、FFmpeg。

**Spec:** [S2 桌面本地首播](../specs/2026-12-07-desktop-local-playback-design.md)。

- [x] 测试先覆盖拒绝错误签名、取消文件选择、损坏文件后重新播放、样例与用户文件提交 PCM、播放中关窗。目标：`toneferry.desktop.local_playback`。
- [x] 接入 `src/ui/desktop` 与 FFmpeg 的首次 PCM 提交通知。桌面全栈配置使用构建时固定公钥和随包 ZIP，无签名包则显示不可用；无全栈配置仍保留冒烟窗口。
- [x] 跑受影响用例、全栈 CTest 和 Core 依赖审计；在 PipeWire 运行设备路径，并区分虚拟设备、实际听感和严格离线验收。

物理设备听感与正式签名包不在本地自动测试证明范围：仍需人工验收。

## 交付复查

- P2（已修复）：持续零写入可能耗尽整轨的长截止预算。30 秒操作的旧实现被 12 秒外部限时终止；新增 5 秒连续无进展门限后用例通过。
- P2（已修复）：将签名会话、文件授权和解码调度留在 Arch 装配，桌面只调用首播命令及读取快照。复跑签名、选文件、播放与关停回归。
- 复查未确认 P0/P1。既有 PipeWire 服务断线漏报仍按 17 跟踪，首播超时不是断线通知的替代。物理设备听感、正式签名配置运行和完整 PlayerService 状态机仍未验收。

Clang 全套 294 项通过，两个原离线验收占位禁用；GCC 受影响的六项通过。隔离 PipeWire 真实 Qt 输出场景 31 项断言通过。模块布局、Core 链接依赖及本包 C++ 格式检查通过。未运行本包 ASan/UBSan 和读屏实机走查。
