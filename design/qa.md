# 播放控制栏更新 QA

source: 用户截图 + `design/tools/generate_ux_previews.py`

## 视觉

- ✓ 普通页面统一使用左侧曲目信息、中部五项播放控制、下方进度条、右侧音量滑块/设备/队列的布局。
- ✓ 浅色和深色页面共用布局，颜色沿用各自主题 Token。
- ✓ 音量调节改为播放栏内嵌滑块，已移除 Popover 页面及其引用。
- ✓ 全屏 2D 播放页同步使用同一控制顺序和内嵌音量滑块。
- ✓ 漫游工作区改为三列主题列表，视觉结构参考用户提供的听歌模式截图。
- ✓ 点击主题直接进入歌曲播放页，同类型歌曲并入当前歌曲播放队列。
- ✓ 漫游导航返回主题列表，可在播放过程中选择其他主题继续漫游。

## 要求

- ✓ 首页、搜索、搜索下拉、播放设置、外观设置的固定底部播放器已重新生成。
- ✓ 文档中的 Bottom Player、响应式规则和 UI-18 验收用例已同步。
- ✓ 过时的音量 Popover SVG/PNG 预览已移除。
- ✓ 已生成漫游模式浅色和深色 SVG/PNG 预览。

## 验证

- ✓ `python -m py_compile design/tools/generate_ux_previews.py`
- ✓ `git diff --check`
- ✓ 使用 `rsvg-convert` 重新生成并检查浅色首页和全屏 2D PNG。
- 手动浏览器交互验证未执行，当前交付物是静态 SVG/PNG 设计稿。

verdict: READY FOR DESIGN REVIEW
