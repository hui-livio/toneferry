# ToneFerry 桌面页面设计稿

这里选稿与找源文件，不另定义交互。行为及断点以 [02 UI 契约](../docs/02-UI设计文档.md) 为准，能否在某版使用以 [17 版本范围](../docs/17-实施计划与任务拆分.md#2-版本范围调整) 为准。稿中出现网络、账号或漫游入口，不代表 V0.2 已交付这些能力。

## 页面导航

| 页面 | 浅色 SVG | 深色 SVG | 看稿重点 |
|---|---|---|---|
| 首页与壳层 | [浅色](svg/toneferry-shell-v1.svg) | [深色](svg/toneferry-shell-dark-v1.svg) | 标题栏、工作区、固定播放栏；首页以「播放样例」「打开文件」或恢复后的「继续上次」为主。 |
| 搜索下拉 | [浅色](svg/toneferry-search-dropdown-v1.svg) | [深色](svg/toneferry-search-dropdown-dark-v1.svg) | 最近搜索与收藏／历史／队列中的本地匹配，不随键入请求在线建议。 |
| 搜索结果 | [浅色](svg/toneferry-search-v1.svg) | [深色](svg/toneferry-search-dark-v1.svg) | 提交查询后展示歌曲与来源状态，部分失败保留已有结果。可按歌手或专辑名匹配歌曲，没有独立歌手／专辑／歌单分类。 |
| 漫游主题 | [浅色](svg/toneferry-roaming-v1.svg) | [深色](svg/toneferry-roaming-dark-v1.svg) | 三列主题列表，点主题进入全屏播放页，歌曲进入原队列，不另建漫游队列。 |
| 设置 · 播放 | [浅色](svg/toneferry-settings-v1.svg) | [深色](svg/toneferry-settings-dark-v1.svg) | 同一设置页切换分类；未启用的功能不提供可操作的控件。 |
| 设置 · 外观 | [浅色](svg/toneferry-appearance-v1.svg) | [深色](svg/toneferry-appearance-dark-v1.svg) | 主题、强调色、字体缩放、减少动态效果；不含 3D 背景设置。 |
| 全屏 2D 歌词 | [独立舞台](svg/toneferry-immersive-2d-v2.svg) | 共用舞台主题 | 覆盖工作区，复用播放上下文；左上返回，不提供 2D/3D 切换。 |

各 SVG 的同名 PNG 在 [png/](png)。完整壳层有六项导航，最近播放归首页。浅深主题不改变操作位置：常规页底栏依次是曲目信息；随机、上一首、播放／暂停、下一首、循环及进度；音量图标与内嵌滑块、设备、队列。全屏舞台另用同序的传输控件；焦点在控制栏、面板开启、读屏中或减少动态效果时不得淡出。详见 [Bottom Player](../docs/02-UI设计文档.md#bottom-player) 和[全屏播放页](../docs/02-UI设计文档.md#全屏播放页)。

## 漫游稿中的主题文案

这些是稿件的内容样例，不是某个 Provider 的能力清单。只有支持所选主题的源才参加；无匹配显示空态。播放不中断，返回工作区再选「漫游」可换主题。聚合与入队规则见 [05](../docs/05-多音源与推荐设计.md#5a-漫游主题聚合与入队)。

| 模式 | 描述 |
|---|---|
| 熟悉模式 | 播放熟悉的歌曲 |
| 新鲜模式 | 发现较少播放的歌曲 |
| 抖音漫游 | 短视频热门风格 |
| DJ 模式 | 连续节拍与混音感 |
| 图书馆 | 低干扰、适合阅读 |
| Chill 放松 | 慢节奏、松弛氛围 |
| 快乐时光 | 明亮、轻快、适合日常 |
| 小酒馆 | 夜晚人声与微醺氛围 |
| 深夜 EMO | 深夜情绪向歌曲 |
| 助眠模式 | 舒缓、低刺激 |
| 动感健身 | 高能量、适合运动 |
| 洗澡 | 轻松、随手播放 |
| 电音 | 电子节拍与合成器 |
| 好运 | 轻快、积极的歌曲 |
| 粤语 | 粤语歌曲 |
| 通勤必听 | 适合通勤路上的歌曲 |
| 失恋必听 | 失恋情绪向歌曲 |
| 躺平 | 慢节奏、低压力 |
| 欧美 | 欧美歌曲 |
| 打扫 | 适合家务和整理 |
| 国风 | 国风与华语氛围 |

## 主题、源文件与验证

- 浅色以浅灰蓝和白色表面分层；深色以深海蓝表面和边框分层。全屏页另用 `stage` 的背景、蒙层、歌词主次色、高亮与传输控件表面。色值、高对比、字号和动效时长只查 [toneferry-tokens.json](tokens/toneferry-tokens.json)，不在稿件说明中复制色表。
- [预览生成器](tools/generate_ux_previews.py)生成表中前六类页面的浅／深 SVG。它目前使用自身调色表，不会自动读取 Token JSON；改主题时须对照核验。自仓库根运行 `python3 design/tools/generate_ux_previews.py`，仅为受影响页面重新渲染 PNG。全屏 2D 是独立 SVG，不是生成器输出；高对比 Token 不等于已有整套高对比预览。
- [QA 记录](qa.md)限于静态稿。焦点恢复、键盘路径、主题切换和是否真正出声需要运行客户端验证，见 [07](../docs/07-测试与验收文档.md)。

## 旧稿与概念稿（非交付入口）

[工作区歌词浅色](svg/toneferry-lyrics-v1.svg)／[深色](svg/toneferry-lyrics-dark-v1.svg)是旧布局；[沉浸 3D](svg/toneferry-immersive-3d-v2.svg)、[3D 背景浅色](svg/toneferry-background-3d-v1.svg)／[深色](svg/toneferry-background-3d-dark-v1.svg)仅供后续概念参考。不要据此在当前壳层添加 3D、动态背景、视觉效果设置或自定义背景入口。
