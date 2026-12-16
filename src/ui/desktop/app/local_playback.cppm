export module ToneFerry.UI.Desktop.LocalPlayback;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Platform.Arch.LocalPlaybackSession;

export import ToneFerry.UI.Desktop.PlaybackViewModel;

export namespace tone_ferry::ui::desktop
{

/** en: Only failure to load the bundled Fluent-Qt resources raises this startup error.
 * zh_CN: 仅在无法加载随包 Fluent-Qt 资源时抛出此启动错误。 */
class FluentResourceError final : public std::runtime_error
{
public:
    /** en: Carries a fixed diagnostic without any user data.
     * zh_CN: 携带不含用户数据的固定诊断信息。 */
    FluentResourceError() : std::runtime_error{"Fluent-Qt resources unavailable"}
    {
    }
};

/** en: Local playback window for the Qt application thread. The session and sample must outlive shutdown.
 * zh_CN: 在 Qt 应用线程使用的本地播放窗口；会话和样例文件须存活到关停完成。
 */
class LocalPlayback
{
public:
    /** en: Borrows the session and its application-wide VM on the owner thread; both must outlive the window.
 * Throws FluentResourceError if the Fluent-Qt resources cannot be loaded.
 * zh_CN: 在拥有者线程借用会话及其应用级 VM；两者均须比窗口长寿。Fluent-Qt 资源无法加载时抛出 FluentResourceError。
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
    /** en: On the UI thread after start, activate the window and accept a validated batch of absolute FLAC
     * paths for ordered playback. Empty input only activates. Busy rejects overflow and closing windows.
     * Admission does not guarantee playback. Stop, disable and shutdown cancel queued requests.
     * zh_CN: 启动后在 UI 线程激活窗口，接收已校验的 FLAC 绝对路径批次。空批次仅激活。
     * 积压超限或关闭中返回 Busy。接收不保证起播，停止、停用或关停时取消待处理批次。 */
    [[nodiscard]] core::application::Status open_files(std::vector<std::filesystem::path> files);

    /** en: On the UI thread, replace the observer called after each delivered playback snapshot. The shell
     * owns the callback until replacement or shutdown. Detach with {} before any borrowed listener dies.
     * Do not poll, dispatch, throw, or destroy the shell from the callback.
     * zh_CN: 在 UI 线程替换播放快照交付后的观察者。窗口持有回调至下次替换或关停，借用的监听器销毁前
     * 须用 {} 解除。回调内不能轮询、派发、抛异常或销毁窗口。 */
    void set_media_refresh(std::function<void()> refresh);

    /** en: After start, report independent registration outcomes to Diagnostics on the UI thread.
     * No bus objects are retained. Ignored after shutdown.
     * zh_CN: 启动后在 UI 线程向诊断页报告两项服务各自的注册结果。不保留总线对象，关停后忽略。 */
    void set_bus_availability(bool forwarding, bool media);

    /** en: After the shared session accepts an external command, wake its existing UI pump. Pass true
     * only for Stop to discard waiting opens. UI thread only. Ignored during shutdown.
     * zh_CN: 共享会话接纳外部命令后，在 UI 线程唤醒既有轮询。仅停止命令传 true 以丢弃待打开批次。
     * 关停期间忽略。 */
    void media_command_accepted(bool stopped);

    /** en: On the UI thread, queue the same close request as the window button. Dropped on teardown.
     * zh_CN: 在 UI 线程排队请求与窗口按钮相同的关闭流程，销毁时丢弃未处理的请求。 */
    void close_window();

    /** en: Stops UI event delivery and shuts down the playback session.
 * zh_CN: 停止界面事件交付并关停播放会话。
 */
    [[nodiscard]] core::application::Status shutdown();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} /* namespace tone_ferry::ui::desktop */
