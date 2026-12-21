export module ToneFerry.UI.Desktop.HomePage;

import std;
import ToneFerry.UI.Desktop.LocalRoutes;

import ToneFerry.UI.Desktop.ViewTypes;

export namespace tone_ferry::ui::desktop::view_detail
{
/** en: The shell owns all references. The page manages the sample button accent.
    Home actions execute synchronously on the UI thread.
    zh_CN: 由窗口持有全部借用对象。页面管理样例按钮的强调样式。首页操作在 UI 线程同步执行。 */
struct HomeHost
{
    QWidget&                        page_;
    QPushButton&                    open_;
    fluent::basicinput::Button&     playSample_;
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
    /** en: Show the action, title and saved position in milliseconds without starting playback.
    zh_CN: 呈现当前操作、标题和保存位置（毫秒），不发起播放。 */
    virtual void render(HomeAction mode, const QString& title, std::uint32_t positionMs, bool pending) = 0;
    /** en: Set the source description shared with settings.
    zh_CN: 设置与设置页共享的音源说明。 */
    virtual void set_source(const QString& summary) = 0;
    /** en: Copy the committed history projection. An empty snapshot hides the caption, queue link and list.
     * zh_CN: 复制已提交的历史投影，空快照同时隐藏标题、队列入口和列表。 */
    virtual void show_recent(const HomeViewModel& model) = 0;
};

/** en: Mount once into the borrowed page. Release before destroying the shell.
    zh_CN: 在借用的页面上挂载一次。销毁窗口前释放。 */
[[nodiscard]] std::unique_ptr<HomePage> make_home_page(HomeHost host);
} /* namespace tone_ferry::ui::desktop::view_detail */
