module;

#include <QAccessible>
#include <QFrame>
#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QItemSelectionModel>
#include <QLabel>
#include <QPushButton>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSlider>
#include <QStringListModel>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QVariantAnimation>
#include <FluentQt/components/basicinput/Button.h>
#include <FluentQt/components/collections/ListView.h>
#include <FluentQt/components/dialogs_flyouts/ContentDialog.h>
#include <FluentQt/components/foundation/MotionPolicy.h>
#include <FluentQt/components/textfields/Label.h>
#include <FluentQt/design/Animation.h>

module ToneFerry.UI.Desktop.QueuePage;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.LocalPlaybackSession;
import ToneFerry.UI.Desktop.LocalRoutes;
import ToneFerry.UI.Desktop.PlaybackViewModel;
import ToneFerry.UI.Desktop.ViewSupport;

namespace tone_ferry::ui::desktop::view_detail
{
namespace
{
namespace app     = core::application;
namespace domain  = core::domain;
namespace arch    = platform::arch;
using ShellButton = fluent::basicinput::Button;
using QueueList   = fluent::collections::ListView;

class QueueView final : public QWidget, public QueuePage
{
public:
    explicit QueueView(QueueHost host) : QWidget{&host.owner_}, host_{std::move(host)}
    {
    }

    ~QueueView() override
    {
        /* en: Disconnect before destruction of the actions captured by the selection handlers.
           zh_CN: 在选中回调使用的操作控件析构前断开连接。 */
        disconnect(queueList_.selectionModel(), nullptr, this, nullptr);
        disconnect(stageQueueList_.selectionModel(), nullptr, this, nullptr);
    }

    QWidget& widget() override
    {
        return *this;
    }

    QWidget& stage_queue() override
    {
        return stageQueue_;
    }

    QWidget& status_widget() override
    {
        return queueStatus_;
    }

    void setup_queue() override;
    void open_queue_page() override;
    void submit_queue(app::Status result) override;
    void refresh_queue(const arch::LocalQueueControls& controls, bool itemChanged) override;
    void change_options(domain::PlaybackOptionsPatch patch) override;
    void show_stage_queue(bool visible, bool restoreFocus = true) override;

private:
    void setup_stage_queue();
    void update_workspace_queue();
    void render_motion(double progress);
    void settle_motion();
    bool eventFilter(QObject* target, QEvent* event) override;
    void show_queue_error(const domain::ServiceError& error);
    void show_options();
    void render_queue_rows(std::optional<domain::QueueItemId> workspace, std::optional<domain::QueueItemId> stage);
    void focus_queue_list(QueueList& list);
    void focus_stage_queue();
    void update_stage_queue_actions();
    void play_stage_queue_row();
    void remove_stage_queue_row();

    QueueHost                 host_;
    QueueList                 queueList_{this};
    fluent::textfields::Label heading_{this};
    QWidget                   emptyPanel_{this};
    fluent::textfields::Label empty_{text("Queue is empty."), this};
    ShellButton               openFile_{text("Open file…"), this};
    ShellButton               search_{text("Go to search"), this};
    ShellButton               addToQueue_{text("Add to queue…"), this};
    ShellButton               playNext_{text("Play next…"), this};
    ShellButton               playQueued_{text("Play selected"), this};
    ShellButton               clearQueue_{text("Clear queue…"), this};
    ShellButton               removeQueued_{text("Remove selected"), this};
    QLabel                    queueStatus_{&host_.owner_};
    QShortcut                 queueShortcut_{QKeySequence{Qt::CTRL | Qt::Key_L}, &host_.owner_};
    QFrame                    stageQueue_{&host_.stage_};

    QLabel                  queueExit_{&host_.stage_};
    QGraphicsOpacityEffect* queueOpacity_{new QGraphicsOpacityEffect{&stageQueue_}};
    QGraphicsOpacityEffect* exitOpacity_{new QGraphicsOpacityEffect{&queueExit_}};
    QVariantAnimation       motion_{&stageQueue_};

