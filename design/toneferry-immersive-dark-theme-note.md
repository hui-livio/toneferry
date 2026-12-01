# 全屏播放页深色主题说明

全屏播放页本身以深色背景、透明叠层和高对比歌词为基础，因此首版 2D 模式使用深色沉浸主题。3D 模式属于后续范围。它不再继承普通页面的浅色/深色卡片表面，而是独立使用全屏播放 Token。

- `stage-background`：深海蓝和紫蓝渐变
- `overlay-surface`：深色半透明层
- `lyrics-primary`：纯白
- `lyrics-secondary`：白色 30%–50% 透明度
- `lyrics-highlight`：青绿色边框或半透明容器
- `transport-surface`：底部深色半透明控制层
- 播放、上一首、下一首、随机、循环、音量和队列均使用 SVG 图标按钮。音量按钮打开 Popover 面板。
