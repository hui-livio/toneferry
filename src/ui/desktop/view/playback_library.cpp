module;

#include <QAccessible>
#include <QCheckBox>
#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPointer>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QStringListModel>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <FluentQt/components/basicinput/Button.h>
#include <FluentQt/components/basicinput/CheckBox.h>
#include <FluentQt/components/collections/ListView.h>
#include <FluentQt/components/dialogs_flyouts/ContentDialog.h>
#include <FluentQt/components/foundation/MotionPolicy.h>
#include <FluentQt/components/scrolling/ScrollBar.h>
#include <FluentQt/components/textfields/Label.h>
#include <FluentQt/design/Animation.h>

module ToneFerry.UI.Desktop.LibraryPage;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.LocalPlaybackSession;
import ToneFerry.UI.Desktop.LocalRoutes;
import ToneFerry.UI.Desktop.PlaybackViewModel;
import ToneFerry.UI.Desktop.ViewSupport;
import ToneFerry.UI.Desktop.LocalLibraryService;

namespace tone_ferry::ui::desktop::view_detail
{
namespace
{
namespace domain  = core::domain;
using ShellButton = fluent::basicinput::Button;

class LibraryView final : public QWidget, public LibraryPage
{
public:
    explicit LibraryView(LibraryHost host) : QWidget{&host.owner_}, host_{std::move(host)}
    {
        favorites_.setVerticalScrollBar(new fluent::scrolling::ScrollBar{Qt::Vertical, &favorites_});
        favorites_.setProperty("toneferryFallback", true);
    }

    ~LibraryView() override
    {
        /* en: Selection changes during teardown must not target partially destroyed actions.
           zh_CN: 销毁期间的选中项变化不能访问已部分销毁的操作控件。 */
        disconnect(&favorites_, nullptr, this, nullptr);
    }

    QWidget& widget() override
    {
        return *this;
    }

    bool pump_active() const override
    {
        return libraryPump_.isActive();
    }

    void shutdown() override
    {
        finish_favorites_fade();
        libraryPump_.stop();
        libraryRequests_.invalidate();
    }

    void setup_library() override;
    void load_page() override;
    void refresh_home() override;
    void update_favorite_actions() override;
    void refresh_row_height() override;

private:
    void update_library(std::optional<domain::TrackId> selected = {});
    void fade_favorites();
    void finish_favorites_fade();
    void use_favorite(bool play);
    void update_current_favorite();
    void change_favorite(domain::TrackId track, bool favorite);
    void request_library(const LocalLibraryCommand& command);

