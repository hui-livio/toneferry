export module ToneFerry.UI.Desktop.HomePage;

import std;
import ToneFerry.UI.Desktop.LocalRoutes;

extern "C++"
{
    class QWidget;
    class QPushButton;
    class QComboBox;
    class QLabel;
    class QString;
    class QStringListModel;
}

export namespace tone_ferry::ui::desktop::view_detail
{
/** en: The shell owns all references. Home actions execute synchronously on the UI thread.
    zh_CN: 由窗口持有全部借用对象。首页操作在 UI 线程同步执行。 */
struct HomeHost
{
    QWidget&                        page_;
    QPushButton&                    open_;
    QPushButton&                    playSample_;
    QPushButton&                    toggle_;
    QPushButton&                    libraryButton_;
    QLabel&                         fontScaleLabel_;
    QComboBox&                      fontScale_;
    QLabel&                         fontScaleStatus_;
    std::function<void(HomeAction)> activate_;
};

/** en: Home presentation, owned by the window and used only on its thread.
    zh_CN: 首页展示由窗口持有，仅在窗口线程使用。 */
class HomePage
{
public:
    virtual ~HomePage() = default;
    /** en: Reflect the current action and title without starting playback.
    zh_CN: 呈现当前操作和标题，不发起播放。 */
    virtual void render(HomeAction mode, const QString& title, bool pending) = 0;
    /** en: Set the source description shared with settings.
    zh_CN: 设置与设置页共享的音源说明。 */
    virtual void set_source(const QString& summary) = 0;
    /** en: Borrow the history caption until the home page is destroyed.
    zh_CN: 借用历史标题直至首页销毁。 */
    virtual QWidget& recent_label() = 0;
    /** en: Borrow the history list until the home page is destroyed.
    zh_CN: 借用历史列表直至首页销毁。 */
    virtual QWidget& recent_list() = 0;
    /** en: Borrow the UI-thread model used for committed history reads.
    zh_CN: 借用展示已提交历史记录的 UI 线程模型。 */
    virtual QStringListModel& recent_rows() = 0;
};

/** en: Mount once into the borrowed page. Release before destroying the shell.
    zh_CN: 在借用的页面上挂载一次。销毁窗口前释放。 */
[[nodiscard]] std::unique_ptr<HomePage> make_home_page(HomeHost host);
} /* namespace tone_ferry::ui::desktop::view_detail */
