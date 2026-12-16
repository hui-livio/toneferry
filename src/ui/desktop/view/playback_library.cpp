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
#include <QLineEdit>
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
#include <FluentQt/components/dialogs_flyouts/ContentDialog.h>
#include <FluentQt/components/scrolling/ScrollBar.h>
#include <FluentQt/components/textfields/Label.h>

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
import ToneFerry.UI.Desktop.LocalLibraryService;
import ToneFerry.Platform.Arch.LocalPlaybackSession;

#include "local_playback_view.hpp"

namespace tone_ferry::ui::desktop::view_detail
{
void LocalPlaybackView::load_page()
{
    if (closing_)
        return;
    libraryRequests_.invalidate();
    homeVM_.recent_.clear();
    homeRows_.setStringList({});
    homeRecentLabel_.hide();
    homeRecent_.hide();
    favoritesVM_.snapshot_.reset();
    update_library();
    if (!playback_.state().snapshot_.queue_.revision_ || pages_.currentWidget() == &queueSection_ ||
        pages_.currentWidget() == &settingsPage_)
        return;
    request_library(LoadLocalLibrary{});
}

void LocalPlaybackView::setup_library()
{
    libraryButton_.setObjectName(QStringLiteral("openLocalLibrary"));
    libraryButton_.hide();
    libraryPage_.setObjectName(QStringLiteral("localFavoritesPage"));
    auto* layout{new QVBoxLayout{&libraryPage_}};
    auto* controls{new QVBoxLayout{&libraryControls_}};
    auto* favoritesLabel{
        new QLabel{text("&Favorites"), &libraryControls_}
    };
    favoritesLabel->setBuddy(&favorites_);
    favorites_.setAccessibleName(text("Favorites"));
    favorites_.setObjectName(QStringLiteral("localFavorites"));
    controls->addWidget(favoritesLabel);
    controls->addWidget(&favorites_);
    addFavorite_.setObjectName(QStringLiteral("addLocalFavorite"));
    removeFavorite_.setObjectName(QStringLiteral("removeLocalFavorite"));
    controls->addWidget(&addFavorite_);
    controls->addWidget(&removeFavorite_);
    recentPlays_.setModel(&recentRows_);
    recentPlays_.setEditTriggers(QAbstractItemView::NoEditTriggers);
    recentLabel_.setBuddy(&recentPlays_);
    recentPlays_.setAccessibleName(text("Recent plays"));
    recentPlays_.setObjectName(QStringLiteral("localRecentPlays"));
    controls->addWidget(&recentLabel_);
    controls->addWidget(&recentPlays_);
    recordHistory_.setObjectName(QStringLiteral("recordPlayHistory"));
    clearHistory_.setObjectName(QStringLiteral("clearPlayHistory"));
    controls->addWidget(&recordHistory_);
    controls->addWidget(&clearHistory_);
    /* en: Scroll the actions and lists together, leaving feedback outside the disabled controls.
       zh_CN: 操作和列表一起滚动，反馈留在可禁用的控件组之外。 */
    auto* scroll{new QScrollArea{&libraryPage_}};
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setVerticalScrollBar(new fluent::scrolling::ScrollBar{Qt::Vertical, scroll});
    scroll->setWidgetResizable(true);
    libraryControls_.setObjectName(QStringLiteral("libraryContent"));
    scroll->setWidget(&libraryControls_);
    layout->addWidget(scroll);
    libraryStatus_.setWordWrap(true);
    libraryStatus_.setFocusPolicy(Qt::ClickFocus);
    layout->addWidget(&libraryStatus_);
    for (auto* action : {&playFavorite_, &enqueueFavorite_, &reselectFavorite_})
        controls->addWidget(action);
    playFavorite_.setObjectName(QStringLiteral("playLocalFavorite"));
    enqueueFavorite_.setObjectName(QStringLiteral("enqueueLocalFavorite"));
    reselectFavorite_.setObjectName(QStringLiteral("reselectLocalFavorite"));
    connect(&playFavorite_, &QPushButton::clicked, this, [this] { use_favorite(true); });
    connect(&enqueueFavorite_, &QPushButton::clicked, this, [this] { use_favorite(false); });
    connect(&favorites_, &QListWidget::itemActivated, this, [this] { use_favorite(true); });
    connect(&reselectFavorite_, &QPushButton::clicked, this, [this] {
        if (auto track = favoritesVM_.selected(favorites_.currentRow()))
        {
            reselectTrack_ = track;
            queueInsertion_.reset();
            picker_.open();
        }
    });
    connect(&libraryPump_, &QTimer::timeout, this, [this] {
        if (!pump_.isActive())
            static_cast<void>(poll_snapshot());
    });
    connect(&libraryButton_, &QPushButton::clicked, this, [this] { pages_.setCurrentWidget(&libraryPage_); });
    connect(&favorites_, &QListWidget::currentRowChanged, this, [this] { update_favorite_actions(); });
    connect(&addFavorite_, &QPushButton::clicked, this, [this] {
        if (const auto track{session_.saved_track()})
            change_favorite(*track, true);
    });
    connect(&removeFavorite_, &QPushButton::clicked, this, [this] {
        if (const auto track{favoritesVM_.selected(favorites_.currentRow())})
            change_favorite(*track, false);
    });
    connect(&recordHistory_, &QCheckBox::toggled, this, [this](bool enabled) {
        if (!favoritesVM_.snapshot_)
            return;
        const QSignalBlocker blocker{&recordHistory_};
        recordHistory_.setChecked(favoritesVM_.snapshot_->recordPlayHistory_);
        request_library(SetLocalHistory{enabled, favoritesVM_.snapshot_->settingsRevision_});
    });
    connect(&clearHistory_, &QPushButton::clicked, this, [this] {
        using Dialog = fluent::dialogs_flyouts::ContentDialog;
        /* en: A closing dialog remains owned until deferred deletion. Reject repeated activations
           throughout that interval and submit only an explicit destructive choice.
           zh_CN: 关闭中的对话框要等延迟删除后才释放。此期间拒绝重复触发，仅显式确认后提交清空。 */
        if (closing_ || findChild<Dialog*>(QStringLiteral("historyConfirmation")))
            return;
        auto* confirm{new Dialog{this}};
        confirm->setObjectName(QStringLiteral("historyConfirmation"));
        confirm->setAttribute(Qt::WA_DeleteOnClose);
        confirm->setTitle(text("Clear playback history"));
        confirm->setContent(new fluent::textfields::Label{text("Delete all playback history?"), confirm});
        confirm->setPrimaryButtonText(text("Clear history"));
        confirm->setCloseButtonText(text("Cancel"));
        confirm->setDefaultButton(Dialog::Close);
        connect(confirm, &QDialog::finished, this, [this](int answer) {
            if (closing_)
                return;
            if (answer == Dialog::ResultPrimary)
                request_library(ClearLocalHistory{});
            else if (clearHistory_.isVisible())
                clearHistory_.setFocus();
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
}

void LocalPlaybackView::update_library()
{
    favorites_.clear();
    recentRows_.setStringList({});
    libraryControls_.setEnabled(favoritesVM_.snapshot_.has_value());
    if (!favoritesVM_.snapshot_)
        return;
    for (const auto& entry : favoritesVM_.snapshot_->favorites_)
        favorites_.addItem(QString::fromStdString(entry.title_));
    QStringList titles;
    for (const auto& entry : favoritesVM_.snapshot_->recentPlays_)
        titles.append(QString::fromStdString(entry.title_));
    recentRows_.setStringList(titles);
    /* en: Let the outer page scroll before a large font clips the first history row.
       zh_CN: 大字号下优先滚动外层页面，确保至少完整显示第一条历史。 */
    if (!titles.isEmpty())
        recentPlays_.setMinimumHeight(recentPlays_.sizeHintForRow(0) + 2 * recentPlays_.frameWidth());
    const QSignalBlocker blocker{&recordHistory_};
    recordHistory_.setChecked(favoritesVM_.snapshot_->recordPlayHistory_);
    const bool showRecent{favoritesVM_.snapshot_->recordPlayHistory_ && !favoritesVM_.snapshot_->recentPlays_.empty()};
    recentLabel_.setVisible(showRecent);
    recentPlays_.setVisible(showRecent);
    clearHistory_.setEnabled(!favoritesVM_.snapshot_->recentPlays_.empty());
    update_favorite_actions();
    const auto track{session_.saved_track()};
    addFavorite_.setEnabled(
        track && std::ranges::find(favoritesVM_.snapshot_->favorites_, *track, &domain::LocalLibraryTrack::track_) ==
                     favoritesVM_.snapshot_->favorites_.end());
}

void LocalPlaybackView::use_favorite(bool play)
{
    if (auto track = favoritesVM_.selected(favorites_.currentRow()))
        submit_queue(queueVM_.use_favorite(*track, play));
}

void LocalPlaybackView::update_favorite_actions()
{
    const bool selected = favoritesVM_.selected(favorites_.currentRow()).has_value();
    removeFavorite_.setEnabled(selected);
    for (auto* action : {&playFavorite_, &enqueueFavorite_, &reselectFavorite_})
        action->setEnabled(selected && queueVM_.editable());
}

void LocalPlaybackView::change_favorite(domain::TrackId track, bool favorite)
{
    request_library(SetLocalFavorite{track, favorite});
}

void LocalPlaybackView::request_library(const LocalLibraryCommand& command)
{
    if (closing_)
        return;
    const auto token{libraryRequests_.begin()};
    const bool privacyChange{std::holds_alternative<SetLocalHistory>(command) ||
                             std::holds_alternative<ClearLocalHistory>(command)};
    searchVM_.begin_library(token, privacyChange);
    if (privacyChange)
        searchField_->clear();
    const QPointer<QWidget> focus{pages_.currentWidget() == &libraryPage_ ? libraryPage_.focusWidget() : nullptr};
    if (focus && libraryControls_.isAncestorOf(focus))
        libraryStatus_.setFocus();
    libraryControls_.setEnabled(false);
    libraryStatus_.setText(text("Reading local library…"));
    libraryPump_.start(10);
    const auto complete{[window = QPointer<LocalPlaybackView>{this}, token,
                         focus](domain::Result<domain::LocalLibrarySnapshot>&& result) noexcept {
        if (!window || window->closing_)
            return;
        const auto receipt{window->libraryRequests_.finish(token)};
        if (receipt.idle_)
            window->libraryPump_.stop();
        /* en: Search spans routes. A route change alone must not discard the newest global data.
           zh_CN: 搜索跨路由共享；仅因切页不能丢弃最新的全局数据。 */
        if (result && window->searchVM_.apply_library(token, *result))
            window->refresh_search();
        /* en: Old page receipts may settle writes but cannot update the new page, focus or playback.
         * zh_CN: 旧页面的回执可结清写入，但不能更新新页面、焦点或播放。 */
        if (!receipt.current_)
            return;
        if (window->pages_.currentWidget() == &window->homePage_)
        {
            if (result)
            {
                window->homeVM_.apply(std::move(*result));
                QStringList titles;
                for (const auto& row : window->homeVM_.recent_)
                    titles.append(QString::fromStdString(row.title_));
                window->homeRows_.setStringList(titles);
                window->homeRecentLabel_.setVisible(!window->homeVM_.recent_.empty());
                window->homeRecent_.setVisible(!window->homeVM_.recent_.empty());
            }
            return;
        }
        if (result)
            window->favoritesVM_.snapshot_ = std::move(*result);
        window->update_library();
        window->libraryStatus_.clear();
        if (!result)
        {
            const auto message{result.error().code_ == domain::ErrorCode::Conflict
                                   ? text("Settings changed. Reopen this window and try again.")
                                   : text("Favorites and recent plays could not be updated.")};
            window->libraryStatus_.setText(message);
            QAccessibleAnnouncementEvent announcement{&window->libraryStatus_, message};
            QAccessible::updateAccessibility(&announcement);
        }
        if (window->libraryStatus_.hasFocus() && window->favoritesVM_.snapshot_)
        {
            auto* next{focus && focus->isEnabled() && focus->isVisible() ? focus.data() : &window->recordHistory_};
            next->setFocus();
        }
    }};
    if (auto submitted{libraryService_.submit(command, complete)}; !submitted)
        complete(std::unexpected{std::move(submitted.error())});
}

} /* namespace tone_ferry::ui::desktop::view_detail */
