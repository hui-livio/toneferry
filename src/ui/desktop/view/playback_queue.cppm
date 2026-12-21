export module ToneFerry.UI.Desktop.QueuePage;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.LocalPlaybackSession;
import ToneFerry.UI.Desktop.LocalRoutes;
import ToneFerry.UI.Desktop.PlaybackViewModel;

import ToneFerry.UI.Desktop.ViewTypes;

export namespace tone_ferry::ui::desktop::view_detail
{
/** en: UI-thread bindings borrowed from the shell. The stage, transport, VM and callback targets
 * must remain alive until this queue is destroyed. Text references are valid only during calls.
 * zh_CN: 在 UI 线程借用窗口绑定。舞台、播放控件、VM 与回调目标须比队列长寿，
 * 文本引用仅在调用期间有效。 */
struct QueueHost
{
    QWidget&                                                 owner_;
    QTabWidget&                                              pages_;
    QWidget&                                                 stage_;
    std::function<void(bool, const QString&)>                setSource_;
    std::function<void(bool)>                                queueOverlay_;
    QTimer&                                                  pump_;
    const bool&                                              closing_;
    PlaybackViewModel<platform::arch::LocalPlaybackSession>& playback_;
    QueueViewModel<platform::arch::LocalPlaybackSession>&    queueVM_;
    QWidget&                                                 optionsBar_;
    QCheckBox&                                               shuffle_;
    QCheckBox&                                               muted_;
    QComboBox&                                               repeat_;
    QSlider&                                                 volume_;
    QPushButton&                                             previous_;
    QPushButton&                                             next_;
    QPushButton&                                             openQueue_;
    QPushButton&                                             openFile_;
    QPushButton&                                             resumeSaved_;
    QLabel&                                                  time_;
    std::function<void()>                                    refreshNavigation_;
    std::function<void()>                                    arrangePlayerColumns_;
    std::function<void()>                                    updateFavoriteActions_;
    std::function<void()>                                    refreshSearch_;
    std::function<void()>                                    focusSearch_;
    std::function<void(core::application::QueueInsertion)>   chooseFile_;
    std::function<void(const QString&)>                      setPlaybackTitle_;
    std::function<void(const QString&)>                      showStatus_;
};

/** en: Two independently focused views over one committed queue. UI thread only.
 * zh_CN: 共享一份已提交队列的两个独立焦点视图，仅限 UI 线程。 */
class QueuePage
{
public:
    /** en: Destroy before the workspace, stage and borrowed controls.
     * zh_CN: 在工作区、舞台和借用控件之前销毁。 */
    virtual ~QueuePage() = default;

    /** en: Borrow the workspace tab until destruction.
     * zh_CN: 借用工作区页签，直至销毁。 */
    [[nodiscard]] virtual QWidget& widget() = 0;

    /** en: Borrow the stage drawer for placement and visibility checks until destruction.
     * zh_CN: 借用舞台抽屉供装配和可见性检查，直至销毁。 */
    [[nodiscard]] virtual QWidget& stage_queue() = 0;

    /** en: Borrow the status row for placement below the player until destruction.
     * zh_CN: 借用状态行放在播放器下方，直至销毁。 */
    [[nodiscard]] virtual QWidget& status_widget() = 0;

    /** en: Wire both queue lists and shortcuts once before the initial snapshot.
     * zh_CN: 在首份快照前连接两个队列列表和快捷键，仅调用一次。 */
    virtual void setup_queue() = 0;

    /** en: Enter the available queue tab and focus the list or the empty queue's add action without playback.
     * zh_CN: 进入可用队列页签，聚焦列表或空队列的添加操作，不发起播放。 */
    virtual void open_queue_page() = 0;

    /** en: Toggle the stage drawer. Set restoreFocus to false when opening another panel.
     * zh_CN: 切换舞台抽屉，打开其他面板时将 restoreFocus 设为 false。 */
    virtual void show_stage_queue(bool visible, bool restoreFocus = true) = 0;

    /** en: Borrow the committed controls for this render. Preserve each list's selection by ID.
     * zh_CN: 本次渲染借用已提交控件状态，按 ID 保留两处各自的选中项。 */
    virtual void refresh_queue(const platform::arch::LocalQueueControls& controls, bool itemChanged) = 0;

    /** en: Submit an options patch, retaining the committed values until a successful receipt.
     * zh_CN: 提交播放选项变更，收到成功回执前保留已提交值。 */
    virtual void change_options(core::domain::PlaybackOptionsPatch patch) = 0;

    /** en: Poll on successful admission or announce an immediate rejection.
     * zh_CN: 受理成功后启动轮询，立即拒绝时公告错误。 */
    virtual void submit_queue(core::application::Status result) = 0;
};

/** en: Construct both lists on the UI thread. Allocation failures propagate to the shell.
 * zh_CN: 在 UI 线程创建两个列表，分配失败向窗口传播。 */
[[nodiscard]] std::unique_ptr<QueuePage> make_queue_page(QueueHost host);
} /* namespace tone_ferry::ui::desktop::view_detail */