    QLabel            stageQueueCount_{text("Queue (0)"), &stageQueue_};
    QLabel            stageQueueEmpty_{text("Queue is empty."), &stageQueue_};
    ShellButton       closeStageQueue_{text("Close queue"), &stageQueue_};
    QueueList         stageQueueList_{&stageQueue_};
    QStringListModel& queueRows_{bind_track_lists(queueList_, text("Playback queue"), &stageQueueList_)};
    ShellButton       stageQueueAdd_{text("Add to queue…"), &stageQueue_};
    ShellButton       stageQueueNext_{text("Play next…"), &stageQueue_};
    ShellButton       stageQueuePlay_{text("Play selected"), &stageQueue_};
    ShellButton       stageQueueRemove_{text("Remove selected"), &stageQueue_};
};

void QueueView::setup_queue()
{
    auto* layout{new QVBoxLayout{this}};
    heading_.setObjectName(QStringLiteral("queueHeading"));
    heading_.setFluentTypography(Typography::FontRole::Subtitle);
    auto* header{new QHBoxLayout{}};
    header->addWidget(&heading_, 1);
    clearQueue_.setObjectName(QStringLiteral("clearQueue"));
    header->addWidget(&clearQueue_);
    layout->addLayout(header);
    empty_.setObjectName(QStringLiteral("queueEmpty"));
    layout->addWidget(&emptyPanel_, 1);
    auto* panel{new QVBoxLayout{&emptyPanel_}};
    panel->addStretch();
    panel->addWidget(&empty_, 0, Qt::AlignCenter);
    auto* shortcuts{new QHBoxLayout{}};
    shortcuts->addStretch();
    shortcuts->addWidget(&openFile_);
    shortcuts->addWidget(&search_);
    shortcuts->addStretch();
    panel->addLayout(shortcuts);
    openFile_.setObjectName(QStringLiteral("queueOpenFile"));
    search_.setObjectName(QStringLiteral("queueGoSearch"));
    openFile_.setIconGlyph(Typography::Icons::Folder);
    openFile_.setEnabled(host_.openFile_.isEnabled());
    host_.openFile_.installEventFilter(this);
    connect(&openFile_, &QPushButton::clicked, &host_.openFile_, &QPushButton::click);
    connect(&search_, &QPushButton::clicked, this, [this] { host_.focusSearch_(); });
    panel->addStretch();
    queueList_.setObjectName(QStringLiteral("localPlaybackQueue"));
    layout->addWidget(&queueList_, 1);
    auto* actions{new QHBoxLayout{}};
    for (auto* button : {&addToQueue_, &playNext_, &playQueued_, &removeQueued_})
        actions->addWidget(button);
    layout->addLayout(actions);
    update_workspace_queue();
    addToQueue_.setObjectName(QStringLiteral("addLocalToQueue"));
    playNext_.setObjectName(QStringLiteral("playLocalNext"));
    playQueued_.setObjectName(QStringLiteral("playQueuedItem"));
    removeQueued_.setObjectName(QStringLiteral("removeQueuedItem"));
    queueStatus_.setObjectName(QStringLiteral("queueStatus"));
    queueStatus_.setTextFormat(Qt::PlainText);
    queueStatus_.setWordWrap(true);
    connect(&addToQueue_, &QPushButton::clicked, this, [this] { host_.chooseFile_(app::QueueInsertion::Append); });
    connect(&playNext_, &QPushButton::clicked, this, [this] { host_.chooseFile_(app::QueueInsertion::Next); });
    connect(queueList_.selectionModel(), &QItemSelectionModel::currentChanged, this, [this](const QModelIndex& index) {
        const int row{index.row()};
        playQueued_.setEnabled(host_.queueVM_.editable() && row >= 0);
        removeQueued_.setEnabled(host_.queueVM_.editable() && row >= 0);
    });
    connect(&playQueued_, &QPushButton::clicked, this, [this] {
        if (auto result{host_.queueVM_.play_selected(queueList_.currentIndex().row())})
            submit_queue(std::move(*result));
    });
    connect(&removeQueued_, &QPushButton::clicked, this, [this] {
        if (auto result{host_.queueVM_.remove_selected(queueList_.currentIndex().row())})
        {
            if (*result && removeQueued_.hasFocus())
                queueList_.setFocus();
            submit_queue(std::move(*result));
        }
    });

    connect(&clearQueue_, &QPushButton::clicked, this, [this] {
        using Dialog = fluent::dialogs_flyouts::ContentDialog;
        /* en: A closing dialog remains owned until deferred deletion. Reject repeated activations
           throughout that interval and submit only an explicit destructive choice.
           zh_CN: 关闭中的对话框要等延迟删除后才释放。此期间拒绝重复触发，仅显式确认后提交清空。 */
        const auto revision{host_.queueVM_.revision()};
        if (!revision || host_.closing_ || host_.owner_.findChild<Dialog*>(QStringLiteral("queueConfirmation")))
            return;
        auto* confirm{new Dialog{&host_.owner_}};
        confirm->setObjectName(QStringLiteral("queueConfirmation"));
        confirm->setAttribute(Qt::WA_DeleteOnClose);
        confirm->setTitle(text("Clear queue"));
        confirm->setContent(
            new fluent::textfields::Label{text("Stop playback and remove all tracks from the queue?"), confirm});
        confirm->setPrimaryButtonText(text("Clear queue"));
        confirm->setCloseButtonText(text("Cancel"));
        confirm->setDefaultButton(Dialog::Close);
        connect(confirm, &QDialog::finished, this, [this, revision](int answer) {
            if (host_.closing_)
                return;
            if (answer == Dialog::ResultPrimary)
            {
                queueList_.setFocus();
                submit_queue(host_.queueVM_.clear(*revision));
            }
            else if (clearQueue_.isVisible())
                clearQueue_.setFocus();
        });
        confirm->open();
        /* en: Fluent highlights the default action but Qt routes Return to the focused button.
           Keep keyboard activation non-destructive until the user moves focus explicitly.
           zh_CN: Fluent 高亮默认操作，Qt 则将回车交给焦点按钮。用户主动移焦前应默认取消。 */
        for (auto* button : confirm->findChildren<QPushButton*>())
        {
            const bool cancel{button->text() == confirm->closeButtonText()};
            button->setAutoDefault(false);
            button->setDefault(cancel);
            if (cancel)
                button->setFocus();
        }
    });

    host_.previous_.setEnabled(false);
    host_.next_.setEnabled(false);
    setup_stage_queue();
}

void QueueView::update_workspace_queue()
{
    const int count{queueRows_.rowCount()};
    heading_.setText(text("Playback &queue (%1)").arg(count));
    heading_.setBuddy(count ? static_cast<QWidget*>(&queueList_) : &addToQueue_);
    queueList_.setVisible(count != 0);
    emptyPanel_.setVisible(count == 0);
    playQueued_.setVisible(count != 0);
    removeQueued_.setVisible(count != 0);
    clearQueue_.setVisible(count != 0);
}

void QueueView::submit_queue(app::Status result)
{
    if (result)
    {
        queueStatus_.clear();
        host_.pump_.start(10);
    }
    else
        show_queue_error(result.error());
}

void QueueView::show_queue_error(const domain::ServiceError& error)
{
    const auto message{error.messageKey_ == "library.favoriteSourceMissing"
                           ? text("The favorite’s local file is unavailable. Choose a replacement file.")
                       : error.messageKey_ == "queue.optionsNotSaved"
                           ? text("Playback settings could not be saved. Your previous settings are still in use.")
                       : error.messageKey_ == "queue.conflictRefreshed"
                           ? text("The queue changed. Review the new order and try again.")
                       : error.code_ == domain::ErrorCode::Conflict
                           ? text("The saved selection changed. Restart ToneFerry to reload it.")
                       : error.code_ == domain::ErrorCode::Busy ? text("Wait for the current queue operation.")
                       : error.messageKey_ == "queue.noPlayableSuccessor"
                           ? text("The remaining queue items are unavailable.")
                           : playback_error(error.code_, error.messageKey_)};
    announce_status(queueStatus_, message);
}

void QueueView::show_options()
{
    const auto&          snapshot = host_.playback_.state().snapshot_;
    const QSignalBlocker blocker{host_.volume_};
    if (!host_.volume_.isSliderDown())
        host_.volume_.setValue(static_cast<int>(std::lround(snapshot.options_.volume_ * 100)));
    host_.shuffle_.setChecked(snapshot.options_.shuffle_);
    host_.muted_.setChecked(snapshot.options_.muted_);
    using enum domain::RepeatMode;
    const auto mode{snapshot.options_.repeat_};
    const auto label{mode == Off ? text("Repeat off") : mode == All ? text("Repeat all") : text("Repeat one")};
    host_.repeat_.setText(label);
    host_.repeat_.setAccessibleName(label);
    set_tooltip(host_.repeat_, label);
    playback_icon(host_.repeat_, mode == One ? "one" : "repeat", mode != Off);
    playback_icon(host_.shuffle_, "shuffle", snapshot.options_.shuffle_);
    playback_icon(host_.muted_, snapshot.options_.muted_ ? "muted" : "speaker");
}

void QueueView::change_options(domain::PlaybackOptionsPatch patch)
{
    auto result = host_.playback_.update_options(patch);
    /* en: Do not present a requested setting as saved before the database receipt, even on synchronous rejection.
     * zh_CN: 在数据库回执前不把请求值呈现为已保存，同步拒绝时亦然。 */
    show_options();
    if (result)
        host_.optionsBar_.setEnabled(false);
    submit_queue(std::move(result));
}

void QueueView::render_queue_rows(std::optional<domain::QueueItemId> workspace,
                                  std::optional<domain::QueueItemId> stage)
{
    const auto& rows{host_.queueVM_.rows()};
    const int   count{static_cast<int>(rows.size())};
    const int   previous{queueRows_.rowCount()};
    /* en: Resolve each view by queue item ID before changing labels. Even for duplicate
       titles the old selection must not silently transfer to another item at the same index.
       A focused view follows the successor or new tail if its item disappeared.
       zh_CN: 改名之前按队列项标识分别定位。即使标题相同，也不能把原选择悄悄转给同一行的其他项。
       选中项消失时，持有焦点的视图跟随后继项或新的末项。 */
    const auto prepare{[&](QueueList& list, std::optional<domain::QueueItemId> selected) {
        if (!selected)
            return -1;
        const int  oldRow{list.currentIndex().row()};
        const auto found{std::ranges::find(rows, *selected, &arch::LocalQueueRowView::id_)};
        const int  target{found != rows.end() ? static_cast<int>(found - rows.begin()) : -1};
        if (oldRow != target)
            list.selectionModel()->clear();
        return target < 0 && list.hasFocus() ? std::min(oldRow, count - 1) : target;
    }};
    const int  workspaceRow{prepare(queueList_, workspace)};
    const int  stageRow{prepare(stageQueueList_, stage)};

    /* en: A model reset invalidates pending screen reader queries even on append. Keep
       existing row objects and change only the tail and labels that actually differ.
       zh_CN: 即使仅追加，重置模型也会使读屏软件尚未处理的查询失效。保留原有行对象，
       仅调整尾部行数并更新有变化的文字。 */
    if (count < previous)
        queueRows_.removeRows(count, previous - count);
    else if (count > previous)
        queueRows_.insertRows(previous, count - previous);
    if (!count)
        return;

    int currentRow{};
    for (int index{}; index < count; ++index)
    {
        const auto& row{rows[static_cast<std::size_t>(index)]};
        auto        label{QString::fromUtf8(row.title_)};
        if (row.current_)
        {
            currentRow = index;
            label      = text("Current: %1").arg(label);
        }
        if (row.unavailable_)
            label = text("%1 (unavailable)").arg(label);
        const auto item{queueRows_.index(index, 0)};
        if (item.data().toString() != label)
            queueRows_.setData(item, label);
    }

    const auto restore{[currentRow](QueueList& list, int row) {
        const int target{row >= 0 ? row : currentRow};
        if (list.currentIndex().row() != target || !list.selectionModel()->isSelected(list.currentIndex()))
            list.setSelectedIndex(target);
    }};
    restore(queueList_, workspaceRow);
    restore(stageQueueList_, stageRow);
}

void QueueView::refresh_queue(const arch::LocalQueueControls& controls, bool itemChanged)
{
    const bool visible{controls.revision_.has_value()};
    /* en: Queue availability controls the route and commands. Keep the shared bar's geometry stable.
       zh_CN: 队列可用性决定路由和命令是否开放，共享播放栏始终保留控件位置。 */
    const bool available{visible && !host_.closing_};
    host_.optionsBar_.setEnabled(available && controls.editable_);
    show_options();
    host_.pages_.setTabVisible(host_.pages_.indexOf(this), visible);
    host_.refreshNavigation_();
    setEnabled(available);
    host_.openQueue_.setEnabled(available);
    queueShortcut_.setEnabled(available);
    if (!visible)
        show_stage_queue(false, false);
    const auto workspaceSelection{host_.queueVM_.selected(queueList_.currentIndex().row())};
    const auto stageSelection{host_.queueVM_.selected(stageQueueList_.currentIndex().row())};
    const bool rowsChanged{host_.queueVM_.apply(controls)};
    host_.updateFavoriteActions_();
    addToQueue_.setEnabled(host_.queueVM_.editable());
    clearQueue_.setEnabled(host_.queueVM_.editable());
    playNext_.setEnabled(host_.queueVM_.editable());
    host_.previous_.setEnabled(available && controls.canPrevious_);
    host_.next_.setEnabled(available && controls.canNext_);
    if (rowsChanged)
    {
        host_.refreshSearch_();
        render_queue_rows(workspaceSelection, stageSelection);
    }
    update_stage_queue_actions();
    if (rowsChanged)
    {
        const auto count{queueRows_.rowCount()};
        stageQueueCount_.setText(text("Queue (%1)").arg(count));
        /* en: Resolve empty-state focus after refreshing enabled actions and before hiding the list.
           zh_CN: 先刷新操作可用性，再在隐藏列表前确定空态焦点。 */
        if (count == 0 && stageQueueList_.hasFocus())
            focus_stage_queue();
        if (count == 0 && queueList_.hasFocus() && addToQueue_.isEnabled())
            addToQueue_.setFocus();
        update_workspace_queue();
        stageQueueList_.setVisible(count != 0);
        stageQueueEmpty_.setVisible(count == 0);
    }
    playQueued_.setEnabled(host_.queueVM_.editable() && queueList_.currentIndex().row() >= 0);
    removeQueued_.setEnabled(host_.queueVM_.editable() && queueList_.currentIndex().row() >= 0);
    if (itemChanged || rowsChanged)
    {
        const auto item{
            std::ranges::find(host_.queueVM_.rows(), controls.playbackItem_, &arch::LocalQueueRowView::id_)};
        /* en: A sample or an uncommitted open must not inherit the previous saved file.
           zh_CN: 样例或尚未提交的打开请求不能沿用上一个已保存文件。 */
        const bool saved{item != host_.queueVM_.rows().end() && item->current_};
        const auto name{saved ? QString::fromUtf8(item->title_) : QString{}};
        host_.setSource_(saved, saved && item->unavailable_ ? text("%1 (unavailable)").arg(name) : name);
        if (itemChanged && item != host_.queueVM_.rows().end())
        {
            host_.setPlaybackTitle_(QString::fromUtf8(item->title_));
            host_.resumeSaved_.hide();
            host_.time_.clear();
            host_.duration_.clear();
        }
        else if (itemChanged && !controls.playbackItem_)
        {
            host_.setPlaybackTitle_({});
            host_.time_.clear();
            host_.duration_.clear();
            host_.showStatus_(text("No queue item selected."));
        }
    }
    if (controls.error_)
        show_queue_error(*controls.error_);
}

void QueueView::setup_stage_queue()
{
    host_.openQueue_.setObjectName(QStringLiteral("openPlaybackQueue"));
    host_.openQueue_.setAccessibleName(text("Open playback queue"));
    host_.openQueue_.setEnabled(false);
    queueShortcut_.setEnabled(false);
    stageQueue_.setObjectName(QStringLiteral("fullscreenQueuePanel"));
    stageQueue_.setAccessibleName(text("Playback queue panel"));
    stageQueue_.setFrameShape(QFrame::StyledPanel);
    stageQueue_.setMinimumWidth(240);
    stageQueue_.setGraphicsEffect(queueOpacity_);
    queueOpacity_->setOpacity(1.0);
    queueOpacity_->setEnabled(false);
    queueExit_.setObjectName(QStringLiteral("fullscreenQueueExit"));
    queueExit_.setAttribute(Qt::WA_TransparentForMouseEvents);
    queueExit_.setGraphicsEffect(exitOpacity_);
    queueExit_.hide();
    host_.stage_.installEventFilter(this);
    motion_.setObjectName(QStringLiteral("fullscreenQueueMotion"));
    connect(&motion_, &QVariantAnimation::valueChanged, this,
            [this](const QVariant& value) { render_motion(value.toDouble()); });
    connect(&motion_, &QVariantAnimation::finished, this, &QueueView::settle_motion);
    connect(&fluent::MotionPolicy::instance(), &fluent::MotionPolicy::modeChanged, this, &QueueView::settle_motion);
    closeStageQueue_.setObjectName(QStringLiteral("closeFullscreenQueue"));
    stageQueueList_.setObjectName(QStringLiteral("fullscreenQueueList"));
    stageQueueList_.setWordWrap(true);
    stageQueueEmpty_.setObjectName(QStringLiteral("fullscreenQueueEmpty"));
    stageQueueAdd_.setObjectName(QStringLiteral("fullscreenQueueAdd"));
    stageQueueNext_.setObjectName(QStringLiteral("fullscreenQueueNext"));
    stageQueuePlay_.setObjectName(QStringLiteral("fullscreenQueuePlay"));
    stageQueueRemove_.setObjectName(QStringLiteral("fullscreenQueueRemove"));
    auto* drawer{new QVBoxLayout{&stageQueue_}};
    auto* heading{new QHBoxLayout{}};
    heading->addWidget(&stageQueueCount_, 1);
    heading->addWidget(&closeStageQueue_);
    drawer->addLayout(heading);
    drawer->addWidget(&stageQueueList_, 1);
    drawer->addWidget(&stageQueueEmpty_, 1, Qt::AlignCenter);
    auto* insert{new QHBoxLayout{}};
    insert->addWidget(&stageQueueAdd_);
    insert->addWidget(&stageQueueNext_);
    drawer->addLayout(insert);
    auto* actions{new QHBoxLayout{}};
    actions->addWidget(&stageQueuePlay_);
    actions->addWidget(&stageQueueRemove_);
    drawer->addLayout(actions);
    stageQueue_.hide();
    connect(&host_.openQueue_, &QPushButton::clicked, this, [this] {
        if (host_.stage_.isVisible())
            show_stage_queue(!stageQueue_.isVisible());
        else
            open_queue_page();
    });
    connect(&queueShortcut_, &QShortcut::activated, this, [this] {
        if (host_.stage_.isVisible())
        {
            if (stageQueue_.isVisible())
                focus_stage_queue();
            else
                show_stage_queue(true);
        }
        else
            open_queue_page();
    });
    connect(&closeStageQueue_, &QPushButton::clicked, this, [this] { show_stage_queue(false); });
    connect(&stageQueueAdd_, &QPushButton::clicked, this, [this] { host_.chooseFile_(app::QueueInsertion::Append); });
    connect(&stageQueueNext_, &QPushButton::clicked, this, [this] { host_.chooseFile_(app::QueueInsertion::Next); });
    connect(stageQueueList_.selectionModel(), &QItemSelectionModel::currentChanged, this,
            [this] { update_stage_queue_actions(); });
    connect(&stageQueuePlay_, &QPushButton::clicked, this, [this] { play_stage_queue_row(); });
    connect(&stageQueueRemove_, &QPushButton::clicked, this, [this] { remove_stage_queue_row(); });
    /* en: Route keys through the enabled actions of the focused list only. Holding Delete
       must not remove the successor after a queue refresh.
       zh_CN: 按键只触发当前焦点列表中可用的操作。按住 Delete 不能在刷新后继续移除下一项。 */
    const auto listShortcut{[](QueueList& list, Qt::Key key, QPushButton& action) {
        auto* shortcut{
            new QShortcut{QKeySequence{key}, &list}
        };
        shortcut->setContext(Qt::WidgetShortcut);
        shortcut->setAutoRepeat(false);
        connect(shortcut, &QShortcut::activated, &action, &QPushButton::click);
    }};
    for (auto key : {Qt::Key_Return, Qt::Key_Enter})
    {
        listShortcut(queueList_, key, playQueued_);
        listShortcut(stageQueueList_, key, stageQueuePlay_);
    }
    listShortcut(queueList_, Qt::Key_Delete, removeQueued_);
    listShortcut(stageQueueList_, Qt::Key_Delete, stageQueueRemove_);
}

void QueueView::open_queue_page()
{
    if (host_.closing_ || !host_.queueVM_.revision())
        return;
    host_.pages_.setCurrentWidget(this);
    if (queueRows_.rowCount())
        focus_queue_list(queueList_);
    else if (addToQueue_.isEnabled())
        addToQueue_.setFocus();
    else
        search_.setFocus();
}

void QueueView::focus_queue_list(QueueList& list)
{
    if (const auto current{std::ranges::find(host_.queueVM_.rows(), true, &arch::LocalQueueRowView::current_)};
        current != host_.queueVM_.rows().end())
        list.setSelectedIndex(static_cast<int>(current - host_.queueVM_.rows().begin()));
    list.setFocus();
}

void QueueView::focus_stage_queue()
{
    if (queueRows_.rowCount())
        focus_queue_list(stageQueueList_);
    else if (stageQueueAdd_.isEnabled())
        stageQueueAdd_.setFocus();
    else
        closeStageQueue_.setFocus();
}

bool QueueView::eventFilter(QObject* target, QEvent* event)
{
    if (target == &host_.openFile_ && event->type() == QEvent::EnabledChange)
        openFile_.setEnabled(host_.openFile_.isEnabled());
    if (target == &host_.stage_ && (event->type() == QEvent::Resize || event->type() == QEvent::Hide))
        settle_motion();
    return QWidget::eventFilter(target, event);
}

void QueueView::render_motion(double progress)
{
    const bool entering{!stageQueue_.isHidden()};
    QWidget&   panel{entering ? static_cast<QWidget&>(stageQueue_) : queueExit_};
    auto*      opacity{entering ? queueOpacity_ : exitOpacity_};
    opacity->setOpacity(progress);
    /* en: Recompute from the stage edge so layout passes never accumulate offsets.
     * zh_CN: 每帧按舞台右边缘重新定位，避免布局重排累积偏移。 */
    const int edge{panel.parentWidget()->contentsRect().right() + 1};
    panel.move(edge - panel.width() + qRound(12 * (1 - progress)), panel.y());
}

void QueueView::settle_motion()
{
    motion_.stop();
    queueExit_.hide();
    queueExit_.clear();
    if (queueOpacity_->isEnabled())
    {
        if (!stageQueue_.isHidden())
            render_motion(1.0);
        queueOpacity_->setEnabled(false);
    }
}

void QueueView::show_stage_queue(bool visible, bool restoreFocus)
{
    if (!visible && !restoreFocus)
        settle_motion();
    if (host_.closing_ || stageQueue_.isHidden() != visible ||
        (visible && (!host_.stage_.isVisible() || !host_.openQueue_.isEnabled())))
        return;

    /* en: Reverse from the current frame. On close, immediately remove the real list from focus,
     * hit testing and accessibility. Only a noninteractive image may outlive it for the exit.
     * zh_CN: 从当前帧反向过渡。关闭时立即让真实列表退出焦点、命中与无障碍树的可见范围，
     * 退场期间只保留不可交互的图像。 */
    const double from{motion_.state() == QAbstractAnimation::Stopped ? (visible ? 0.0 : 1.0)
                                                                     : motion_.currentValue().toDouble()};
    settle_motion();
    const int duration{fluent::MotionPolicy::instance().resolvedDuration(
        visible ? Animation::Duration::Fast : 100, (visible || restoreFocus) && !QAccessible::isActive())};
    if (!visible && duration && from > 0.0)
    {
        queueExit_.setParent(stageQueue_.parentWidget());
        queueExit_.setGeometry(stageQueue_.geometry());
        queueExit_.setPixmap(stageQueue_.grab());
        queueExit_.show();
        queueExit_.raise();
    }
    host_.queueOverlay_(visible);
    stageQueue_.setVisible(visible);
    if (visible)
    {
        stageQueue_.raise();
        focus_stage_queue();
    }
    else if (restoreFocus)
        host_.openQueue_.setFocus();

    const double to{visible ? 1.0 : 0.0};
    if (!duration || from == to)
        return;
    motion_.setDuration(duration);
    motion_.setEasingCurve(
        Animation::getEasing(visible ? Animation::EasingType::Decelerate : Animation::EasingType::Accelerate));
    motion_.setStartValue(from);
    motion_.setEndValue(to);
    queueOpacity_->setEnabled(visible);
    render_motion(from);
    motion_.start();
}

void QueueView::update_stage_queue_actions()
{
    const auto selected{stageQueueList_.currentIndex().row()};
    const bool valid{host_.queueVM_.editable() && host_.queueVM_.selected(selected).has_value()};
    stageQueuePlay_.setEnabled(host_.queueVM_.can_play_in_stage(selected));
    stageQueueRemove_.setEnabled(valid);
    stageQueueAdd_.setEnabled(host_.queueVM_.editable());
    stageQueueNext_.setEnabled(host_.queueVM_.editable());
}

void QueueView::play_stage_queue_row()
{
    if (stageQueue_.isVisible() && stageQueuePlay_.isEnabled())
        if (auto result{host_.queueVM_.play_selected(stageQueueList_.currentIndex().row())})
            submit_queue(std::move(*result));
}

void QueueView::remove_stage_queue_row()
{
    if (stageQueue_.isVisible() && stageQueueRemove_.isEnabled())
        if (auto result{host_.queueVM_.remove_selected(stageQueueList_.currentIndex().row())})
        {
            if (*result && stageQueueRemove_.hasFocus())
                stageQueueList_.setFocus();
            submit_queue(std::move(*result));
        }
}

} /* namespace */

std::unique_ptr<QueuePage> make_queue_page(QueueHost host)
{
    return std::make_unique<QueueView>(std::move(host));
}

} /* namespace tone_ferry::ui::desktop::view_detail */
