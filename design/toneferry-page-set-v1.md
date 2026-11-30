# ToneFerry 页面设计稿集合 v1

## 页面

- [外观设计页](./svg/toneferry-appearance-v1.svg)
- [系统设置页](./svg/toneferry-settings-v1.svg)
- [搜索实时下拉页](./svg/toneferry-search-dropdown-v1.svg)
- [3D 背景设置页](./svg/toneferry-background-3d-v1.svg)
- [播放与歌词页（普通工作区草稿）](./svg/toneferry-lyrics-v1.svg)
- [全屏 2D 歌词播放页](./svg/toneferry-immersive-2d-v2.svg)
- [全屏 3D 沉浸播放页](./svg/toneferry-immersive-3d-v2.svg)

普通业务页面沿用三段式应用壳层，顶部是 Title Bar，中间是 Workspace，底部是固定播放区。全屏播放页面覆盖整个窗口，使用独立的沉浸式播放控制。

## 播放页面方向

播放详情页采用独立的全屏沉浸式模式，覆盖整个应用窗口，不显示普通 Workspace 的左侧导航和内容卡片。2D 画面以专辑封面、歌词和底部播放控制为主，适合日常使用。3D 沉浸模式使用动态背景、景深和跟随音乐律动，适合全屏播放或展示。两种模式通过右上角切换，不改变播放状态和歌词进度。

## 设计决策

- 搜索实时下拉浮层采用“最近搜索 + 实时建议”的组合，支持 Enter 进入完整结果页。
- 系统设置和外观设计分开，避免把主题自定义与播放行为混在同一页。
- 3D 背景单独提供预览、动态效果、景深和运动速度控制。
- 全屏歌词页把 2D/3D 切换放在顶部右侧，用户可以随时切换。
