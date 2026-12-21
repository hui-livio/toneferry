# UX-01 桌面取证清单

2026-12-21，TF-P002，稿件与代码审查基线 `7f05881`。按 [02 行为契约](../../docs/02-UI设计文档.md) 和 [页面稿](../../design/toneferry-page-set-v1.md) 对照。目前已取得首页故障态、测试包空库态与长曲名播放态，UX-01 保持进行中。

## 第八批第十轮交互复验

2026-12-21，延续第九轮源码，日志在本地 `build/ux-tenth/`。本轮只增加测试和取证工具，未更换生产控件。真实输入法与跨进程无障碍使用第九轮测试签名安装目录、私有 PipeWire 空输出、Xvfb 和 Openbox。

### UX-03 同名建议与候选

按第九轮命令执行更新后的 [输入法脚本](check_search_ime.sh)。在两个目录各放一份 same.flac，启动时加入队列。主机 LC_ALL 曾覆盖 LANG，脚本现为应用显式指定中文区域。预览第二项后读回「same.flac — 队列 2」。重新预览后使用 Rime 输入 yinyue，Esc 恢复 same，空格提交得到 same音乐。检查 `final-ime.log` 和其首行目录中的预览、两次预编辑与两张结果图。脚本要求私有音频环境，避免测试文件通过用户音响播放。

### UX-06 跨进程无障碍

安装 AT-SPI 开发库与 GLib 后从仓库根运行，另需第九轮的隔离桌面和音频工具。独立进程按应用 PID 读取 AT-SPI 导出的中文搜索框，Ctrl+K 后、键入 seed 后及清空后的名称均为「搜索本地音乐」，文本依次为空、seed、空，三次均有焦点。见 `a11y/final.log`。未启动语音服务，实际读屏播报仍待验证。

```sh
mkdir -p build/ux-tenth/a11y
cc -Wall -Wextra -Werror notes/spikes/check_search_atspi.c -o build/ux-tenth/a11y/probe \
  $(pkg-config --cflags --libs atspi-2 gobject-2.0)
dbus-run-session -- bash scripts/with_ci_audio.sh bash notes/spikes/check_search_atspi.sh \
  build/ux-ninth/install/bin/toneferry_desktop build/ux-tenth/a11y/probe
```

### UI-14 导航计时

Clang Release，Xvfb 1440×960、Openbox、XCB、Fusion、英文、100% 字号，新建空资料库，未播放。每轮新进程，宽 960 和 1280、高 600，浅色、深色和高对比各测一次。设置下列变量后在隔离桌面运行，分别将 x1 改为 x2、x3。时间戳只在显式启用计时时记录。

```sh
p="$PWD/build/ux-tenth/x1"
QT_QPA_PLATFORM=xcb QT_STYLE_OVERRIDE=Fusion TONEFERRY_TEST_ROUTE_TIMING="$p" \
TONEFERRY_TEST_MOTION_CAPTURE="$p" build/release/toneferry_desktop_local_playback_tests \
  'UI-14 route indicator*' --rng-seed 2858949179
```

初版在换宽及字号调整后采样，部分过渡被中断，没有自然完成信号。现于换宽前独立测首页到队列，返回首页后继续原有手动时钟、中断和禁用检查。CSV 首行数据为点击前位置，其余为指示条 Paint 事件到达时的单调时钟读数和中心纵坐标，finished_ns 为点击到动画完成信号的间隔。截图来自独立手动推进阶段，不用于推算时长。

三轮每轮 548 条断言通过。18 次过渡均观察到中间位置且纵坐标未回退，完成耗时 107.1～156.2 ms，中位数 125.3 ms，未超过 [07 的 200 ms 上限](../../docs/07-测试与验收文档.md)。150 个相邻绘制事件间隔为 2.8～19.1 ms，中位数 15.3 ms。该指标不含合成器实际呈现时间，不能据此判定显示器帧率或关闭 UX-06。

## 第八批第九轮交互复验

2026-12-21，`dev@038338e`。本地日志位于 `build/ux-ninth/`。Release 桌面与架构 13/13 通过（`ctest.log`），重建 PipeWire 桌面及测试目标后 4/4 通过（`audio/current.log`）。

### UX-03 真实候选

[输入法专项](check_search_ime.sh)使用 Xvfb、xauth、Openbox、独立 D-Bus、Fcitx5、Qt 6 输入法插件、Rime 的 luna_pinyin_simp、xdotool、xclip 和 FFmpeg。脚本在临时用户目录和独立 X 服务器内发送按键并读取剪贴板。使用带测试签名本地音源的安装目录，按以下方式在仓库根复跑，私有音频脚本需要 PipeWire、WirePlumber 与 wpctl。

```sh
dbus-run-session -- bash scripts/with_ci_audio.sh bash notes/spikes/check_search_ime.sh     build/ux-ninth/install/bin/toneferry_desktop
```

Ctrl+K 聚焦，键入 seed 并读回。切到 Rime 后追加 yin，检查 before.png 的候选窗。按 Esc 后 after.png 只保留 seed，剪贴板读回相同。清空后键入 yinyue，candidates.png 首选为“音乐”，空格提交后读回“音乐”。首次探测中引擎名称先于新配置初始化完成，脚本为初始化预留两秒，慢机仍需结合截图确认。最终两轮分别见 `verify-1.log` 和 `verify-2.log`，均核对三张截图，应用启动和关停均为 Ok。未覆盖原生 Wayland 或直连 WSLg XCB 的选文件还焦。

### UX-04 与设备输出

两首曲目的公共前缀为 210 个字符，实测宽度超过两个列表的视口。测试以完整文件名为基准，检查首页与资料库两行可区分，Home、下、上键定位后的 QAccessible 名称与原文件名一致，未改变选中状态与播放次数。沿用 Fluent ListView 的只读模式，未进行读屏软件听测。

音频回归使用私有空输出，检查 Qt 缓冲与 PipeWire 无设备、暂停及停止、固定路由移除行为。安装包使用测试音源签名；实体设备与正式签名仍待验。

