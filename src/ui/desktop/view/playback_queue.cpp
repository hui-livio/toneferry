#include <QAccessible>
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QFontMetrics>
#include <QFrame>
#include <QGraphicsOpacityEffect>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QListWidget>
#include <QMouseEvent>
#include <QPointer>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QRadioButton>
#include <QResizeEvent>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSlider>
#include <QStackedWidget>
#include <QStringListModel>
#include <QStyle>
#include <QStyleHints>
#include <QStyleOptionSlider>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <FluentQt/components/collections/ListView.h>

#include <FluentQt/components/basicinput/Button.h>
#include <FluentQt/components/basicinput/CheckBox.h>
#include <FluentQt/components/basicinput/ComboBox.h>
#include <FluentQt/components/basicinput/RadioButton.h>
#include <FluentQt/components/foundation/ThemeRegistry.h>
#include <FluentQt/components/windowing/TitleBar.h>
#include <FluentQt/components/windowing/Window.h>

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.UI.Desktop.PlaybackViewModel;
import ToneFerry.UI.Desktop.LocalRoutes;
import ToneFerry.Platform.Arch.LocalPlaybackSession;
import ToneFerry.UI.Desktop.LocalLibraryService;

#include "local_playback_view.hpp"

namespace tone_ferry::ui::desktop::view_detail
{
void LocalPlaybackView::setup_queue()
{
    auto* layout{new QVBoxLayout{&queueSection_}};
    auto* label{
        new QLabel{text("Playback &queue"), &queueSection_}
    };
    label->setBuddy(&queueList_);
    layout->addWidget(label);
    queueList_.setObjectName(QStringLiteral("localPlaybackQueue"));
    queueList_.setAccessibleName(text("Playback queue"));
    queueList_.setMaximumHeight(120);
    layout->addWidget(&queueList_);
    auto* actions{new QHBoxLayout{}};
    for (auto* button : {&addToQueue_, &playNext_, &playQueued_, &removeQueued_})
        actions->addWidget(button);
    layout->addLayout(actions);
    addToQueue_.setObjectName(QStringLiteral("addLocalToQueue"));
    playNext_.setObjectName(QStringLiteral("playLocalNext"));
    playQueued_.setObjectName(QStringLiteral("playQueuedItem"));
    removeQueued_.setObjectName(QStringLiteral("removeQueuedItem"));
    queueStatus_.setObjectName(QStringLiteral("queueStatus"));
    queueStatus_.setTextFormat(Qt::PlainText);
    queueStatus_.setWordWrap(true);
    connect(&addToQueue_, &QPushButton::clicked, this, [this] { choose_queue_file(app::QueueInsertion::Append); });
    connect(&playNext_, &QPushButton::clicked, this, [this] { choose_queue_file(app::QueueInsertion::Next); });
    connect(&queueList_, &QListWidget::currentRowChanged, this, [this](int row) {
        playQueued_.setEnabled(queueVM_.editable() && row >= 0);
        removeQueued_.setEnabled(queueVM_.editable() && row >= 0);
    });
    connect(&playQueued_, &QPushButton::clicked, this, [this] {
        if (auto result{queueVM_.play_selected(queueList_.currentRow())})
            submit_queue(std::move(*result));
    });
    connect(&removeQueued_, &QPushButton::clicked, this, [this] {
        if (auto result{queueVM_.remove_selected(queueList_.currentRow())})
            submit_queue(std::move(*result));
    });

    previous_.hide();
    next_.hide();
}

void LocalPlaybackView::submit_queue(app::Status result)
{
    if (result)
    {
        queueStatus_.clear();
        pump_.start(10);
    }
    else
        show_queue_error(result.error());
}

void LocalPlaybackView::show_queue_error(const domain::ServiceError& error)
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
    queueStatus_.setText(message);
    QAccessibleAnnouncementEvent announcement{&queueStatus_, message};
    QAccessible::updateAccessibility(&announcement);
}

void LocalPlaybackView::show_options()
{
    const auto&          snapshot = playback_.state().snapshot_;
    const QSignalBlocker blocker{volume_};
    if (!volume_.isSliderDown())
        volume_.setValue(static_cast<int>(std::lround(snapshot.options_.volume_ * 100)));
    shuffle_.setChecked(snapshot.options_.shuffle_);
    muted_.setChecked(snapshot.options_.muted_);
    repeat_.setCurrentIndex(static_cast<int>(snapshot.options_.repeat_));
}

void LocalPlaybackView::change_options(domain::PlaybackOptionsPatch patch)
{
    auto result = playback_.update_options(patch);
    /* en: Do not present a requested setting as saved before the database receipt, even on synchronous rejection.
     * zh_CN: 在数据库回执前不把请求值呈现为已保存，同步拒绝时亦然。 */
    show_options();
    if (result)
        optionsBar_.setEnabled(false);
    submit_queue(std::move(result));
}

