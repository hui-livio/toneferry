# ToneFerry 深色主题初稿

预览文件：

- [首页深色主题](./svg/toneferry-shell-dark-v1.svg)
- [搜索结果页深色主题](./svg/toneferry-search-dark-v1.svg)
- [统一设置页深色主题](./svg/toneferry-settings-dark-v1.svg)
- [外观分类深色主题](./svg/toneferry-appearance-dark-v1.svg)
- [音量 Popover 深色主题](./svg/toneferry-volume-popover-dark-v1.svg)

## 设计原则

- 使用深海蓝作为主背景，避免纯黑造成过强的视觉压迫。
- 工作区、导航和底部播放器使用三层深色表面，保持结构清晰。
- 青绿色继续承担主要交互色，蓝色用于进度和链接，珊瑚色用于强调和警示。
- 主题色只改变交互和进度相关 Token，文字和背景层级保持稳定。
- 全屏播放场景使用深色蒙层，保证歌词、标题和播放控件在舞台背景上都可读。首版普通页面不提供自定义背景图片。

## 主题 Token

| 角色 | 深色值 | 用途 |
|---|---|---|
| app-background | `#0E1524` | 应用主背景 |
| surface | `#162033` | 标题栏、卡片、播放器 |
| surface-elevated | `#1B273A` | 搜索框、次级卡片、状态块 |
| border | `#27364B` | 区域分隔与输入框边界 |
| text-primary | `#F2F6FC` | 主标题和当前歌曲 |
| text-secondary | `#B5C2D4` | 导航、描述和辅助信息 |
| text-muted | `#8F9DB1` | 时间、来源和提示 |
| accent | `#43D6C5` | 当前项、进度、主要操作 |
| accent-blue | `#5A9BFF` | 辅助链接和信息状态 |
| accent-coral | `#FF9278` | 警示、停止和品牌动作 |

## 当前决策

深色主题沿用浅色主题的三段式壳层、五项主导航和统一设置页，因此用户切换主题时不需要重新学习导航和播放器。底部播放器的控制全部使用 SVG 图标。音量图标打开独立 Popover，Popover 复用深色表面和焦点环 Token。
