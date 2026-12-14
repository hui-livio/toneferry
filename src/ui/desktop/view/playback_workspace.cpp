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
#include <QMessageBox>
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
#include <QStyle>
#include <QStyleHints>
#include <QStyleOptionSlider>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>

#ifdef TONE_FERRY_USE_FLUENT_QT
#include <FluentQt/components/basicinput/Button.h>
#include <FluentQt/components/basicinput/ComboBox.h>
#include <FluentQt/components/basicinput/RadioButton.h>
#include <FluentQt/components/foundation/ThemeRegistry.h>
#endif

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
QFrame* LocalPlaybackView::card(QWidget* parent)
{
    auto* frame{new QFrame{parent}};
    frame->setProperty("toneferryCard", true);
    return frame;
}

QLabel* LocalPlaybackView::section_title(const QString& title, QWidget* parent, double scale)
{
    auto* label{
        new QLabel{title, parent}
    };
    label->setProperty("toneferryHeadingScale", scale);
    return label;
}

void LocalPlaybackView::update_heading_fonts()
{
    /* en: Apply the user's scale explicitly to controls that resolve their own fonts from the active style.
       zh_CN: 对由当前样式自行解析字体的控件显式应用用户字号。 */
    for (auto* button : findChildren<ShellButton*>())
        button->setFont(font());
    for (auto* root : {static_cast<QWidget*>(&navigation_), &settingsPage_})
        for (auto* button : root->findChildren<QPushButton*>())
            if (button->property("toneferryRoute").toBool())
                button->setFont(font());
    for (auto* root : {&settingsPage_, &fullscreen_})
        for (auto* label : root->findChildren<QLabel*>())
            if (!label->property("toneferryHeadingScale").isValid())
                label->setFont(font());
    for (auto* combo : {&theme_, &settingsFontScale_, &settingsMotion_, &lyricsSize_})
    {
#ifdef TONE_FERRY_USE_FLUENT_QT
        /* en: Use a standard glyph when the installed platform fonts lack the Fluent icon font.
           zh_CN: 已安装的平台字体缺少 Fluent 图标字体时，使用通用箭头字形。 */
        combo->setChevronGlyph(QStringLiteral("▾"));
#endif
        combo->setFont(font());
    }
    for (auto* button : themeChoices_->buttons())
    {
#ifdef TONE_FERRY_USE_FLUENT_QT
        static_cast<ThemeChoice*>(button)->setTextFont(font());
#else
        button->setFont(font());
#endif
    }
    for (auto* label : findChildren<QLabel*>())
    {
        const auto scale{label->property("toneferryHeadingScale").toDouble()};
        if (scale <= 0)
            continue;
        auto heading{font()};
        heading.setBold(true);
        if (font().pixelSize() > 0)
            heading.setPixelSize(qRound(font().pixelSize() * scale));
        else if (font().pointSizeF() > 0)
            heading.setPointSizeF(font().pointSizeF() * scale);
        label->setFont(heading);
    }
    update_stage_title();
}