void LocalPlaybackView::render_queue_rows(QListWidget& list, std::optional<domain::QueueItemId> selected)
{
    const QSignalBlocker blocker{list};
    list.clear();
    int currentRow{-1};
    int selectedRow{-1};
    for (const auto& row : queueVM_.rows())
    {
        auto label{QString::fromUtf8(row.title_)};
        if (row.current_)
        {
            currentRow = list.count();
            label      = text("Current: %1").arg(label);
        }
        if (row.unavailable_)
            label = text("%1 (unavailable)").arg(label);
        if (row.id_ == selected)
            selectedRow = list.count();
        list.addItem(label);
    }
    list.setCurrentRow(selectedRow >= 0 ? selectedRow : currentRow >= 0 ? currentRow : list.count() ? 0 : -1);
}

void LocalPlaybackView::refresh_queue(const arch::LocalQueueControls& controls, bool itemChanged)
{
    const bool visible{controls.revision_.has_value()};
    const bool playerVisibilityChanged{optionsBar_.isHidden() == visible};
    optionsBar_.setVisible(visible);
    optionsBar_.setEnabled(controls.editable_ && !closing_);
    show_options();
    pages_.setTabVisible(pages_.indexOf(&queueSection_), visible);
    refresh_navigation();
    previous_.setVisible(visible);
    next_.setVisible(visible);
    queueSection_.setEnabled(visible && !closing_);
    openQueue_.setVisible(visible);
    openQueue_.setEnabled(visible && !closing_);
    if (playerVisibilityChanged)
        arrange_player_columns();
    queueShortcut_.setEnabled(visible && !closing_);
    if (!visible)
        show_stage_queue(false, false);
    const auto workspaceSelection{queueVM_.selected(queueList_.currentRow())};
    const auto stageSelection{queueVM_.selected(stageQueueList_.currentRow())};
    const bool rowsChanged{queueVM_.apply(controls)};
    update_favorite_actions();
    addToQueue_.setEnabled(queueVM_.editable());
    playNext_.setEnabled(queueVM_.editable());
    previous_.setEnabled(controls.canPrevious_);
    next_.setEnabled(controls.canNext_);
    if (rowsChanged)
    {
        refresh_search();
        render_queue_rows(queueList_, workspaceSelection);
        render_queue_rows(stageQueueList_, stageSelection);
        const auto count{stageQueueList_.count()};
        stageQueueCount_.setText(text("Queue (%1)").arg(count));
        if (count == 0 && stageQueueList_.hasFocus())
            closeStageQueue_.setFocus();
        stageQueueList_.setVisible(count != 0);
        stageQueueEmpty_.setVisible(count == 0);
    }
    update_stage_queue_actions();
    playQueued_.setEnabled(queueVM_.editable() && queueList_.currentRow() >= 0);
    removeQueued_.setEnabled(queueVM_.editable() && queueList_.currentRow() >= 0);
    if (itemChanged || rowsChanged)
    {
        const auto item{std::ranges::find(queueVM_.rows(), controls.playbackItem_, &arch::LocalQueueRowView::id_)};
        /* en: A sample or an uncommitted open must not inherit the previous saved file.
           zh_CN: 样例或尚未提交的打开请求不能沿用上一个已保存文件。 */
        const bool saved{item != queueVM_.rows().end() && item->current_};
        if (!saved && !stageSource_.isHidden())
        {
            show_stage_source(false, false);
            closeFullscreen_.setFocus();
        }
        stageTrackSource_.setEnabled(saved);
        stageSourceList_.clear();
        if (saved)
        {
            const auto name{QString::fromUtf8(item->title_)};
            stageSourceList_.addItem(item->unavailable_ ? text("%1 (unavailable)").arg(name) : name);
        }
        if (itemChanged && item != queueVM_.rows().end())
        {
            set_playback_title(QString::fromUtf8(item->title_));
            resumeSaved_.hide();
            time_.clear();
        }
        else if (itemChanged && !controls.playbackItem_)
        {
            set_playback_title();
            time_.clear();
            show_status(text("No queue item selected."));
        }
    }
    if (controls.error_)
        show_queue_error(*controls.error_);
}