## 第八批第八轮交互复验

2026-12-21，沿用第七轮工作区，Clang Release、Fusion。日志位于本地 `build/ux-eighth/`，相关桌面及架构 CTest 13/13 通过。

- UX-03 复查 `LocalPlaybackView::bind_picker`。选择器以主窗为父窗口，使用 WindowModal。第六轮 Wayland 跟踪中有 set_parent，选择器销毁后曾未收到主窗键盘进入事件。Fluent-Qt Window 的 requestForegroundActivation 仅能请求前台，未在生产代码中添加强制抢焦或重试。
- UX-04 首版测试直接调用会话打开文件，绕过窗口启动轮询的命令路径，未等到预期历史记录。改为由窗口逐首打开样例和 keyboard_seek.flac，分别等待播放启动及历史回执。首页和资料库使用现有 Fluent ListView，验证 Home、下、上键的当前行、列表及两行的 QAccessible 名称、无选中状态、播放项与启动次数。离屏单例 97 条断言通过，尚未使用读屏软件。
- UX-05 在真实 LocalPlaybackSession 上从纯文本切到同步歌词，再切回纯文本。每次切换前提交旧曲歌词读取，在下一次轮询前打开另一曲。两次读取分别返回 Cancelled，关停后各回调一次，原播放次数、当前行、样式和归顶断言保留。使用录制输出替身。
- 主控按种子 `2858949179` 运行 `desktop recent plays expose*,desktop routes share*,desktop search*,desktop co-selects*,desktop lyrics survive*`，启用最近播放与搜索截图。对照环境通过本地解包并按 pacman 索引核对 SHA-256 的工具启动，未改系统安装或项目依赖。

| 显示环境 | 通过数 | 日志 |
|---|---|---|
| WSLg 上嵌套 Weston，Wayland 后端，Pixman，1440×960 | 6/6 | `nested.log` |
| 独立 Xvfb 与 Openbox，XCB，1440×960 | 6/6 | `xvfb.log` |
| 直连 WSLg Wayland | 6/6 | `direct-wayland.log` |
| 直连 WSLg XCB | 5/6 | `direct-xcb.log` |

直连 XCB 在回车前预览第二项时，主窗不活跃、搜索框失焦、弹窗已关闭，模型仍有两行。隔离 XCB 通过，尚不能确定谁转移了焦点。P3 保持开放，下一步在原生桌面按同种子核对窗口管理器焦点事件。Wayland 单次通过不足以关闭此前间歇失败。

`bash notes/spikes/capture_components.sh build/release` 的 9 项测试及截图文件检查通过。脚本新增中英文搜索中间帧、首页与资料库最近播放截图检查，见 `capture.log`。

## 第八批第七轮交互复验

2026-12-21，基线 `dev@a57ff00`，Clang Release，Fusion。三个 Codex 并行修改测试，主控统一构建、复审。本轮没有改动生产控件和播放逻辑。

- UX-03 两次添加同名文件分别等待选择器获焦和主窗还焦。截图等待建议动效停止，仍要求弹窗打开且选中行正确。回车前验证输入焦点，回车后仍要求播放项匹配且添加按钮就绪，失败时分别输出行号、焦点、播放项是否匹配、按钮状态和启动次数。
- UX-04 复核 Fluent-Qt 1.13.4 的 ListView 和 SelectionMode::None。首页与资料库最近播放各保留一行，按 Home 确认当前行，按 Return 检查无选中行、播放项未变、设备仍只启动一次，再用 Tab 离开、Shift+Tab 返回。保留移出释放及鼠标点击断言。
- UX-05 在 PlaybackViewModel 的替身上依次请求 A、B、A。两次 A 的队列项、曲目和来源完全一致，旧 A 先成功不能结束新 A 的加载。新 A 成功后，迟到的 B 未找到错误不能替换文档或清除高亮。单例 15 条断言通过，验证请求版本隔离，未模拟设备切换耗时。

### 第七轮主控复审

复审时将弹窗视图查找移至动效停止之后，避免在事件循环处理期间保留旧视图指针。下列日志均在本地 `build/ux-seventh/`。截图专项使用种子 `2858949179`，按平台分别设置 `TONEFERRY_TEST_SEARCH_CAPTURE` 和 `TONEFERRY_TEST_RECENT_CAPTURE`，过滤器为 `desktop routes share*,desktop search*,desktop co-selects*,desktop lyrics survive*`。

| 环境 | 结果 | 证据 |
|---|---|---|
| Release 桌面与架构 | 13/13 通过 | `review-ctest.log` |
| 离屏截图专项 | 5/5 通过，1390 条断言 | `offscreen.log` |
| WSLg Wayland | 3/5 通过。搜索首次添加文件和歌词选文件后均未等到主窗获焦 | `review-wayland.log` |
| WSLg XCB | 4/5 通过。搜索预览第二条建议时，动效停止后列表已关闭，主窗未激活、搜索框失焦，模型仍有两行。尚未发出回车 | `review-xcb.log` |

P3 继续跟踪。两组桌面专项首轮和复审均未全过。此前未修改的搜索基线跟踪（`baseline.log`）中可见选择器创建后未收到键盘进入即销毁，本轮要求完整焦点往返。XCB 本次失焦不能解释所有历史播放项等待超时。后续在原生桌面复验，跟踪选择器销毁、主窗激活和弹窗关闭次序，不以重试或跳过焦点断言替代验收。

## 第八批第六轮交互复验

2026-12-21，基线 `dev@c961dc0`。Clang Release、WSLg Wayland、Fusion，沿用种子 `2858949179`。