    LibraryHost               host_;
    LocalLibraryService       libraryService_{host_.session_};
    LibraryRequests           libraryRequests_;
    FavoritesViewModel        favoritesVM_;
    QWidget                   libraryControls_{this};
    fluent::textfields::Label heading_{&libraryControls_};
    fluent::textfields::Label empty_{text("No favorites yet."), &libraryControls_};
    fluent::textfields::Label hint_{text("Press Ctrl+O to open a local file, then add the current track to favorites."),
                                    &libraryControls_};
    QListWidget               favorites_{&libraryControls_};
    QGraphicsOpacityEffect*   favoritesOpacity_{new QGraphicsOpacityEffect{favorites_.viewport()}};
    QPropertyAnimation        favoritesFade_{favoritesOpacity_, "opacity", this};
    QStringListModel          recentRows_;
    fluent::collections::ListView recentPlays_{&libraryControls_};
    QLabel                        recentLabel_{text("&Recent plays"), &libraryControls_};
    ShellButton                   addFavorite_{text("Add current track to favorites"), &libraryControls_};
    ShellButton                   removeFavorite_{text("Remove selected favorite"), &libraryControls_};
    fluent::basicinput::CheckBox  recordHistory_{text("Record playback history"), &libraryControls_};
    ShellButton                   clearHistory_{text("Clear playback history…"), &libraryControls_};
    ShellButton                   playFavorite_{text("Play selected favorite"), &libraryControls_};
    ShellButton                   enqueueFavorite_{text("Add favorite to queue"), &libraryControls_};
    ShellButton                   reselectFavorite_{text("Choose replacement file…"), &libraryControls_};
    QLabel                        libraryStatus_{this};
    QTimer                        libraryPump_;
};

void LibraryView::refresh_row_height()
{
    /* en: Orca counts showing list items. Let the page scroll before the first two rows are
       clipped, while keeping a long history scrollable inside the list.
       zh_CN: Orca 按可见列表项计数。优先让页面滚动以完整显示前两行，长历史仍在列表内滚动。 */
    const int rows{std::min(2, recentRows_.rowCount())};
    int       height{2 * recentPlays_.frameWidth()};
    for (int row{}; row < rows; ++row)
        height += recentPlays_.sizeHintForRow(row) + 2 * recentPlays_.spacing();
    recentPlays_.setMinimumHeight(rows > 0 ? height : 0);
}

void LibraryView::load_page()
{
    if (host_.closing_)
        return;
    libraryRequests_.invalidate();
    host_.homeVM_.recent_.clear();
    host_.refreshHomeRows_();
    favoritesVM_.snapshot_.reset();
    update_library();
    if (!host_.playback_.state().snapshot_.queue_.revision_ ||
        (host_.pages_.currentWidget() != &host_.homePage_ && host_.pages_.currentWidget() != this))
        return;
    request_library(LoadLocalLibrary{});
}

void LibraryView::refresh_home()
{
    if (host_.pages_.currentWidget() == &host_.homePage_)
        request_library(LoadLocalLibrary{});
}

void LibraryView::setup_library()
{
    host_.libraryButton_.setObjectName(QStringLiteral("openLocalLibrary"));
    host_.libraryButton_.hide();
    host_.favoriteCurrent_.setObjectName(QStringLiteral("favoritePlayback"));
    host_.favoriteCurrent_.setCheckable(true);
    host_.favoriteCurrent_.setEnabled(false);
    connect(&host_.favoriteCurrent_, &QPushButton::clicked, this, [this](bool requested) {
        /* en: Capture the playing track independently of the selected library row. Wait for the write receipt.
           zh_CN: 独立于收藏页选中行获取播放曲目，等待写入回执后再改变收藏状态。 */
        const auto track{host_.session_.saved_track()};
        update_current_favorite();
        if (track && host_.favoriteCurrent_.isEnabled())
            change_favorite(*track, requested);
    });
    setObjectName(QStringLiteral("localFavoritesPage"));
    auto* layout{new QVBoxLayout{this}};
    auto* controls{new QVBoxLayout{&libraryControls_}};
    heading_.setObjectName(QStringLiteral("favoritesHeading"));
    heading_.setFluentTypography(Typography::FontRole::Subtitle);
    empty_.setObjectName(QStringLiteral("favoritesEmpty"));
    empty_.setFluentTypography(Typography::FontRole::BodyStrong);
    hint_.setObjectName(QStringLiteral("favoritesHint"));
    hint_.setWordWrap(true);
    hint_.setProperty("toneferryMuted", true);
    favorites_.setAccessibleName(text("Favorites"));
    favorites_.setObjectName(QStringLiteral("localFavorites"));
    favorites_.viewport()->setGraphicsEffect(favoritesOpacity_);
    finish_favorites_fade();
    favoritesFade_.setObjectName(QStringLiteral("libraryFavoritesFade"));
    favoritesFade_.setStartValue(0.0);
    favoritesFade_.setEndValue(1.0);
    favoritesFade_.setEasingCurve(Animation::getEasing(Animation::EasingType::Decelerate));
    connect(&favoritesFade_, &QPropertyAnimation::finished, this, &LibraryView::finish_favorites_fade);
    connect(&fluent::MotionPolicy::instance(), &fluent::MotionPolicy::modeChanged, this,
            &LibraryView::finish_favorites_fade);
    controls->addWidget(&heading_);
    controls->addWidget(&empty_);
    controls->addWidget(&hint_);
    controls->addWidget(&favorites_);
    addFavorite_.setObjectName(QStringLiteral("addLocalFavorite"));
    removeFavorite_.setObjectName(QStringLiteral("removeLocalFavorite"));
    controls->addWidget(&addFavorite_);
    controls->addWidget(&removeFavorite_);
    recentPlays_.setModel(&recentRows_);
    recentPlays_.setEditTriggers(QAbstractItemView::NoEditTriggers);
    /* en: Selection only marks the reading position. Playback stays independent.
       zh_CN: 选中只标识阅读位置，播放状态保持独立。 */
    recentPlays_.setSelectionMode(fluent::collections::SelectionMode::Single);
    const auto syncIndicator{[this] {
        recentPlays_.setSelectedIndicatorAnimationEnabled(fluent::MotionPolicy::instance().shouldAnimate());
    }};
    connect(&fluent::MotionPolicy::instance(), &fluent::MotionPolicy::modeChanged, this, syncIndicator);
    syncIndicator();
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
    auto* scroll{new QScrollArea{this}};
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
            host_.chooseReplacement_(*track);
        }
    });
    connect(&libraryPump_, &QTimer::timeout, this, [this] {
        if (!host_.pump_.isActive())
            host_.pollSnapshot_();
    });
    connect(&host_.libraryButton_, &QPushButton::clicked, this, [this] { host_.pages_.setCurrentWidget(this); });
    connect(&favorites_, &QListWidget::currentRowChanged, this, [this] { update_favorite_actions(); });
    connect(&addFavorite_, &QPushButton::clicked, this, [this] {
        if (const auto track{host_.session_.saved_track()})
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
        if (host_.closing_ || host_.owner_.findChild<Dialog*>(QStringLiteral("historyConfirmation")))
            return;
        auto* confirm{new Dialog{&host_.owner_}};
        confirm->setObjectName(QStringLiteral("historyConfirmation"));
        confirm->setAttribute(Qt::WA_DeleteOnClose);
        confirm->setTitle(text("Clear playback history"));
        confirm->setContent(new fluent::textfields::Label{text("Delete all playback history?"), confirm});
        confirm->setPrimaryButtonText(text("Clear history"));
        confirm->setCloseButtonText(text("Cancel"));
        confirm->setDefaultButton(Dialog::Close);
        connect(confirm, &QDialog::finished, this, [this](int answer) {
            if (host_.closing_)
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

void LibraryView::finish_favorites_fade()
{
    favoritesFade_.stop();
    favoritesOpacity_->setOpacity(1.0);
    favoritesOpacity_->setEnabled(false);
}

void LibraryView::fade_favorites()
{
    const auto duration{fluent::MotionPolicy::instance().resolvedDuration(Animation::Duration::Fast)};
    const auto appearance{host_.session_.appearance()};
    if (!duration || !favorites_.isVisible() || !appearance || appearance->accessibilityMode_ ||
        appearance->theme_ == domain::AppearanceTheme::HighContrast)
        return;
    /* en: Route transitions own the outer opacity. Never composite two fades on the same rows.
       zh_CN: 路由切换控制外层透明度，同一组行不叠加两层淡入。 */
    if (auto* effect{host_.pages_.graphicsEffect()})
    {
        if (effect->isEnabled())
            return;
        connect(effect, &QGraphicsEffect::enabledChanged, this, &LibraryView::finish_favorites_fade,
                Qt::UniqueConnection);
    }
    favoritesFade_.setDuration(duration);
    favoritesOpacity_->setEnabled(true);
    favoritesFade_.start();
}

void LibraryView::update_library(std::optional<domain::TrackId> selected)
{
    finish_favorites_fade();
    favorites_.clear();
    recentRows_.setStringList({});
    const bool loaded{favoritesVM_.snapshot_.has_value()};
    const bool populated{loaded && !favoritesVM_.snapshot_->favorites_.empty()};
    const auto track{host_.session_.saved_track()};
    libraryControls_.setEnabled(loaded);
    heading_.setText(loaded ? text("&Favorites (%1)").arg(favoritesVM_.snapshot_->favorites_.size())
                            : text("Favorites"));
    heading_.setBuddy(populated ? static_cast<QWidget*>(&favorites_) : &addFavorite_);
    empty_.setVisible(loaded && !populated);
    hint_.setVisible(loaded && !populated && !track);
    favorites_.setVisible(populated);
    for (auto* action : {&removeFavorite_, &playFavorite_, &enqueueFavorite_, &reselectFavorite_})
        action->setVisible(populated);
    if (!favoritesVM_.snapshot_)
        return;
    for (const auto& entry : favoritesVM_.snapshot_->favorites_)
    {
        favorites_.addItem(QString::fromStdString(entry.title_));
        if (selected == entry.track_)
            favorites_.setCurrentRow(favorites_.count() - 1);
    }
    QStringList titles;
    for (const auto& entry : favoritesVM_.snapshot_->recentPlays_)
        titles.append(QString::fromStdString(entry.title_));
    recentRows_.setStringList(titles);
    refresh_row_height();
    const QSignalBlocker blocker{&recordHistory_};
    recordHistory_.setChecked(favoritesVM_.snapshot_->recordPlayHistory_);
    const bool showRecent{favoritesVM_.snapshot_->recordPlayHistory_ && !favoritesVM_.snapshot_->recentPlays_.empty()};
    recentLabel_.setVisible(showRecent);
    recentPlays_.setVisible(showRecent);
    clearHistory_.setEnabled(!favoritesVM_.snapshot_->recentPlays_.empty());
    update_favorite_actions();
    addFavorite_.setEnabled(
        track && std::ranges::find(favoritesVM_.snapshot_->favorites_, *track, &domain::LocalLibraryTrack::track_) ==
                     favoritesVM_.snapshot_->favorites_.end());
}

void LibraryView::use_favorite(bool play)
{
    if (auto track = favoritesVM_.selected(favorites_.currentRow()))
        host_.submitQueue_(host_.queueVM_.use_favorite(*track, play));
}

void LibraryView::update_current_favorite()
{
    const auto track{host_.session_.saved_track()};
    const auto saved{track ? host_.searchVM_.favorite(*track) : std::nullopt};
    auto&      action{host_.favoriteCurrent_};
    action.setEnabled(saved.has_value() && !libraryPump_.isActive() && !host_.closing_);
    const bool checked{saved.value_or(false)};
    if (action.isChecked() == checked && !action.accessibleName().isEmpty())
        return;
    action.setChecked(checked);
    const auto label{checked ? text("Remove current track from favorites") : text("Add current track to favorites")};
    action.setText(label);
    action.setAccessibleName(label);
    set_tooltip(action, label);
    playback_icon(action, checked ? "saved" : "heart");
}

void LibraryView::update_favorite_actions()
{
    update_current_favorite();
    const bool selected = favoritesVM_.selected(favorites_.currentRow()).has_value();
    removeFavorite_.setEnabled(selected);
    for (auto* action : {&playFavorite_, &enqueueFavorite_, &reselectFavorite_})
        action->setEnabled(selected && host_.queueVM_.editable());
}

void LibraryView::change_favorite(domain::TrackId track, bool favorite)
{
    request_library(SetLocalFavorite{track, favorite});
}

void LibraryView::request_library(const LocalLibraryCommand& command)
{
    if (host_.closing_)
        return;
    const auto token{libraryRequests_.begin()};
    const bool privacyChange{std::holds_alternative<SetLocalHistory>(command) ||
                             std::holds_alternative<ClearLocalHistory>(command)};
    host_.searchVM_.begin_library(token, privacyChange);
    if (privacyChange)
        host_.clearSearch_();
    const QPointer<QWidget> focus{host_.pages_.currentWidget() == this ? focusWidget() : nullptr};
    if (focus && libraryControls_.isAncestorOf(focus))
        libraryStatus_.setFocus();
    libraryControls_.setEnabled(false);
    libraryStatus_.setText(text("Reading local library…"));
    libraryPump_.start(10);
    host_.favoriteCurrent_.setEnabled(false);
    const auto complete{[page          = QPointer<LibraryView>{this}, token,
                         favoriteWrite = std::holds_alternative<SetLocalFavorite>(command),
                         focus](domain::Result<domain::LocalLibrarySnapshot>&& result) noexcept {
        if (!page || page->host_.closing_)
            return;
        const auto receipt{page->libraryRequests_.finish(token)};
        if (receipt.idle_)
            page->libraryPump_.stop();
        /* en: Search spans routes. A route change alone must not discard the newest global data.
           zh_CN: 搜索跨路由共享；仅因切页不能丢弃最新的全局数据。 */
        /* en: Preserve every play in storage. Both lists use the newest occurrence of each track ID.
           zh_CN: 存储保留每次播放，两处列表只显示每个曲目 ID 最新的一次。 */
        if (result)
        {
            std::vector<domain::LocalLibraryTrack> unique;
            for (auto& row : result->recentPlays_)
                if (std::ranges::find(unique, row.track_, &domain::LocalLibraryTrack::track_) == unique.end())
                    unique.push_back(std::move(row));
            result->recentPlays_ = std::move(unique);
        }
        if (result && page->host_.searchVM_.apply_library(token, *result))
            page->host_.refreshSearch_();
        page->update_current_favorite();
        if (!result && favoriteWrite && page->host_.pages_.currentWidget() != page)
            page->host_.showStatus_(text("Favorites and recent plays could not be updated."));
        /* en: Old page receipts may settle writes but cannot update the new page, focus or playback.
         * zh_CN: 旧页面的回执可结清写入，但不能更新新页面、焦点或播放。 */
        if (!receipt.current_)
            return;
        if (page->host_.pages_.currentWidget() == &page->host_.homePage_)
        {
            if (result)
            {
                page->host_.homeVM_.apply(std::move(*result));
                page->host_.refreshHomeRows_();
            }
            return;
        }
        /* en: Only a committed empty list counts. Route changes also clear rows while loading.
           zh_CN: 仅已提交的空列表算作空态，切换路由加载时也会临时清空行。 */
        const bool firstFavorite{result && page->favoritesVM_.snapshot_ &&
                                 page->favoritesVM_.snapshot_->favorites_.empty() && !result->favorites_.empty()};
        /* en: Resolve the old row before replacing the snapshot. A removed track must never
           transfer its selection to a different track at the same index.
           zh_CN: 替换快照前先解析旧行。已移除的曲目不能把选中状态转给同一位置的其他曲目。 */
        const auto selected{page->favoritesVM_.selected(page->favorites_.currentRow())};
        if (result)
            page->favoritesVM_.snapshot_ = std::move(*result);
        page->update_library(selected);
        if (firstFavorite)
            page->fade_favorites();
        page->libraryStatus_.clear();
        if (!result)
        {
            const auto message{result.error().code_ == domain::ErrorCode::Conflict
                                   ? text("Settings changed. Reopen this window and try again.")
                                   : text("Favorites and recent plays could not be updated.")};
            page->libraryStatus_.setText(message);
            QAccessibleAnnouncementEvent announcement{&page->libraryStatus_, message};
            QAccessible::updateAccessibility(&announcement);
        }
        if (page->libraryStatus_.hasFocus() && page->favoritesVM_.snapshot_)
        {
            auto* next{focus && focus->isEnabled() && focus->isVisible() ? focus.data() : &page->recordHistory_};
            next->setFocus();
        }
    }};
    if (auto submitted{libraryService_.submit(command, complete)}; !submitted)
        complete(std::unexpected{std::move(submitted.error())});
}

} /* namespace */

std::unique_ptr<LibraryPage> make_library_page(LibraryHost host)
{
    return std::make_unique<LibraryView>(std::move(host));
}

} /* namespace tone_ferry::ui::desktop::view_detail */