void LocalPlaybackView::setup_stage_queue()
{
    openQueue_.setObjectName(QStringLiteral("openPlaybackQueue"));
    openQueue_.setAccessibleName(text("Open playback queue"));
    openQueue_.hide();
    queueShortcut_.setEnabled(false);
    stageQueue_.setObjectName(QStringLiteral("fullscreenQueuePanel"));
    stageQueue_.setAccessibleName(text("Playback queue panel"));
    stageQueue_.setFrameShape(QFrame::StyledPanel);
    stageQueue_.setMinimumWidth(240);
    closeStageQueue_.setObjectName(QStringLiteral("closeFullscreenQueue"));
    stageQueueList_.setObjectName(QStringLiteral("fullscreenQueueList"));
    stageQueueList_.setAccessibleName(text("Playback queue"));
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
    connect(&openQueue_, &QPushButton::clicked, this, [this] {
        if (fullscreen_.isVisible())
            show_stage_queue(!stageQueue_.isVisible());
        else
            open_queue_page();
    });
    connect(&queueShortcut_, &QShortcut::activated, this, [this] {
        if (fullscreen_.isVisible())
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
    connect(&stageQueueAdd_, &QPushButton::clicked, this, [this] { choose_queue_file(app::QueueInsertion::Append); });
    connect(&stageQueueNext_, &QPushButton::clicked, this, [this] { choose_queue_file(app::QueueInsertion::Next); });
    connect(&stageQueueList_, &QListWidget::currentRowChanged, this, [this] { update_stage_queue_actions(); });
    connect(&stageQueuePlay_, &QPushButton::clicked, this, [this] { play_stage_queue_row(); });
    connect(&stageQueueRemove_, &QPushButton::clicked, this, [this] { remove_stage_queue_row(); });
    /* en: Explicit keys avoid style-dependent single-click activation when merely selecting a row.
       zh_CN: 使用明确的按键，避免某些样式在单击选行时同时激活条目。 */
    const auto listShortcut{[this](Qt::Key key, auto action) {
        auto* shortcut{
            new QShortcut{QKeySequence{key}, &stageQueueList_}
        };
        shortcut->setContext(Qt::WidgetShortcut);
        shortcut->setAutoRepeat(false);
        connect(shortcut, &QShortcut::activated, this, action);
    }};
    listShortcut(Qt::Key_Return, [this] { play_stage_queue_row(); });
    listShortcut(Qt::Key_Enter, [this] { play_stage_queue_row(); });
    listShortcut(Qt::Key_Delete, [this] { remove_stage_queue_row(); });
}

void LocalPlaybackView::open_queue_page()
{
    if (closing_ || !queueVM_.revision())
        return;
    pages_.setCurrentWidget(&queueSection_);
    focus_queue_list(queueList_);
}

void LocalPlaybackView::focus_queue_list(QListWidget& list)
{
    if (const auto current{std::ranges::find(queueVM_.rows(), true, &arch::LocalQueueRowView::current_)};
        current != queueVM_.rows().end())
        list.setCurrentRow(static_cast<int>(current - queueVM_.rows().begin()));
    list.setFocus();
}

void LocalPlaybackView::focus_stage_queue()
{
    if (stageQueueList_.count())
        focus_queue_list(stageQueueList_);
    else if (stageQueueAdd_.isEnabled())
        stageQueueAdd_.setFocus();
    else
        closeStageQueue_.setFocus();
}

void LocalPlaybackView::show_stage_queue(bool visible, bool restoreFocus)
{
    if (closing_ || stageQueue_.isHidden() != visible ||
        (visible && (!fullscreen_.isVisible() || !openQueue_.isEnabled())))
        return;
    /* en: Only one auxiliary panel is open. Showing the drawer changes focus, never the queue or playback.
       zh_CN: 同时只打开一个辅助面板；显示队列浮层只改焦点，不改队列或播放。 */
    if (visible && lyricsSettingsPanel_.isVisible())
        close_lyrics_settings();
    if (visible)
        show_stage_source(false, false);
    stageQueue_.setVisible(visible);
    stageContent_.setEnabled(!visible);
    if (visible)
    {
        stageQueue_.raise();
        focus_stage_queue();
    }
    else if (restoreFocus)
        openQueue_.setFocus();
}

void LocalPlaybackView::choose_queue_file(app::QueueInsertion insertion)
{
    queueInsertion_ = insertion;
    picker_.open();
}

void LocalPlaybackView::update_stage_queue_actions()
{
    const auto selected{stageQueueList_.currentRow()};
    const bool valid{queueVM_.editable() && queueVM_.selected(selected).has_value()};
    stageQueuePlay_.setEnabled(queueVM_.can_play_in_stage(selected));
    stageQueueRemove_.setEnabled(valid);
    stageQueueAdd_.setEnabled(queueVM_.editable());
    stageQueueNext_.setEnabled(queueVM_.editable());
}

void LocalPlaybackView::play_stage_queue_row()
{
    if (stageQueue_.isVisible() && stageQueuePlay_.isEnabled())
        if (auto result{queueVM_.play_selected(stageQueueList_.currentRow())})
            submit_queue(std::move(*result));
}

void LocalPlaybackView::remove_stage_queue_row()
{
    if (stageQueue_.isVisible() && stageQueueRemove_.isEnabled())
        if (auto result{queueVM_.remove_selected(stageQueueList_.currentRow())})
            submit_queue(std::move(*result));
}

} /* namespace tone_ferry::ui::desktop::view_detail */
