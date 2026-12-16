export module ToneFerry.UI.Desktop.Workspace;

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Application;
import ToneFerry.UI.Desktop.LocalRoutes;
import ToneFerry.Platform.Arch.LocalPlaybackSession;

extern "C++"
{
    namespace fluent::windowing
    {
    class Window;
    }
    class QWidget;
    class QTabWidget;
    class QVBoxLayout;
    class QLabel;
    class QPalette;
    class QString;
    class QAction;
    class QPushButton;
}

export namespace tone_ferry::ui::desktop::view_detail
{
/** en: Borrow the shell and its routes on the UI thread. Callbacks run synchronously and must outlive the workspace.
    zh_CN: 在 UI 线程借用窗口及路由。回调同步执行，须比工作区长寿。 */
struct WorkspaceHost
{
    fluent::windowing::Window&                            window_;
    QWidget&                                              workspace_;
    QTabWidget&                                           pages_;
    QWidget&                                              homePage_;
    QLabel&                                               volumeIcon_;
    const core::domain::AppearancePreferences&            appearance_;
    SearchViewModel&                                      searchVM_;
    QueueViewModel<platform::arch::LocalPlaybackSession>& queueVM_;
    std::function<void(core::application::Status)>        submit_queue;
    std::function<void(const QString&)>                   show_status;
    std::function<void(int)>                              choose_theme;
    std::function<void(int)>                              open_settings;
    std::function<void()>                                 update_theme;
};

/** en: Title bar, navigation and search. Mount once before the first refresh.
    zh_CN: 标题栏、导航与搜索。首次刷新前挂载一次。 */
class Workspace
{
public:
    virtual ~Workspace() = default;
    /** en: Bind the three borrowed pages after constructing them.
    zh_CN: 构造完毕后绑定三个借用页面。 */
    virtual void setup_workspace(QVBoxLayout& shell, QWidget& queue, QWidget& library, QWidget& settings) = 0;
    /** en: Borrow the title bar theme button.
    zh_CN: 借用标题栏主题按钮。 */
    virtual QPushButton& skin() = 0;
    /** en: Borrow the menu slots populated during setup.
    zh_CN: 借用装配时填入的菜单动作槽。 */
    virtual std::array<QAction*, 4>& actions() = 0;
    /** en: Synchronize route selection and availability without moving focus.
    zh_CN: 同步路由选中与可用性，不移动焦点。 */
    virtual void refresh_navigation() = 0;
    /** en: Refresh only matches of the current query.
    zh_CN: 仅刷新当前查询的结果。 */
    virtual void refresh_search() = 0;
    /** en: Clear the query before a privacy change.
    zh_CN: 隐私设置变化前清空查询。 */
    virtual void clear_search() = 0;
    /** en: Use the logical window width to choose the navigation rail.
    zh_CN: 使用窗口逻辑宽度确定导航布局。 */
    virtual void resize_navigation(int width) = 0;
    /** en: Reduce gaps when the player occupies multiple rows.
    zh_CN: 播放栏占用多行时缩小间距。 */
    virtual void compact_navigation(bool stacked) = 0;
    /** en: Measure the search field after applying the window font.
    zh_CN: 窗口字体生效后测量搜索框。 */
    virtual void update_fonts() = 0;
    /** en: Resolve icons and search theme from the borrowed palette.
    zh_CN: 从借用的调色板解析图标与搜索主题。 */
    virtual void apply_palette(const QPalette& palette) = 0;
    /** en: Report the latest system theme notification.
    zh_CN: 返回最近一次系统主题通知是否为深色。 */
    virtual bool dark_system() const = 0;
};

/** en: Create an unmounted workspace. Destroy before the host window.
    zh_CN: 创建未挂载的工作区，在宿主窗口之前销毁。 */
[[nodiscard]] std::unique_ptr<Workspace> make_workspace(WorkspaceHost host);
} /* namespace tone_ferry::ui::desktop::view_detail */