- UX-03 在本地播放桌面入口按系统语言加载嵌入的简体中文资源。仅覆盖搜索相关的 9 个 LocalPlayback 条目，共用文案也会切换。构建机提供 Qt LinguistTools（Arch 的 `qt6-tools`）时生成 QM，组件测试按 zh_CN 加载该文件。缺少工具时应用保留英文，测试保留模拟翻译。真实输入法候选与读屏待验。
- 第五轮 P3 已复验。设置 `TONEFERRY_TEST_SEARCH_CAPTURE=build/ux-sixth/search`，连续采集后 `search-en-mid.png` 和 `search-zh_CN-mid.png` 同时存在，内容不同。
- UX-04 三主题空库 960×600，在首次移动焦点前检查滚动条处于起点，样例和打开文件操作完整可见。用 Tab 从样例经打开文件、本地音源开关、字号走到资料库，Shift+Tab 原路返回。播放后再核对样例按钮与打开文件之间的焦点往返。
- UX-05 P2 修复前。同步歌词暂停定位至 1400 ms，滚动到底后切到同为 24 行的纯文本。预期新文档从首行开始，实际滚动值 1965，最小值 0，等待后仍失败。`StageView::refresh_fullscreen` 的文档换代分支清空行和跟随计时器，未显式重置视口。
- 修复前本地 `build/ux-sixth/search-home.log` 3 例 907 条断言通过，`lyrics.log` 499 条中 498 条通过。失败项为新增滚动断言，播放次数、旧行样式及当前行检查通过。
- 修复后仅在重建歌词列表时调用现有列表的 `scrollToTop()`，随后的同步歌词定位仍按当前行执行。依据 [UI-F06](../../docs/18-桌面UI组件审查.md) 保持现有控件边界。离屏桌面及架构 CTest 13/13 通过，覆盖同曲五秒保护、跨曲归顶、首页、搜索、队列和设置，见 `build/ux-sixth/ctest.log`。
- Wayland 与离屏测试并行时，歌词用例关闭选文件窗口后等待主窗获焦超时（`fix.log`），串行复跑也出现过（`serial.log`），均未进入滚动断言。独立跟踪可见选择器销毁后等待期内未收到主窗的键盘进入事件（`isolated.log`）。保留焦点断言，随后独立复跑歌词 499 条断言通过（`wayland-lyrics.log`）。
- 同种子离屏截图专项 4 例 1457 条断言通过（`offscreen.log`）。XCB 组合用例中同名建议回车后等待播放项和添加按钮就绪曾超时（`xcb.log`），单独复跑搜索 2 例 586 条断言通过（`xcb-search.log`）。两项间歇超时按 P3 跟踪，后续分别记录主窗焦点交接、播放项与按钮状态，尚不能确认原因。
- 最后一次 Wayland 串行组合复验（`final.log`）4 例通过 3 例，歌词与首页通过，搜索在两次选文件后等待搜索框获焦超时。与前述还焦问题一并跟踪，组合验收仍未通过。

## 第八批第五轮交互复验

