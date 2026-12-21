# UX-03 选择器还焦与搜索建议关闭次序

2026-12-21，TF-P002，第八批第十二轮。基线 `c52e5de`，Arch Linux、KWin 6.8.4-3、Qt 6.12.1-2、Fluent-Qt 1.13.5-2、Release、Fusion。P3 继续跟踪。

## 复跑

在空闲的 KDE Wayland 会话从仓库根运行 `bash notes/spikes/check_picker_focus.sh`。脚本打开测试窗口，仅向测试控件发送 Qt 事件。第十二轮在 `build/ux-twelve/desktop/` 为每轮生成独立目录，保留过滤后的协议事件、断言及选中行截图。运行期间切换窗口可能影响结果。与其他需要前台焦点的测试串行运行。

[搜索用例](../../tests/component/desktop_local_playback.cpp)固定种子 2858949179，连续添加两首同名文件。每次选择器获得键盘焦点后接受文件，调用主窗 activateWindow 并等待还焦。首次 Esc 立即关闭建议并清空模型，保留查询，第二次 Esc 清空查询。重新输入，分别预览索引 1 和 0，等待动效停止，再核对弹窗、当前行、搜索框焦点和回车播放项。测试采用录制输出替身，禁用了系统原生对话框，仅覆盖真实桌面上的 Qt 文件选择器。

## 结果

直连 Wayland 脚本三轮中两轮各通过 87 条断言。失败轮 `r1.txt` 中观察到两条不同路径。

- 两次选择器均设置了主窗为父窗口，销毁后分别约 18 和 21 毫秒收到主窗键盘进入。索引 1 播放成功。索引 0 的建议先打开，随后出现主窗 wl_keyboard.leave，动效结束时主窗不活跃、搜索框失焦、建议已关闭，模型仍有三行。
- 同一进程随后重新创建主窗。选择器获焦后约 0.7 毫秒收到键盘离开，约 7 毫秒后才销毁。随后约 5 秒未见主窗键盘进入，等待还焦失败。此轮不能归为选择器销毁后才丢失焦点。

独立 Xvfb 1440×960 与 Openbox 对照采用同一测试命令、截图条件及种子，改用 XCB 并移除 Wayland 日志过滤，三轮各通过 87 条断言，见本地 `x1.log` 至 `x3.log`。直连失败时的焦点接收方未知，不能据此确定应用或合成器责任。下一步配合桌面活动窗口记录分别核对这两条路径，并用实际桌面程序复验系统文件对话框。保留现有焦点断言，不引入强制抢焦。

## 第十三轮窗口归属复验

2026-12-21，基线 `b233128`，沿用上轮桌面、种子和用例。脚本现需 GNU awk，默认输出至 `build/ux-thirteen/desktop/`。按 Wayland 的 get_xdg_surface、get_toplevel 和 set_parent 关联测试进程内的窗口。只在本用例中将有父窗口的顶层窗口标为选择器，父窗口标为主窗。首次建立父子关系前的窗口标为 toplevel，销毁后收到的 nil 保留为 unknown。脚本不采集其他应用的窗口信息，也不保留按键数据。

四次直连均通过 87 条断言。八次选择器获焦后销毁，均由对应父窗口接收键盘进入，客户端两条事件间隔为 15.65 至 18.22 毫秒。第四轮两次选择器复用同一表面编号，按各自的创建与销毁顺序区分。日志见本地 `wayland1.txt` 至 `wayland4.txt`。

随后增加两次完整往返的计数检查，使用第十二轮已有协议日志离线验证。两份成功日志均通过，失败日志中首次异常离开主窗，下一次离开选择器，三次打开只完成两次往返，检查失败。另从成功日志中去掉主窗键盘进入事件，检查同样失败。该计数依赖当前 Wayland 客户端日志格式和 Qt 选择器销毁顺序，失败时须结合原用例断言判断。

本轮未复现失焦。历史失败时未观察到测试进程内新的键盘进入，无法确定外部接收方。P3 保持开放，系统原生文件对话框仍待验证。

## 第十四轮 KDE 原生选择器取消与还焦

2026-12-21，基线 `e938e11`，沿用 Arch KDE Wayland、Qt 6.12.1-2 和 KWin 6.8.4-3。[独立探针](native_picker_focus.cpp)复用[播放器](../../src/ui/desktop/app/local_playback.cpp)中以宿主为父窗口、WindowModal、ExistingFiles、FLAC/LRC 过滤及异步 open 的设置。使用普通 Qt 宿主和两个按钮隔离平台行为，不接入产品 UI，不修改 Fluent-Qt 控件选择。与前两轮不同，允许平台提供原生对话框。以下命令在空闲 Wayland 会话从仓库根执行，需安装 KDE 的 Qt 平台主题插件。

```bash
set -eo pipefail
d="$PWD/build/ux-fourteen/desktop"
mkdir -p "$d"
g++ -std=c++23 -fPIC -Wall -Wextra -Werror notes/spikes/native_picker_focus.cpp \
    -o "$d/probe" $(pkg-config --cflags --libs Qt6Widgets Qt6Test)
for n in 1 2 3; do
    profile=$(mktemp -d "$d/profile.XXXXXXXX")
    QT_QPA_PLATFORM=wayland QT_QPA_PLATFORMTHEME=kde HOME="$profile" \
        XDG_DATA_HOME="$profile/data" XDG_CONFIG_HOME="$profile/config" \
        XDG_STATE_HOME="$profile/state" XDG_CACHE_HOME="$profile/cache" \
        WAYLAND_DEBUG=client timeout 25 "$d/probe" 2>&1 |
        grep -E '^round |^rejected |^No |wl_keyboard#[0-9]+\.(enter|leave)\(|xdg_toplevel#[0-9]+\.(set_parent|destroy)\(' |
        sed -E 's/, array\[.*$//g' | tee "$d/$n.log"
done
```

每个进程连续复用同一选择器两次。仅启动时显式聚焦打开按钮，QTest 向该按钮发送空格。待进程内活动窗口获得键盘焦点并确认为 KFileWidget 的宿主，向该窗口发送 Esc。目录为临时空目录，未选择文件，取消后没有调用 activateWindow 或 setFocus。退出码 2 表示缺少 Wayland、临时目录或无法确认已获焦的 KDE 原生选择器，不能算通过。

三轮均通过，六次实际后端均为 KDEPlatformFileDialog，transientParent 均为宿主。每次取消恰好增加一次 rejected，accepted 始终为零，选择器隐藏、宿主激活且原按钮获焦。客户端记录的选择器顶层销毁至主窗键盘进入间隔为 10.78 至 21.13 毫秒。该证据只覆盖 KDE 进程内原生对话框的取消路径。独立进程 portal、完整 Fluent-Qt 主窗与选定文件后的建议弹窗仍须分别验证，P3 继续跟踪。