void LocalPlaybackView::setup_workspace(QVBoxLayout& shell)
{
    shellHeader_.setObjectName(QStringLiteral("shellHeader"));
    auto* header{new QHBoxLayout{&shellHeader_}};
    header->setContentsMargins(20, 10, 20, 10);
    const QPixmap mark{QStringLiteral(":/toneferry/assets/branding/toneferry-icon-preview.png")};
    auto*         logo{new QLabel{&shellHeader_}};
    logo->setPixmap(mark.scaled(28, 28, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    header->addWidget(logo);
    header->addWidget(section_title(QStringLiteral("ToneFerry"), &shellHeader_, 1.22));
    header->addStretch(1);
    auto* context{
        new QLabel{text("Local music"), &shellHeader_}
    };
    context->setProperty("toneferryMuted", true);
    header->addWidget(context);
    header->addStretch(1);
    theme_.setObjectName(QStringLiteral("desktopTheme"));
    theme_.setAccessibleName(text("Appearance theme"));
    theme_.addItems({text("System theme"), text("Light"), text("Dark"), text("High contrast")});
    header->addWidget(&theme_);
    setWindowIcon(QIcon{mark});
    shell.addWidget(&shellHeader_);
    connect(&theme_, &QComboBox::activated, this, [this](int index) { choose_theme(index); });
    connect(QApplication::styleHints(), &QStyleHints::colorSchemeChanged, this, [this] {
        if (theme_.currentIndex() == 0)
            update_theme();
    });

    workspace_.setObjectName(QStringLiteral("workspaceCanvas"));
    navigation_.setObjectName(QStringLiteral("workspaceNavigation"));
    auto* nav{new QVBoxLayout{&navigation_}};
    nav->setContentsMargins(12, 18, 12, 16);
    nav->setSpacing(6);
    const std::array links{
        std::pair{&navHome_,      &homePage_    },
        std::pair{&navQueue_,     &queueSection_},
        std::pair{&navFavorites_, &libraryPage_ },
        std::pair{&navSettings_,  &settingsPage_}
    };
    for (const auto& [button, page] : links)
    {
        button->setProperty("toneferryRoute", true);
        button->setCheckable(true);
        button->setAutoExclusive(true);
        button->setMinimumWidth(136);
        nav->addWidget(button);
        connect(button, &QPushButton::clicked, this, [this, page] { pages_.setCurrentWidget(page); });
    }
    nav->addStretch(1);
    auto* divider{new QFrame{&navigation_}};
    divider->setObjectName(QStringLiteral("settingsDivider"));
    divider->setFixedHeight(1);
    nav->addWidget(divider);
    navSourceSettings_.setProperty("toneferryRoute", true);
    nav->addWidget(&navSourceSettings_);
    connect(&navSourceSettings_, &QPushButton::clicked, this, [this] { open_settings(1); });
    auto* body{new QHBoxLayout{&workspace_}};
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(0);
    body->addWidget(&navigation_);
    body->addWidget(&pages_, 1);
    shell.addWidget(&workspace_, 1);
}

void LocalPlaybackView::arrange_player_columns()
{
    if (!playerActions_)
        return;
    constexpr std::array weights{2, 5, 3};
    const auto           margins{playerColumns_->contentsMargins()};
    const int            innerWidth{width() - margins.left() - margins.right() - 2};
    const int            actionsWidth{playerActions_->sizeHint().width()};
    const int            optionsWidth{optionsBar_.isHidden() ? 0 : optionsBar_.sizeHint().width()};
    const std::array     widths{playerColumns_->itemAt(0)->widget()->sizeHint().width(),
                                playerColumns_->itemAt(1)->widget()->sizeHint().width(),
                                std::max(actionsWidth, optionsWidth)};
    const auto           extra{innerWidth - 2 * kPlayerColumnGap - std::ranges::fold_left(widths, 0, std::plus{})};
    const bool           stacked{extra < 0};
    const bool           aligned{stacked && optionsWidth > 0 &&
                                 innerWidth >= actionsWidth + optionsWidth + playerOptions_->spacing()};
    if (const auto optionsDirection{aligned ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom};
        playerOptions_->direction() != optionsDirection)
        playerOptions_->setDirection(optionsDirection);
    if (const auto direction{stacked ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight};
        playerColumns_->direction() != direction)
    {
        playerColumns_->setDirection(direction);
        playerColumns_->setSpacing(stacked ? kPlayerRowGap : kPlayerColumnGap);
        /* en: Give the taller player room by tightening only the navigation's gaps, not its hit targets.
           zh_CN: 播放栏变高时只收紧导航间距，不缩小可点击区域。 */
        navigation_.layout()->setContentsMargins(12, stacked ? 10 : 18, 12, stacked ? 8 : 16);
        navigation_.layout()->setSpacing(stacked ? 4 : 6);
    }
    /* en: Give every column its full text width before sharing unused space. Reflow the existing widgets
       instead of rebuilding them so focus, the seek gesture and the volume slider all survive a resize.
       zh_CN: 先为各列保留完整文字宽度，再分配剩余空间。只重排原控件而不重建，缩放时保留焦点、
       定位手势和内嵌音量滑块。 */
    for (std::size_t index{}; index < widths.size(); ++index)
    {
        const auto stretch{stacked ? 0 : widths[index] + extra * weights[index] / 10};
        if (playerColumns_->stretch(static_cast<int>(index)) != stretch)
            playerColumns_->setStretch(static_cast<int>(index), stretch);
    }
}

void LocalPlaybackView::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    arrange_player_columns();
}

void LocalPlaybackView::refresh_navigation()
{
    const auto* active{pages_.currentWidget()};
    /* en: The scrollable routes can shrink vertically without being held to an inactive page's minimum.
       zh_CN: 可滚动页面可以纵向缩小，不受未激活页面的最小高度约束。 */
    auto pagePolicy{pages_.sizePolicy()};
    pagePolicy.setVerticalPolicy(active == &homePage_ || active == &settingsPage_ ? QSizePolicy::Ignored
                                                                                  : QSizePolicy::Preferred);
    if (pagePolicy != pages_.sizePolicy())
        pages_.setSizePolicy(pagePolicy);
    navHome_.setChecked(active == &homePage_);
    navQueue_.setChecked(active == &queueSection_);
    navFavorites_.setChecked(active == &libraryPage_);
    navSettings_.setChecked(active == &settingsPage_);
    navQueue_.setVisible(pages_.isTabVisible(pages_.indexOf(&queueSection_)));
    navFavorites_.setVisible(pages_.isTabVisible(pages_.indexOf(&libraryPage_)));
}

const arch::LocalPlaybackSnapshot& LocalPlaybackView::poll_snapshot(bool startup)
{
    /* en: Only the window owner drains session completions; every consumer reads the same VM projection.
     * zh_CN: 仅窗口拥有者消费会话回执，所有使用者读取同一 VM 投影。 */
    const auto previousPhase = playback_.state().snapshot_.state_;
    const auto previousItem{playback_.state().snapshot_.queue_.playbackItem_};
    auto       polled{session_.poll()};
    playback_.apply(std::move(polled), session_.plugins().local_source_state(), startup);
    const auto& snapshot{playback_.state().snapshot_};
    using enum arch::LocalPlaybackState;
    stageControls_->keep_for_status(snapshot.error_.has_value() || snapshot.state_ == Opening ||
                                    snapshot.state_ == Seeking || snapshot.state_ == Pausing ||
                                    snapshot.state_ == Resuming || snapshot.state_ == Stopping);
    refresh_queue(snapshot.queue_, previousItem != snapshot.queue_.playbackItem_);
    refresh_device_settings();
    if (pages_.currentWidget() == &settingsPage_ && settingsCategories_.currentIndex() == 3)
        refresh_diagnostics();
    if (fullscreen_.isVisible())
        refresh_fullscreen();
    render_home(homeVM_.action(session_.plugins().local_source_state(), playback_.state(), !queueVM_.rows().empty()));
    if (!startup && pages_.currentWidget() == &homePage_ && snapshot.queue_.revision_ &&
        previousPhase != snapshot.state_ &&
        (snapshot.state_ == arch::LocalPlaybackState::Playing || snapshot.state_ == arch::LocalPlaybackState::Finished))
        request_library(LoadLocalLibrary{});
    return snapshot;
}

void LocalPlaybackView::render_home(HomeAction mode)
{
    homeMode_ = mode;
    const auto id{playback_.state().snapshot_.queue_.playbackItem_};
    const auto item{std::ranges::find(queueVM_.rows(), id, &arch::LocalQueueRowView::id_)};
    heroKicker_.setText(item == queueVM_.rows().end() ? text("YOUR LOCAL MUSIC") : text("CURRENT QUEUE"));
    heroTitle_.setText(item == queueVM_.rows().end() ? text("Listen on your terms") : QString::fromUtf8(item->title_));
    heroDetail_.setText(mode == HomeAction::ContinueSaved  ? text("Your last track is ready to resume.")
                        : mode == HomeAction::OpenQueue    ? text("Your local queue is ready.")
                        : mode == HomeAction::RepairSource ? text("Check the signed local source to start playing.")
                        : mode == HomeAction::EnableSource
                            ? text("Enable the local source to play files you choose.")
                            : text("Open a FLAC file or try the bundled sample. No internet required."));
    refresh_settings_source();
    homeAction_.setEnabled(mode == HomeAction::RepairSource || !sourceRequest_);
    homeAction_.setVisible(mode != HomeAction::OpenFile);
    switch (mode)
    {
    case HomeAction::ContinueSaved:
        homeAction_.setText(text("Continue last playback"));
        break;
    case HomeAction::OpenQueue:
        homeAction_.setText(text("Open queue"));
        break;
    case HomeAction::EnableSource:
        homeAction_.setText(text("Enable local source"));
        break;
    case HomeAction::RepairSource:
        homeAction_.setText(text("Repair local source"));
        break;
    case HomeAction::OpenFile:
        break;
    }
}

void LocalPlaybackView::show_primary()
{
    const auto action{playback_.state().primary_};
    switch (action)
    {
    case PlaybackAction::Pause:
        pause_.setText(text("Pause"));
        break;
    case PlaybackAction::Continue:
        pause_.setText(text("Continue"));
        break;
    case PlaybackAction::PlayQueue:
        pause_.setText(text("Play"));
        break;
    case PlaybackAction::PlayFromStart:
        pause_.setText(text("Play from start"));
        break;
    case PlaybackAction::None:
        break;
    }
    pause_.setEnabled(action != PlaybackAction::None);
    arrange_player_columns();
}

void LocalPlaybackView::set_enabled(bool enabled)
{
    open_.setEnabled(enabled);
    openShortcut_.setEnabled(enabled);
    playSample_.setEnabled(enabled && !sample_.empty());
    resumeSaved_.setEnabled(enabled);
    if (!enabled)
    {
        queueSection_.setEnabled(false);
        optionsBar_.setEnabled(false);
    }
}

void LocalPlaybackView::show_time(int positionMs)
{
    time_.setText(text("%1 / %2").arg(playback_time(positionMs), playback_time(progress_.maximum())));
}

void LocalPlaybackView::park_focus()
{
    /* en: Focus the non-interactive status before disabling a control so Space cannot click a fallback button.
     * The label stays out of the Tab order; restore focus only if the user leaves it here.
     * zh_CN: 禁用控件前将焦点放到不可操作的状态标签，避免空格触发其他按钮。标签不进入 Tab 顺序；用户未移走焦点时才恢复。
     */
    status_.setFocus();
}

void LocalPlaybackView::show_status(const QString& message)
{
    status_.setText(message);
    QAccessibleAnnouncementEvent announcement{&status_, message};
    QAccessible::updateAccessibility(&announcement);
}

void LocalPlaybackView::show_restored(std::uint32_t positionMs)
{
    const auto id{playback_.state().snapshot_.queue_.playbackItem_};
    const auto row{std::ranges::find(queueVM_.rows(), id, &arch::LocalQueueRowView::id_)};
    set_playback_title(row == queueVM_.rows().end() ? text("Saved queue item") : QString::fromUtf8(row->title_));
    time_.setText(positionMs ? playback_time(positionMs) : QString{});
    show_primary();
    resumeSaved_.setVisible(positionMs != 0);
    show_status(text("Paused"));
}

void LocalPlaybackView::begin_restored(bool resumeSaved)
{
    const auto result{resumeSaved ? playback_.resume_saved() : playback_.activate()};
    if (!result)
    {
        show_status(playback_error(result.error().code_, result.error().messageKey_));
        return;
    }

    show_primary();
    time_.clear();
    returnFocus_ = &open_;
    stop_.setEnabled(true);
    stop_.setFocus();
    resumeSaved_.hide();
    pump_.start(10);
    show_status(text("Opening audio…"));
}

void LocalPlaybackView::begin(const std::filesystem::path& path, const QString& title, QPushButton& trigger,
                              std::optional<std::filesystem::path> lyrics)
{
    if (closing_)
    {
        return;
    }
    const auto lifetime{&trigger == &playSample_ ? arch::LocalFileLifetime::TemporarySample
                                                 : arch::LocalFileLifetime::UserSelection};
    auto       accepted{playback_.open_file(path, title.toUtf8().toStdString(), lifetime, std::move(lyrics))};
    if (!accepted)
    {
        show_status(playback_error(accepted.error().code_, accepted.error().messageKey_));
        return;
    }

    resumeSaved_.hide();
    show_primary();
    {
        const QSignalBlocker blocker{progress_};
        progress_.setValue(0);
        time_.clear();
    }
    progress_.setEnabled(false);
    set_playback_title(title);
    returnFocus_ = &trigger;
    stop_.setEnabled(true);
    stop_.setFocus();
    pump_.start(10);
    show_status(text("Opening audio…"));
}

} /* namespace tone_ferry::ui::desktop::view_detail */