2026-12-21，基线 `2fe7344`，Clang Release、Fusion、英文界面。按[主界面交互动效](../../docs/02-UI设计文档.md#主界面交互动效)复核。

WSLg Wayland 专项种子 `2858949179` 首次在歌词设置按钮 `timing->hasFocus()` 等待超时。单独等待激活仍复现窗口失焦。Wayland 跟踪观察到文件选择器关闭后主窗重新获焦，之后仍可能收到键盘离开事件。测试现等待主窗与文件选择器完成焦点交接，并将手动滚动五秒保护与键盘导航拆为独立窗口，保留按钮焦点断言。失焦的外部触发原因未确认。

复审后 Release 构建与 7 项相关 CTest 通过。相同种子连续三轮通过，每轮 4 例、1395 条断言，核对 18 个独立 PNG 文件。日志与截图位于本地 `build/ux-fifth/review-split/`。

- UX-03 仅在测试中翻译搜索框和队列，核对无障碍名称、同名建议的序号、焦点及 Esc 恢复。预编辑从 yin 更新至 ying 再取消，检查原查询词、Ctrl+K 与播放次数。正式中文资源、真实候选窗口及读屏仍待验证。
  - P3 延期。中英文搜索中间帧共用 `-mid.png`，连续采集可能覆盖。下次搜索取证前按语言区分文件名，验证两份截图均保留。
- UX-04 三主题下在 960×600 空库先按自然布局验证 Tab 和 Shift+Tab 在样例和打开文件按钮之间往返。再临时增加内容最小高度，滚动到底部确认目标完全不可见，切换焦点后检查滚动条回移和目标完整可见。恢复最小高度后再打开文件。使用长文件名复验 100% 和 200% 字号。截图使用 `TONEFERRY_TEST_BREAKPOINT_CAPTURE` 前缀，追加 `-home-title-主题-字号-宽度-阶段.png`。阶段依次为 initial、wide、return，保留 960 → 1280 → 960 的全部截图。
- UX-05 从纯文本切到同步歌词，定位到第二行并确认已加粗、前景和背景画刷均生效，再切回同样行数的纯文本，检查旧字重和前景、背景均已清除。全屏进出淡入和歌词颜色过渡按 [SDK 审查](../../docs/18-桌面UI组件审查.md#第八批第五轮复核)延期。

## 第八批第四轮交互复验

2026-12-21，对照 `e5a9b3b` 与 `c337740`，按[交互表](../../docs/02-UI设计文档.md#主界面交互动效)和[页面稿](../../design/toneferry-page-set-v1.md)复验。Clang Release、英文界面、Fusion。本地截图位于 `build/ux-fourth/{before,after}`。

- UX-03 桌面（P2）在同名结果中按下方向键预览，输入法预编辑 yin，按 Ctrl+K，再提交“音”。基线只剩“音”，现为“same音”，未启动播放，提交后 Ctrl+K 可全选。使用 Qt 输入事件，真实输入法与中文界面另验。
- UX-04 资料库（P3）首页和资料库各有一条最近播放时，正常点击移开后基线两处均保留选择，取消按压本就能恢复。现两种操作均无残留选中项，键盘焦点和播放次数保持。对照 recenthomeRecentPlays.png 和 recentlocalRecentPlays.png。
- UX-05 播放（P3）对照 source.png 和 timing.png，原面板直接显示。现取 75 ms 帧（追加 .mid.png），核对来源从右侧 12 px 入场、退场 40 ms 反向位置连续、关闭动效立即复位、Esc 立即还焦。歌词设置首帧先处理布局事件再检查横向滚动条，960×600、200% 字号另验终态与键盘滚动。初次截图在处理布局前出现横条，未确认实际显示时存在该问题。
- 导航（P2，主控）首轮全量种子 `3785627972` 在 960 宽深色用例再次出现停止后页面效果仍启用。新用例在透明度通知内同步关闭动效，修改前六组均重启动画。修复后复验三主题、960 与 1280 两种起始宽度。该同步路径可复现相同症状，原偶发失败的具体事件顺序未确定。

```sh
p="$PWD/build/ux-fourth/after"
mkdir -p "$p"
QT_QPA_PLATFORM=offscreen QT_STYLE_OVERRIDE=Fusion \
TONEFERRY_TEST_SOURCE_CAPTURE="$p/source.png" TONEFERRY_TEST_TIMING_CAPTURE="$p/timing.png" \
TONEFERRY_TEST_RECENT_CAPTURE="$p/recent" TONEFERRY_TEST_SEARCH_CAPTURE="$p/search" \
build/release/toneferry_desktop_local_playback_tests 'fullscreen queue panel*,desktop co-selects*,desktop routes share*,desktop search*'
```

## 第八批第三轮交互复验

2026-12-21，以 `78fae58` 和第三轮集成树对照 [壳层稿](../../design/svg/toneferry-shell-v1.svg)及 [交互表](../../docs/02-UI设计文档.md#主界面交互动效)。Clang Release，英文、Fusion、offscreen。截图在本地 `build/ux-third/{before,after}`，下列命令复验修改后状态。

- UX-03（P3，桌面）在 960×600、100% 对照 `home-100-960.png`，搜索框从 310 px 扩至 440 px，中心与窗口对齐。另验 1280 宽、断点两侧、200% 可见性及三主题路由切换。
- UX-04（P3，资料库）播放 original.flac 后首次收藏，`library-first.png` 对照原本直接显示与淡入 75 ms。检查 150 ms 时长、透明度中间值、切页中断、回页和刷新不重播、禁用时零次启动。收藏按钮禁用后焦点回到可用的历史开关。
- UX-04（P2，播放）全屏 Ctrl+L 加入一项，聚焦列表后 Delete。原先焦点到关闭按钮，现回到添加入口，两处列表清空。再加入三项，删除末行，焦点保留在新末行，全程不启动播放。工作区独立删除还焦仍需实机复验。

```sh
p="$PWD/build/ux-third/after"
mkdir -p "$p"
QT_QPA_PLATFORM=offscreen QT_STYLE_OVERRIDE=Fusion \
TONEFERRY_TEST_MOTION_CAPTURE="$p/motion" TONEFERRY_TEST_BREAKPOINT_CAPTURE="$p/home" \
TONEFERRY_TEST_QUEUE_CAPTURE="$p/queue.png" TONEFERRY_TEST_LIBRARY_CAPTURE="$p/library" \
build/release/toneferry_desktop_local_playback_tests 'UI-14 route indicator*,UI-14 keeps navigation*,desktop routes share*,fullscreen queue panel*'
```

集成复核中，离屏种子 `1846000235` 在 960 宽深色切换后出现一次指示条停止、页面透明效果仍启用（P2）。单独重跑未复现。`5f3657c` 在自然完成时显式提交终态，避免残余效果阻止收藏淡入。WSLg Wayland 种子 `223131198` 在 Ctrl+L、连续选文件及窗口还焦处出现时序失败（P2）。共享用例清空多选残留，并在窗口取得焦点后发送键盘事件。离屏连续选文件需主动激活主窗。两种环境分开复验，保留原有断言。原生桌面、中文、读屏及帧耗时仍待验证。

## 第八批第二轮交互复验

2026-12-21，Clang Release，英文离屏。对照 `49ebd4c`，在 `8030dfe` 复跑以下命令。5 项 5847 条断言通过。首页 960×600、200% 回顶后两个操作完整可见。搜索、队列在入场 75 ms 取帧，另验同名结果高亮和播放态。离屏截图不证明原生帧率或读屏效果。

```sh
d="$PWD/build/ux-motion/after"
mkdir -p "$d"
QT_QPA_PLATFORM=offscreen QT_STYLE_OVERRIDE=Fusion \
TONEFERRY_TEST_QUEUE_CAPTURE="$d/queue.png" TONEFERRY_TEST_SEARCH_CAPTURE="$d/search" \
TONEFERRY_TEST_BREAKPOINT_CAPTURE="$d/home" build/release/toneferry_desktop_local_playback_tests \
  'UI-14 keeps navigation*,UI-14 home keeps*,fullscreen queue panel*,desktop search refreshes*,UI-18 preserves*'
```

## 已采集的生产 Qt 窗口

在仓库根运行，参数可指向其他工作树已有的 Release 文件。

```sh
sh notes/spikes/capture-ux-home.sh build/release/toneferry_desktop
```

脚本用独立 HOME、私有 D-Bus 和 Qt minimal 插件运行三秒。输出目录在 build 下，保留二进制摘要、启动日志及帧序列。打开最后完整帧确认窗口、文案和状态。超时结束只为停止采集，不能证明正常关停或原生桌面渲染。

- Arch，qt6-base 6.12.1-2，fluent-qt 1.13.4-2，C.UTF-8 英文、浅色、默认字号、比例 1。复用已有 Release，未确认构建来源提交。二进制 SHA-256 为 `49217fc4464f4f086239149692e64fb3900a47af03f61ba783a63c06c981bfab`。
- 无受信公钥的构建目录直接启动，host.start 返回 Forbidden。两次 960×600 末帧 SHA-256 均为 `eed8ca9b9d57e77d023131a9c1908d4d6bf9ae3ecd98692d40282b526c28928f`。首页主操作为 Repair local source，左栏折叠，底栏显示安装包不可用。
- UX-03 待核对。此时看不到音量滑块。[队列刷新](../../src/ui/desktop/view/playback_queue.cpp) 按队列版本是否存在切换整个选项栏。用户在该状态无法调整音量。用有效音源和可编辑队列再测 1024、1023、960 三档，检查内嵌音量滑块及键盘操作。故障态不能代替 UI-14 播放态断言。

## 待采集与复验

由 TF-P002 在同一安装树按下表取证。先记录候选提交、包摘要、Qt 与 Fluent-Qt 版本、会话、字体、逻辑尺寸、缩放、主题、语言和测试数据。每次改前改后复用同一配置和数据副本。使用随包样例及一首带长曲名、封面和同步歌词的本地夹具，登记文件摘要。避免使用个人曲库。

| 交接 | 对照依据 | 操作和预期 |
|---|---|---|
| UX-02 | [语义 Token](../../design/tokens/toneferry-tokens.json) | 逐页比字体、间距、图标、前景与背景，记录 Fluent-Qt 对应组件及差异 |
| UX-03 | shell-v1 | 打开首页、输入搜索、播放长曲名。检查导航、标题栏焦点、底栏和音量 |
| UX-04 | shell-v1、search-dropdown-v1、search-v1 | 空库首启、播放后重启、搜索曲名、再输入无匹配字符串。资料库和队列按 02 核对入队及刷新，缺独立稿处不作像素判定 |
| UX-05 | immersive-2d-v2、settings-v1、appearance-v1 | 播放中进出全屏，核对歌词和进度连续；切主题、调字号并重启，核对持久化及保存失败反馈 |

以上 [SVG](../../design/svg/) 文件以 toneferry- 开头，画布 1440×900。先在同尺寸对稿，再按 1280×800、1200/1199、1100/1099、1024/1023 和 960×600 核对响应行为。断点对保持高度 800。UX-06 补浅色、深色、跟随系统，中英文，100% 和 200% 字号及键盘、读屏。逐项登记前后帧路径、预期、实际、影响、严重级别、负责人及复验结果。

## 集成复验 · 测试签名空库态

已有离线构建含测试签名 ZIP。使用新安装前缀和私有 PipeWire 虚拟输出，其他截图参数同上。直接隔离 HOME 而不提供音频服务会得到 AudioDeviceUnavailable，不能用作正常空库基线。

```sh
prefix=$(mktemp -d "$PWD/build/ux-installed.XXXXXXXX")
cmake --install build/ci-offline --prefix "$prefix" --component ToneFerryDesktop
dbus-run-session -- scripts/with_ci_audio.sh sh notes/spikes/capture-ux-home.sh "$prefix/bin/toneferry_desktop"
```

主控复验 host.start 为 Ok。960×600 首页可见 Play sample、Open file 和底栏音量滑块，未播放。测试包 ZIP SHA-256 为 `777c6e2a90d02a8650afc7a8955f41e8b2031061039cd3b036b1c56bb0a3916d`，安装程序二进制为 `98861f8421c14bf0474064306dc3a90993836bc75cf28fd5ba4eae57c949bf4d`，末帧为 `80b59d257d908061abc7e73db5c85808f34ca8c673e4bbbd6a085c41d0b27560`。这是既有产物的采集验证，未确认源码提交。正式签名和原生设备另验。

## UX-03 取证 · 960×600 长曲名播放

沿用上节安装版、虚拟输出、语言与字号。下列命令在空白配置中打开重命名的 [40 秒 FLAC](../../tests/fixtures/keyboard_seek.flac)，SHA-256 为 `8854f95ae6df23a5456021bc10c3680cb89219831a2c825251c2d2878d560471`。

```sh
dbus-run-session -- scripts/with_ci_audio.sh sh notes/spikes/capture-ux-home.sh "$prefix/bin/toneferry_desktop" playing
```

- 启动返回 Ok。通过私有 MPRIS 核对曲名、Playing 状态及 Position 递增，实测 149000 → 703000 微秒。末帧 SHA-256 为 `1c5ff86df6c2c6e2c2206f67914f0a3b6a2440ebf769a39b828b6892842a239d`。进度会变化，复验看布局及状态，不要求逐像素一致。
- 实际底栏曲名末尾省略，传输控制、进度、内嵌音量滑块、静音、输出、队列和全屏入口均可见。首页大标题换行至四行以上，卡片下部超出首屏，需要滚动复核。原先故障态缺滑块的现象在正常播放态未复现。
- 空库回归末帧摘要不变。playing 缺虚拟输出套接字时退出码为 2。当前 minimal 仅抓取启动后的帧，桌面命令行只支持打开文件，不能直接导航。队列、搜索、设置、全屏页和 1023/1024 断点仍需交互会话或 Qt 组件测试驱动。此次未验证真实听感。

## 组件断点取证

构建 Release 的 toneferry_desktop_local_playback_tests 后执行 `bash notes/spikes/capture_components.sh build/release`。使用 Qt offscreen、Fusion 与组件测试中的可控输出，目录由脚本首行打印。截图只作组件布局证据，安装版播放态单列。

[UI-14 断点用例](../../tests/component/desktop_local_playback.cpp)在 100% 和 200% 字号下检查 1440×900、1280×800、1200/1199、1100/1099、1024/1023（断点对高度 800），再以高度 600 复核窄窗和恢复宽窗。断言覆盖导航折叠、焦点、音量滑块及可见按钮完整性。另取全屏、歌词偏移、队列、音源、收藏和长标题。搜索、设置各状态和原生读屏仍待取证。

**P2 · UX-04**。主控复验安装版 960×600 长标题，进度从 127000 增至 639000 微秒，底栏控件可见。首页曲名多行换行后卡片下段移出首屏。由桌面线在 UX-04 检查键盘滚动可达性及标题行数，复验同一长标题、两档字号和 960×600 首屏。未据截图认定操作不可达。

### UX-04 · 首页长曲名修正

TF-P002 使用 Fluent-Qt 1.13.4 的 `textfields::Label`，按 TitleLarge 角色响应字号。队列曲名单行右侧省略，保留控件全文和显式无障碍名称，空库引导语继续换行。没有新增原生控件回退。底栏及其他页面不变。

组件用例 `UI-14 home keeps a long title accessible on one line` 使用与安装版相同的长文件名，按 100% 和 200% 字号分别调整到 960 → 1280 → 960，检查省略状态、完整名称及主操作获取焦点后的可见区域。组件采集脚本输出 `window-home-title-字号-宽度.png`。主控复验 89 条断言通过。焦点断言不覆盖实际读屏发音或完整 Tab 顺序。

集成时发现 OpenFile 模式隐藏 homePrimaryAction，改为检查实际可用的 Play sample。关闭文件选择框后重新激活测试窗口。队列出现时保留布局最小尺寸，防止标题与操作被压扁；200% 字号下让滚动区显示获得焦点的操作。安装版 960×600、100% 字号长曲名截图显示单行省略及两个完整操作，UX-04 本项 P2 关闭。

### UX-01／UX-05 · 搜索建议与设置分类

TF-P002 对照 [搜索下拉](../../design/svg/toneferry-search-dropdown-v1.svg)、[外观](../../design/svg/toneferry-appearance-v1.svg) 和 [本地设置切片](../../docs/02-UI设计文档.md#统一设置页面)。原有字号保存、外观保存及音源状态文字跟随 Qt 窗口字体，和同卡的 Fluent 正文采用不同缩放基准。本轮统一使用 Fluent-Qt 1.13.4 的 Label 正文和 Primary 文字色，保留换行、焦点接收和保存后归还逻辑。未新增控件回退。

运行上节组件采集脚本后逐项复核，保留换肤前后重复字号的独立帧。

- `settings-category-{Appearance,Sources,Devices,Diagnostics}.png` 对应 Ctrl+, 后按 Tab 和空格切换四个本地分类。检查分类选中、键盘焦点及右侧内容一致。独立播放设置页尚未提供，设备页不能作为该稿验收。
- `settings-轮次-字号-{appearance,menu,search,suggestions}.png` 按 100、125、150、175、200、100、200 顺序采集 960×600 窗口。第 4 轮后显式切换深色。检查无障碍开关可见、设置反馈字体与 Body 一致、搜索框居中。查询 flac，核对 Été-音乐.flac 所在建议行是否完整。Fluent AutoSuggestBox 建议列表单独取帧，窗口截图可能不含独立弹层。
- 脚本要求上述 32 个新文件均非空。此处仅覆盖本地已入队歌曲的建议，最近查询、独立结果页和原生读屏仍待验证。跨字号以相同状态比较，不能把窄窗直接与 1440×900 稿做像素差分。

第四批复审发现隐藏的外观和音源反馈文字在切换字号后仍沿用旧值。更新设置字体时直接按各 Label 的 Fluent 角色解析字体，五档字号断言通过。9 项组件测试通过，共采集 75 张截图。抽查 200% 深色外观页和建议行，字号保存反馈、可访问性开关和多语言文件名可见。尚未逐张完成视觉验收，不能据此关闭 UX-01。

### UX-01 · 同名曲目与搜索范围（第五批）

[本地主窗口切片](../../docs/02-UI设计文档.md)仅开放标题栏搜索。[提交处理](../../src/ui/desktop/component/playback_workspace.cpp)解析当前建议并请求播放，未导航到独立搜索结果页。清空输入后建议模型为零行，最近播放的曲目也不能作为最近查询取证。待查询历史与独立路由开放后，分别复验空输入时历史顺序和提交后结果页面，再与对应稿件比较。

组件采集脚本通过 Fluent-Qt AutoSuggestBox 的现有建议列表取帧。向队列添加两个目录下的 same.flac，输入 same，先按两次下箭头选第二项，再重新输入并按一次选第一项。每次回车前检查当前索引并保存 `search-selected-1.png`、`search-selected-0.png`，回车后按队列项 ID 验证播放目标。截图仅覆盖弹层。

复核使用 d4dbb04 的 Release 依赖与单独编译的组件测试（测试翻译单元 -O0）。Qt offscreen、Fusion 下 `[desktop-settings]` 15 例、3024 条断言通过。P2 采集时序问题已修正，按键后立即取帧会截到上一行的动画，等待 300 ms 后两帧的选中标记依次位于 Queue 2 和 Queue 1，第二帧还显示 Recent plays 1。抽查 100% 和深色 200% 的 Été-音乐.flac 建议，文件名和队列位置均可见。原生键盘和读屏仍待验证。

### UX-01 · 浅色外观页窄窗对稿（第六批）

2026-12-21，基线 `8b01ae6`。复用第五批 Qt offscreen、Fusion 英文组件帧。两棵工作树的 `settings-1-100-appearance.png` SHA-256 均为 `bbf721c7831e171be7271d3c7b820f8224b0cd5ff7e9c059c2f1bf381b3aed06`。运行上文组件采集脚本，取第一轮 100% 字号外观帧。用 `rsvg-convert -w 960 design/svg/toneferry-appearance-v1.svg > build/appearance-reference.png` 将浅色稿等比缩至 960×600 并排查看。稿件仍是宽屏布局，断点按 [02 本地设置切片](../../docs/02-UI设计文档.md#统一设置页面) 判断。

- 稿件四列主题、浅色选中。实图两列，跟随系统选中，浅色显示。字号、动画效果 On、跟随系统复选框及无障碍模式 Off 均可辨认。动效采用本地切片规定的正向开关。当前帧无曲目播放，稿件的播放态与强调色编辑不在本次验收范围。
- 窄窗已滚动，顶部看不到外观分类选中项和主题标题，第一排主题边框部分移出视口。另查 `settings-category-Appearance.png`，该帧为 960×752，分类选中和主题组完整。用户在窄窗查看下方开关时缺少当前分类提示。UX-01 待复验同尺寸首次进入、Tab 到底再 Shift+Tab 返回分类时，焦点与选中项能否完整回到视口。仅凭两张不同高度的静帧无法判定焦点丢失。

### UX-01 · 外观分类键盘回访（第七批）

2026-12-21，`ed5fc07` 与第五批桌面生产源码相同。单独编译修改后的组件用例时 Clang 在读取模块时崩溃，改用第五批已有组件二进制和临时 Qt 探针。Qt offscreen、Fusion、英文浅色、字号 100%。在 `desktop settings categories expose keyboard focus and accessible selection` 的默认字号分支，Ctrl+, 打开设置，首次抓取 Appearance 分类时将窗口调整为 960×600。三次取帧均确认该尺寸。此路径覆盖打开后缩窗，未覆盖在窄窗内首次打开。

1. 记录当前 Appearance 按钮，再用 QTest 对当前焦点控件连续发送 Tab，直到 `settingsAccessibilityMode` 获焦。随后发送 Shift+Tab 直到原按钮获焦。按键间隔 60 ms，每站等 300 ms 取帧。
2. 起点、11 次 Tab 后、11 次 Shift+Tab 后，目标控件的 `hasFocus()` 均为真，`visibleRegion().boundingRect() == rect()` 均成立，Appearance 始终选中。下滚后分类移出视口，返回后分类选中标记、文字和 Theme 标题重新可见。未复现返回时焦点控件被裁切。
3. 该用例原有 371 条断言通过。以上三站为额外探针观测，不计入断言数。原生键盘和读屏仍待复验。

### UX-02／03／04 · 第八批首轮

2026-12-21，从 `80971d6` 的本地主窗口出发，参照 [shell-v1](../../design/svg/toneferry-shell-v1.svg) 和 [02 侧栏交互](../../docs/02-UI设计文档.md#侧栏选中动效)。Qt offscreen、Fusion、英文，Clang Release 和 Fluent-Qt 1.13.4-2。下列结果只覆盖这次变更的交互。

| 位置 | 改前 | 改后与证据 |
|---|---|---|
| 侧栏 | 左边框跟随 checked 瞬时跳变。新增测试在两个宽度均找不到滑动条 | 选中状态同步生效。通过 45 ms 中间帧验证位置和两行底色，未完成时点击设置，从当前位置重新起步。禁用动画、跨断点和字号变化时直接对齐 |
| 首页 | 只入队后 Open queue 与 Play sample 同时使用强调色，新增断言失败 | 只强调 Open queue，实际开始播放后样例恢复强调。既有按钮和 Tab 顺序不变 |
| 底栏 | 换曲直接刷新标题 | 首曲直接显示，换曲仅标题淡入。外部媒体命令切歌时检查焦点仍在搜索框，禁用后结束当前动画且下次切换不再启动 |

在仓库根复验，截图写入本地构建目录。导航文件名中的宽度为初始宽度，主题 1／2／3 分别对应浅色、深色和高对比。home、mid、settings 为 100% 字号起始、45 ms 以及改选终态。large 为切换到另一宽度后的 200% 字号。检查三主题时应区分焦点底色与实际选中条。

```sh
mkdir -p build/ux-eight/after
export QT_QPA_PLATFORM=offscreen QT_STYLE_OVERRIDE=Fusion
TONEFERRY_TEST_MOTION_CAPTURE="$PWD/build/ux-eight/after/motion" \
    build/release/toneferry_desktop_local_playback_tests 'UI-14 route indicator*,desktop routes share*,external media commands*'
TONEFERRY_TEST_BREAKPOINT_CAPTURE="$PWD/build/ux-eight/after/home" \
    build/release/toneferry_desktop_local_playback_tests 'UI-14 keeps navigation*,UI-14 home keeps*'
```

待验项包括原生键盘和读屏、中文界面、实际帧耗时及连续换曲的动态取证。960×600、200% 字号下首页空库引导占用较多纵向空间，后续 UX-04 对照初始滚动位置和主操作可达性，不以静帧推断按钮不可达。

## 第八批第十一轮长曲名复验

2026-12-21，UX-06。在有窗口管理器的 XCB 会话从仓库根目录执行。使用 Release 组件测试的录制输出替身，无需真实音频设备。先按第十轮准备 AT-SPI、GLib 和 D-Bus。

```sh
mkdir -p build/ux-eleven
cc -Wall -Wextra -Werror notes/spikes/check_search_atspi.c -o build/ux-eleven/probe \
  $(pkg-config --cflags --libs atspi-2 gobject-2.0)
bash notes/spikes/check_recent_atspi.sh build/ux-eleven/probe
```

Fluent-Qt 1.13.5-2，Xvfb 1440×960、Openbox、Fusion，窗口 960×600。首页和资料库各按 Home、Down、Up，独立进程按 PID 查询可见的 Recent plays 列表，两行均为列表项，完整名称依次以 02.flac、01.flac、02.flac 结尾。连续三轮各 131 项断言通过。进程内同时检查焦点、空选择与播放项未变化。跨进程只核对角色和指定行全名，尚未验证语音播报。

前期在 1.13.4-2 直连 XCB 上，三次重复中一次列表失焦，另两次通过。P3 跟踪项为在原生桌面记录活动窗口与焦点变化，确认是否存在外部窗口抢焦。未放宽原断言。负对照给预期文件名追加 .wrong，探针返回 1，组件测试按预期失败。

## 第八批第十二轮交互复验

2026-12-21，集成头 `ccc9756`，Arch、Fluent-Qt 1.13.5-2、Clang Release。记录位于本地 `build/ux-twelve/`。生产代码和依赖关系未变。桌面组件测试、模型测试、模块布局和注释检查共 13 项通过，见 `main/final-ctest.log`。选文件和建议弹窗见[焦点复验](picker-focus.md)。

### UX-06 长曲名与读屏

沿用第十一轮的 probe 编译命令。第一条在空闲的 KDE Wayland 会话运行，第二条需独立的 Orca 51.2 测试环境、Xvfb、xauth 和 Openbox，不加载 Python speechd 或 Spiel。脚本创建临时 HOME 和私有总线。

```sh
TONEFERRY_TEST_RECENT_PLATFORM=wayland bash notes/spikes/check_recent_atspi.sh build/ux-eleven/probe
notes/spikes/check_recent_orca.sh build/ux-eleven/probe
```

直连初测三轮两轮出现失焦，最终三轮各 131 条断言通过，隔离 XCB 复跑也通过。缺少 Wayland 套接字时返回 2。P3 焦点波动仍需关联活动窗口记录。

Orca 启用后，按键可能异步到达。原同步检查两次在 Down 后失败，现按目标行等待，仍核对焦点、空选择和当前播放项。读屏专项在两条历史记录写入后暂停录制替身，避免等待播报时触发超时。集成复跑 135 条断言通过，见 `main/orca.log`。两页 Home 时核对列表名称，Down、Up 分别核对完整的 01.flac、02.flac 播报文本。未验证有声输出。

**P3 数量播报**。AT-SPI 两页均有两行，Orca 首页报 2 项、资料库报 1 项。暂停后仍复现，脚本只断言列表名称和曲名。下一轮对照切页时的对象路径、子项变化事件与可见行，确认数量差异发生在哪一层。

### UI-14 播放中导航

在有 Openbox 的独立 Xvfb 1440×960 会话中，从仓库根运行下列命令。需要 PipeWire、WirePlumber 和 wpctl。未提供私有输出时脚本返回 2。

```sh
dbus-run-session -- bash scripts/with_ci_audio.sh bash notes/spikes/check_playback_motion.sh
```

TF-P004 三轮 18 次首页到队列切换，动画完成信号耗时 144.47–160.19 ms。主控在集成头重跑 960、1280 两种宽度和三种主题，614 条断言通过。六次耗时 154.54–157.49 ms，位置从 63 ms 前进到 149 或 213 ms，进度条与快照一致，当前项不变。见 `main/motion-final.log`。Qt 使用私有 PipeWire 空输出，数据不代表合成器呈现时间或实机出声。

## 第八批第十三轮交互复验

2026-12-21，Arch KDE Wayland、Fluent-Qt 1.13.5-2，集成头 `5e516ee`。主控重建 Release 桌面和组件测试，11 项桌面回归与 2 项架构检查全部通过。以下日志在本地 `build/ux-thirteen/main/`。

### UX-06 两条历史的可见性

按上轮 Orca 命令复跑。旧布局在资料库仅保证一行高度，Orca 51.2 排除了未显示的第二项，新增数量断言在进入资料库时失败。第一次调整后已报两项，但第二行底部坐标 77 超出 72 像素高的视口。现按 Fluent ListView 的前两行实际高度、上下间距和边框计算最小高度，继续使用外层页面滚动。导航前检查两行的垂直边界，避免按 Down 后滚动掩盖问题。

`orca-final.log` 通过 147 条断言。两页都生成两项及完整曲名的播报文本。结论限于两首歌的无声测试。长列表计数、实际听感和日志中的失效对象路径仍待独立核对。选择器另见[焦点记录](picker-focus.md)，主控复跑 `focus-final.log` 通过 87 条断言及两次焦点往返。

### UI-14 播放期间的 Wayland 帧回调

在已有 KDE Wayland 会话运行，先将显示套接字转为绝对路径，再进入私有音频环境。

```sh
socket=${WAYLAND_DISPLAY:-wayland-0}
case "$socket" in /*) ;; *) socket="$XDG_RUNTIME_DIR/$socket" ;; esac
WAYLAND_DISPLAY="$socket" QT_IM_MODULE=compose dbus-run-session -- bash scripts/with_ci_audio.sh \
  bash notes/spikes/check_playback_motion.sh build/ux-thirteen/playback wayland
```

三轮共 18 次切页，主窗口有 154 对匹配的帧请求和回调，每次 8 至 9 对。按单调时钟记录管道读取时间，只统计请求与回调均落在动画期间的配对，排除起始 1 ms 的截断误差。136 个相邻回调间隔中位数 16.683 ms，包含日志管道调度开销。主控 `play-final.log` 复跑 614 条断言通过。合成器公布了 wp_presentation，但未观察到客户端请求反馈，不能从帧回调推断实际呈现时间。私有空输出不覆盖实机出声。

## 第八批第十四轮交互复验

2026-12-21，集成头 `0fe1f0e`，Release。桌面、架构与本地 FLAC 共 22 项通过。日志见本地 `build/ux-fourteen/main/`。KDE 原生文件选择器六次取消和还焦见[专项复验](picker-focus.md#第十四轮-kde-原生选择器取消与还焦)。

### UX-06 五曲导航与可见计数

按第十一轮重新编译 AT-SPI 探针，在第十二轮无声 Orca 51.2 环境中运行。保持 960×600，按 Home、Down、Up、End，逐行核对目标名称、角色、可见状态和列表总数。默认双曲仍按前三个键执行。

```sh
TONEFERRY_TEST_LONG_HISTORY=1 notes/spikes/check_recent_orca.sh build/ux-eleven/probe
notes/spikes/check_recent_orca.sh build/ux-eleven/probe
```

五次选择器操作后，原测试轮询期间未按时收到首条列表播报。改为 QSignalSpy 等待探针退出，使界面事件循环继续处理跨进程请求，仍使用 7 秒截止。五曲连续三轮通过，主控复跑 184 条断言通过，双曲 147 条通过。以下两项 P3 保持开放。

- **长列表数量**。五曲时首页和资料库的 AT-SPI 树均有 5 行，初始 SHOWING 分别为 4、2，Orca 分别报 4、2。End 均能到达并生成第五首的完整曲名。专项核对的是可见数量与播报文本的关系。后续评估总数描述及重复播报风险，仍待实际听感验证。
- **切页后的失效路径**。三轮在首页末行播报与资料库列表播报之间，Orca 对旧首页末行路径的失效查询分别为 131、131、133 次。切页触发 load_page，清空首页数据并重置列表模型。下一轮对照焦点离开和模型重置的先后顺序，暂不据此判定根因。
