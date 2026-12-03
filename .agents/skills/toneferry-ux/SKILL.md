---
name: toneferry-ux
description: 为 ToneFerry 桌面播放器设计页面布局、交互状态、静态设计稿和主题适配，或从现有设计源生成更新后的预览时使用。
---

# 设计桌面交互

从 [01 产品范围](../../../docs/01-产品设计文档.md)、[02 UI 契约](../../../docs/02-UI设计文档.md) 和[页面稿集合](../../../design/toneferry-page-set-v1.md)核对目标版本、入口与最新决定。仓库同时保留概念稿，选择参照稿时先核对交付范围。

从具体任务走一遍操作。例如“搜索一首歌并播放”，写出从输入、选择结果到看到播放状态的路径，说明无结果时如何继续、键盘焦点如何返回，以及操作会怎样影响当前队列。按需对照 02 的 ViewState、Command 和 07 的 UI 验收项。

按请求交付流程、评审意见或可查看的静态稿。改视觉时复用[语义 Token](../../../design/tokens/toneferry-tokens.json) 和现有窗口布局。先检查[预览生成器](../../../design/tools/generate_ux_previews.py)末尾的输出列表；由它维护的 SVG 修改生成源后从根目录运行 `python3 design/tools/generate_ux_previews.py`，独立稿直接修改对应源文件。

渲染并查看实际变更页面，核对浅深主题、文字截断、焦点和状态辨识，按需同步对应 PNG。说明哪些结论来自静态稿，哪些键盘或播放行为仍需运行界面验证。评审任务给出具体页面、操作、可见问题和修改建议。

需要确定设计方向时使用[UX 研究](../toneferry-ux-research/SKILL.md)，核对任务操作和状态转换时使用[流程走查](../toneferry-ux-flow/SKILL.md)。已有实现可以对照[设计还原](../toneferry-design-qa/SKILL.md)检查，键盘和辅助技术问题使用[桌面无障碍走查](../toneferry-accessibility/SKILL.md)。
