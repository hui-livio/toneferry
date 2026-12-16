export module ToneFerry.UI.Desktop.LibraryPage;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.LocalPlaybackSession;
import ToneFerry.UI.Desktop.LocalRoutes;
import ToneFerry.UI.Desktop.PlaybackViewModel;

extern "C++"
{
    class QWidget;
    class QTabWidget;
    class QPushButton;
    class QTimer;
    class QStringListModel;
}

export namespace tone_ferry::ui::desktop::view_detail
{
/** en: UI-thread dependencies borrowed until page destruction. The shell owns the shared projections,
 * picker, command pump and home widgets. Callback targets must outlive the page.
 * zh_CN: 在 UI 线程借用依赖直至页面销毁。窗口拥有共享投影、选择器、命令泵与首页控件，
 * 回调目标的生命周期必须覆盖页面。 */
struct LibraryHost
{
    QWidget&                                                 owner_;
    QTabWidget&                                              pages_;
    QWidget&                                                 homePage_;
    QWidget&                                                 homeRecentLabel_;
    QWidget&                                                 homeRecent_;
    QStringListModel&                                        homeRows_;
    QPushButton&                                             libraryButton_;
    QTimer&                                                  pump_;
    const bool&                                              closing_;
    platform::arch::LocalPlaybackSession&                    session_;
    PlaybackViewModel<platform::arch::LocalPlaybackSession>& playback_;
    QueueViewModel<platform::arch::LocalPlaybackSession>&    queueVM_;
    HomeViewModel&                                           homeVM_;
    SearchViewModel&                                         searchVM_;
    std::function<void()>                                    pollSnapshot_;
    std::function<void()>                                    clearSearch_;
    std::function<void()>                                    refreshSearch_;
    std::function<void(core::domain::TrackId)>               chooseReplacement_;
    std::function<void(core::application::Status)>           submitQueue_;
};

/** en: Favorites and history on the UI thread. Destroy before the tab host and its shared dependencies.
 * zh_CN: UI 线程的收藏与历史页。须在页签宿主与共享依赖之前销毁。 */
class LibraryPage
{
public:
    /** en: Disconnect controls and discard late results on the UI thread.
     * zh_CN: 在 UI 线程断开控件连接并丢弃迟到结果。 */
    virtual ~LibraryPage() = default;

    /** en: Borrow the page root for tab placement until destruction.
     * zh_CN: 借用页面根控件供页签装配，直至页面销毁。 */
    [[nodiscard]] virtual QWidget& widget() = 0;

    /** en: Wire controls once after tab placement, before the first load.
     * zh_CN: 页签装配后、首次加载前连接控件，仅调用一次。 */
    virtual void setup_library() = 0;

    /** en: Invalidate previous reads on every route change. Refresh only Home or Favorites.
     * zh_CN: 切换路由时使旧读取失效，仅刷新首页或收藏。 */
    virtual void load_page() = 0;

    /** en: Refresh the active Home projection after playback changes without clearing visible rows.
     * zh_CN: 播放变化后刷新活动首页投影，不提前清空可见行。 */
    virtual void refresh_home() = 0;

    /** en: Re-evaluate actions when queue admission changes without changing selection.
     * zh_CN: 队列受理状态变化时重新判断可用操作，保持选中项。 */
    virtual void update_favorite_actions() = 0;

    /** en: Reserve a full history row after a committed font change.
     * zh_CN: 字号提交后为历史列表预留完整一行。 */
    virtual void refresh_row_height() = 0;

    /** en: Report whether the library is polling the shared session for receipts.
     * zh_CN: 返回曲库是否正在轮询共享会话以接收回执。 */
    [[nodiscard]] virtual bool pump_active() const = 0;

    /** en: Stop polling and invalidate reads before the shell drains the session. Safe to repeat.
     * zh_CN: 窗口排空会话前停止轮询并使读取失效，允许重复调用。 */
    virtual void shutdown() = 0;
};

/** en: Construct the owned page on the UI thread. Allocation failures propagate to the shell.
 * zh_CN: 在 UI 线程创建由调用方独占的页面，分配失败向窗口传播。 */
[[nodiscard]] std::unique_ptr<LibraryPage> make_library_page(LibraryHost host);
} /* namespace tone_ferry::ui::desktop::view_detail */
