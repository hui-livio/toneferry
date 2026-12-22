export module ToneFerry.UI.Desktop.PlaybackBar;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.LocalPlaybackSession;
import ToneFerry.UI.Desktop.PlaybackViewModel;

import ToneFerry.UI.Desktop.ViewTypes;

export namespace tone_ferry::ui::desktop::view_detail
{
/** en: The shell lends its controls and VM on the UI thread until bar destruction. Bind every callback;
 * none may destroy the bar synchronously. Its parent-owned layout must outlive the borrowed controls.
 * zh_CN: 窗口在 UI 线程借出控件和 VM 至控制栏销毁。须绑定所有回调，不得在回调中同步销毁控制栏。
 * 父窗口拥有的布局必须比借用控件长寿。 */
struct BarHost
{
    QWidget&                                                 window_;
    QWidget&                                                 content_;
    PlaybackViewModel<platform::arch::LocalPlaybackSession>& playback_;
    const bool&                                              closing_;
    QLabel&                                                  time_;
    QLabel&                                                  duration_;
    QPushButton&                                             favoriteCurrent_;
    QLabel&                                                  status_;
    QPushButton&                                             resumeSaved_;
    QPushButton&                                             previous_;
    QPushButton&                                             pause_;
    QPushButton&                                             next_;
    QPushButton&                                             stop_;
    QPushButton&                                             openDevices_;
    QPushButton&                                             openQueue_;
    QWidget&                                                 optionsBar_;
    QPushButton&                                             repeat_;
    QPushButton&                                             shuffle_;
    QPushButton&                                             muted_;
    QSlider&                                                 volume_;
    std::function<void(core::domain::PlaybackOptionsPatch)>  changeOptions_;
    std::function<void(core::application::Status)>           submitQueue_;
    std::function<void(const QString&)>                      showStatus_;
    std::function<void(int)>                                 showTime_;
    std::function<void(bool)>                                compactNavigation_;
    std::function<void(QWidget*)>                            openStage_;
};

/** en: A single bar shared by the workspace and stage. All calls run on the UI thread.
 * zh_CN: 工作区和舞台共用同一个控制栏。所有操作均在 UI 线程执行。 */
class PlaybackBar
{
public:
    /** en: Destroy after the stage stops filtering the progress slider and before shell teardown.
     * zh_CN: 舞台停止过滤进度条事件后、窗口拆除前销毁。 */
    virtual ~PlaybackBar() = default;

    /** en: Borrow the slider even before setup. Stop using it before the bar is destroyed.
     * zh_CN: 可在装配前借用进度条，在控制栏销毁前结束使用。 */
    virtual QSlider& progress() = 0;
    /** en: Build once and borrow the action row for the stage entry until bar destruction.
     * zh_CN: 仅构建一次，借用操作行挂载舞台入口，直至控制栏销毁。 */
    virtual QBoxLayout& setup() = 0;
    /** en: Borrow the mounted layout slot for fade coordination after setup.
     * zh_CN: 装配后借用布局占位控件以协调淡出。 */
    virtual QWidget& slot() = 0;
    /** en: Borrow the mounted transport frame after setup.
     * zh_CN: 装配后借用播放控制框架。 */
    virtual QWidget& frame() = 0;
    /** en: Copy the full title. Pass false for a placeholder so the first track appears immediately.
     * zh_CN: 复制完整标题。使用占位文字时传入 false，确保首曲立即显示。 */
    virtual void set_title(const QString& displayTitle, bool hasTrack) = 0;
    /** en: Recolor mounted playback icons after the window palette changes.
     * zh_CN: 窗口调色板变化后更新已挂载的播放图标颜色。 */
    virtual void refresh_icons() = 0;
    /** en: Reflow the current controls without recreating a pending seek gesture.
     * zh_CN: 原地重排现有控件，保留进行中的定位手势。 */
    virtual void arrange_player_columns() = 0;
    /** en: Suppress duplicate stage entry while the shared controls are in the stage.
     * zh_CN: 舞台显示期间禁止通过共享控制栏重复进入。 */
    virtual void set_stage_active(bool active) = 0;
};

/** en: Construct the bar on the UI thread; the caller owns it and must call setup before showing the window.
 * zh_CN: 在 UI 线程创建控制栏，调用方拥有返回对象，显示窗口前须完成装配。 */
[[nodiscard]] std::unique_ptr<PlaybackBar> make_playback_bar(BarHost host);
} /* namespace tone_ferry::ui::desktop::view_detail */
