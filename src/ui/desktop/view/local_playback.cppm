export module ToneFerry.UI.Desktop.LocalPlayback;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Platform.Arch.LocalPlaybackSession;

export import ToneFerry.UI.Desktop.PlaybackViewModel;

export namespace tone_ferry::ui::desktop
{

/** en: Local playback window for the Qt application thread. The session and sample must outlive shutdown.
 * zh_CN: 在 Qt 应用线程使用的本地播放窗口；会话和样例文件须存活到关停完成。
 */
class LocalPlayback
{
public:
    /** en: Borrows the session and its application-wide VM on the owner thread; both must outlive the window.
 * zh_CN: 在拥有者线程借用会话及其应用级 VM；两者均须比窗口长寿。
 */
    LocalPlayback(platform::arch::LocalPlaybackSession&                    session,
                  PlaybackViewModel<platform::arch::LocalPlaybackSession>& playback, std::filesystem::path sample);
    /** en: Shuts down the window before releasing its widgets.
 * zh_CN: 先关停窗口，再释放其控件。
 */
    ~LocalPlayback();
    LocalPlayback(const LocalPlayback&)            = delete;
    LocalPlayback& operator=(const LocalPlayback&) = delete;

    /** en: Shows the window even if startup fails, with unavailable actions disabled.
 * zh_CN: 即使启动失败也显示窗口，并禁用不可用的操作。
 */
    [[nodiscard]] core::application::Status start();
    /** en: Stops UI event delivery and shuts down the playback session.
 * zh_CN: 停止界面事件交付并关停播放会话。
 */
    [[nodiscard]] core::application::Status shutdown();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} /* namespace tone_ferry::ui::desktop */
