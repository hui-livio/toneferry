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
void LocalPlaybackView::setup_stage_content(QGridLayout& body)
{
    stageArtwork_.setObjectName(QStringLiteral("fullscreenArtwork"));
    stageArtwork_.setAlignment(Qt::AlignCenter);
    stageTrackTitle_.setObjectName(QStringLiteral("fullscreenTrackTitle"));
    stageTrackTitle_.setProperty("toneferryHeadingScale", 1.85);
    stageTrackTitle_.setTextFormat(Qt::PlainText);
    stageTrackTitle_.setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    stageTrackSource_.setObjectName(QStringLiteral("fullscreenTrackSource"));
    stageTrackSource_.setAccessibleName(text("Show local source"));
    stageTrackSource_.setEnabled(false);
    stageTrackSource_.hide();
    auto* details{
        new QBoxLayout{QBoxLayout::TopToBottom, &stageTrackDetails_}
    };
    details->setContentsMargins(0, 0, 0, 0);
    details->setSpacing(4);
    details->addWidget(&stageTrackTitle_, 1);
    details->addWidget(&stageTrackSource_, 0, Qt::AlignLeft);
    stageTrackLayout_ = new QBoxLayout{QBoxLayout::LeftToRight, &stageTrack_};
    stageTrackLayout_->setContentsMargins(0, 0, 0, 0);
    stageTrackLayout_->addWidget(&stageArtwork_, 0, Qt::AlignVCenter);
    stageTrackLayout_->addWidget(&stageTrackDetails_, 1);

    stageContentLayout_ = new QBoxLayout{QBoxLayout::TopToBottom, &stageContent_};
    stageContentLayout_->setContentsMargins(0, 0, 0, 0);
    stageContentLayout_->addWidget(&stageTrack_);
    stageContentLayout_->addWidget(&stageLyrics_, 1);
    body.addWidget(&stageContent_, 0, 0);
    arrange_stage();
    update_stage_title();
    stageContent_.installEventFilter(this);
    stageTrackTitle_.installEventFilter(this);
}

void LocalPlaybackView::arrange_stage()
{
    constexpr int kSideBySideWidth{920};
    constexpr int kSideBySideHeight{420};
    const auto    area{stageContent_.size()};
    /* en: On short windows prioritize the lyrics viewport over a tall cover. Change only the layouts,
       so the lyrics model, selection and queue overlay stay attached to the same stage.
       zh_CN: 矮窗口中优先给歌词视口留空间，不强制显示大封面。只重排布局，歌词模型、选中状态和队列浮层仍挂在原舞台。 */
    const bool wide{area.width() >= kSideBySideWidth && area.height() >= kSideBySideHeight};
    const int  side{wide ? std::min(area.width() / 4, area.height() / 2) : 64};
    const int  inset{wide ? area.width() / 16 : 0};
    stageContentLayout_->setDirection(wide ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
    stageContentLayout_->setContentsMargins(inset, wide ? 20 : 0, inset, 0);
    stageContentLayout_->setSpacing(wide ? 48 : 12);
    stageContentLayout_->setAlignment(&stageTrack_, wide ? Qt::AlignVCenter : Qt::Alignment{});
    stageTrackLayout_->setDirection(wide ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
    stageTrackLayout_->setSpacing(wide ? 16 : 12);
    /* en: At large font sizes the Fluent frame can leave less than a full lyric row. Place the
       source beside the elidable title instead of reducing either font or shrinking the viewport.
       zh_CN: 大字号下 Fluent 窗框可能让歌词不足一行。将来源移至可省略的曲名旁，不缩小字号或压缩歌词视口。 */
    const bool compact{!wide && area.height() < 4 * stageTrackTitle_.fontMetrics().height()};
    auto*      details{static_cast<QBoxLayout*>(stageTrackDetails_.layout())};
    details->setDirection(compact ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
    stageTrack_.setMaximumWidth(wide ? side : QWIDGETSIZE_MAX);
    if (stageArtwork_.width() != side || stageArtwork_.height() != side)
    {
        stageArtwork_.setFixedSize(side, side);
        static const QPixmap cover{QStringLiteral(":/toneferry/assets/branding/toneferry-icon-preview.png")};
        stageArtwork_.setPixmap(
            cover.scaled(side * 2 / 3, side * 2 / 3, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    }
}

void LocalPlaybackView::update_stage_title()
{
    const auto& title{trackTitle_};
    const auto  visible{QFontMetrics{stageTrackTitle_.font()}.elidedText(title, Qt::ElideRight,
                                                                         stageTrackTitle_.contentsRect().width())};
    stageTrackTitle_.setText(visible);
    stageTrackTitle_.setAccessibleName(title);
    stageTrackTitle_.setToolTip(visible != title ? QStringLiteral("<p>%1</p>").arg(title.toHtmlEscaped()) : QString{});
}

void LocalPlaybackView::update_title_entry_name()
{
    titleEntry_.setAccessibleName(text("Open full-screen playback: %1").arg(trackTitle_));
}

void LocalPlaybackView::set_playback_title(const QString& title)
{
    trackTitle_ = title.isEmpty() ? text("No track playing") : title;
    update_title_entry_name();
    update_stage_title();
    stageTrackSource_.setVisible(!title.isEmpty());
    arrange_player_columns();
}

void LocalPlaybackView::setup_fullscreen(QVBoxLayout& shell, QBoxLayout& player)
{
    fullscreen_.setObjectName(QStringLiteral("fullscreenPlayback"));
    fullscreen_.setAccessibleName(text("Full-screen playback"));
    fullscreen_.setFocusPolicy(Qt::StrongFocus);
    fullscreen_.setAttribute(Qt::WA_StyledBackground);
    fullscreen_.installEventFilter(this);
    progress_.installEventFilter(this);
    openFullscreen_.setObjectName(QStringLiteral("openFullscreenPlayback"));
    closeFullscreen_.setObjectName(QStringLiteral("closeFullscreenPlayback"));
    lyricsStatus_.setObjectName(QStringLiteral("fullscreenLyricsStatus"));
    lyricsList_.setObjectName(QStringLiteral("fullscreenLyrics"));
    retryLyrics_.setObjectName(QStringLiteral("retryFullscreenLyrics"));
    lyricsSettings_.setObjectName(QStringLiteral("fullscreenLyricsTiming"));
    lyricsSize_.setObjectName(QStringLiteral("fullscreenLyricsSize"));
    lyricsSize_.setAccessibleName(text("Lyrics font size"));
    lyricsSize_.addItem(text("Small"), 1.30);
    lyricsSize_.addItem(text("Medium"), 1.65);
    lyricsSize_.addItem(text("Large"), 2.00);
    lyricsSize_.setCurrentIndex(1);
    lyricsSettingsPanel_.setObjectName(QStringLiteral("fullscreenLyricsOffsetPanel"));
    lyricsOffsetValue_.setObjectName(QStringLiteral("fullscreenLyricsOffset"));
    lyricsOffsetStatus_.setObjectName(QStringLiteral("fullscreenLyricsOffsetStatus"));
    lyricsEarlier_.setObjectName(QStringLiteral("fullscreenLyricsEarlier"));
    lyricsLater_.setObjectName(QStringLiteral("fullscreenLyricsLater"));
    resetLyricsOffset_.setObjectName(QStringLiteral("fullscreenLyricsOffsetReset"));
    lyricsEarlier_.setAccessibleName(text("Show lyrics 100 milliseconds earlier"));
    lyricsLater_.setAccessibleName(text("Show lyrics 100 milliseconds later"));
    resetLyricsOffset_.setAccessibleName(text("Reset lyrics timing"));
    lyricsOffsetStatus_.setWordWrap(true);
    lyricsOffsetStatus_.setTextFormat(Qt::PlainText);
    lyricsList_.setAccessibleName(text("Lyrics"));
    lyricsList_.setSelectionMode(QAbstractItemView::NoSelection);
    lyricsList_.setWordWrap(true);
    lyricsList_.setTextElideMode(Qt::ElideNone);
    lyricsList_.setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    lyricsList_.viewport()->installEventFilter(this);
    lyricsList_.installEventFilter(this);
    lyricsStatus_.setTextFormat(Qt::PlainText);
    lyricsStatus_.setWordWrap(true);
    /* en: The full reading interval starts on release; holding the thumb must never recenter the list.
       zh_CN: 从松开滑块开始保留完整阅读时间，按住滑块期间不能自动回到当前行。 */
    followLyrics_.setTimerType(Qt::PreciseTimer);
    followLyrics_.setSingleShot(true);
    followLyrics_.setInterval(5000);
    connect(&followLyrics_, &QTimer::timeout, this, [this] { follow_current_lyric(); });
    connect(lyricsList_.verticalScrollBar(), &QScrollBar::sliderReleased, this, [this] { followLyrics_.start(); });
    connect(lyricsList_.verticalScrollBar(), &QScrollBar::actionTriggered, this, [this] { followLyrics_.start(); });
    auto* stage{new QVBoxLayout{&fullscreen_}};
    stage->setContentsMargins(24, 10, 24, 12);
    stage->setSpacing(12);
    auto* header{new QHBoxLayout{}};
    header->addWidget(&closeFullscreen_);
    header->addStretch();
    header->addWidget(new QLabel{text("Now playing"), &fullscreen_});
    header->addWidget(&lyricsSettings_);
    reduceStageMotion_.setObjectName(QStringLiteral("fullscreenReduceMotion"));
    reduceStageMotion_.setToolTip(text("Keep playback controls visible while using full-screen playback"));
    header->addWidget(&reduceStageMotion_);
    stage->addLayout(header);
    /* en: Share width, not height, with the lyrics. Scroll the settings rather than compressing actions.
       zh_CN: 设置与歌词并排分配宽度，不抢占歌词高度；空间不足时滚动设置而非压缩按钮。 */
    lyricsSettingsPanel_.setWidgetResizable(true);
    lyricsSettingsPanel_.setFrameShape(QFrame::NoFrame);
    auto* settings{new QWidget{&lyricsSettingsPanel_}};
    settings->setObjectName(QStringLiteral("lyricsSettingsContent"));
    auto* timing{new QVBoxLayout{settings}};
    timing->setSizeConstraint(QLayout::SetMinimumSize);
    timing->setContentsMargins(8, 4, 8, 4);
    auto* sizeRow{new QHBoxLayout{}};
    auto* sizeLabel{
        new QLabel{text("Lyrics &font size"), settings}
    };
    sizeLabel->setBuddy(&lyricsSize_);
    sizeRow->addWidget(sizeLabel);
    sizeRow->addWidget(&lyricsSize_);
    sizeRow->addStretch(1);
    timing->addLayout(sizeRow);
    auto* offsetLayout{new QVBoxLayout{&lyricsOffsetControls_}};
    offsetLayout->setContentsMargins(0, 0, 0, 0);
    offsetLayout->addWidget(&lyricsOffsetValue_);
    offsetLayout->addWidget(&lyricsLater_);
    offsetLayout->addWidget(&resetLyricsOffset_);
    offsetLayout->addWidget(&lyricsEarlier_);
    offsetLayout->addWidget(&lyricsOffsetStatus_);
    timing->addWidget(&lyricsOffsetControls_);
    timing->addStretch();
    lyricsSettingsPanel_.setWidget(settings);
    lyricsSettingsPanel_.hide();
    auto* body{new QGridLayout{&stageBody_}};
    body->setContentsMargins(0, 0, 0, 0);
    auto* lyrics{new QVBoxLayout{&stageLyrics_}};
    lyrics->setContentsMargins(0, 0, 0, 0);
    lyrics->addWidget(&lyricsStatus_);
    lyrics->addWidget(&lyricsList_, 1);
    lyrics->addWidget(&retryLyrics_, 0, Qt::AlignLeft);
    setup_stage_content(*body);
    body->setColumnStretch(0, 1);
    body->addWidget(&lyricsSettingsPanel_, 0, 1);
    stageSource_.setObjectName(QStringLiteral("fullscreenSourcePanel"));
    stageSource_.setAccessibleName(text("Track sources"));
    stageSource_.setMinimumWidth(240);
    closeStageSource_.setObjectName(QStringLiteral("closeFullscreenSource"));
    stageSourceList_.setObjectName(QStringLiteral("fullscreenSourceList"));
    stageSourceList_.setAccessibleName(text("Saved local track"));
    stageSourceList_.setSelectionMode(QAbstractItemView::NoSelection);
    stageSourceList_.setWordWrap(true);
    stageSourceState_.setWordWrap(true);
    auto* sources{new QVBoxLayout{&stageSource_}};
    sources->addWidget(&closeStageSource_, 0, Qt::AlignRight);
    sources->addWidget(new QLabel{text("Local source"), &stageSource_});
    sources->addWidget(&stageSourceState_);
    sources->addWidget(&stageSourceList_, 1);
    body->addWidget(&stageSource_, 0, 0, Qt::AlignRight);
    stageSource_.hide();
    connect(&stageTrackSource_, &QPushButton::clicked, this, [this] { show_stage_source(!stageSource_.isVisible()); });
    connect(&closeStageSource_, &QPushButton::clicked, this, [this] { show_stage_source(false); });
    body->addWidget(&stageQueue_, 0, 0, Qt::AlignRight);
    setup_stage_queue();
    stage->addWidget(&stageBody_, 1);
    shell.addWidget(&fullscreen_, 1);
    fullscreen_.hide();
    player.addWidget(&openFullscreen_);
    connect(&openFullscreen_, &QPushButton::clicked, this, [this] { show_fullscreen(true, &openFullscreen_); });
    connect(&closeFullscreen_, &QPushButton::clicked, this, [this] { show_fullscreen(false); });
    connect(&fullscreenShortcut_, &QShortcut::activated, this, [this] { show_fullscreen(!fullscreen_.isVisible()); });
    connect(&leaveFullscreenShortcut_, &QShortcut::activated, this, [this] {
        if (stageQueue_.isVisible())
            show_stage_queue(false);
        else if (stageSource_.isVisible())
            show_stage_source(false);
        else if (lyricsSettingsPanel_.isVisible())
        {
            /* en: The Fluent flyout is nonmodal. Let the first Escape dismiss only the expanded choice.
               zh_CN: Fluent 下拉层是非模态的。第一次按 Esc 只关闭已展开的选项。 */
            const auto* choice{QAccessible::queryAccessibleInterface(&lyricsSize_)};
            if (choice && choice->state().expanded)
            {
                lyricsSize_.hidePopup();
                lyricsSize_.setFocus(Qt::PopupFocusReason);
            }
            else
                close_lyrics_settings();
        }
        else
            show_fullscreen(false);
    });
    connect(&lyricsSettings_, &QPushButton::clicked, this, [this] {
        if (lyricsSettingsPanel_.isVisible())
            close_lyrics_settings();
        else
        {
            show_stage_queue(false, false);
            show_stage_source(false, false);
            /* en: Show first so the size hint reflects the current font, then reserve room for vertical scrolling.
               zh_CN: 先显示以取得当前字号下的尺寸提示，再预留纵向滚动条宽度。 */
            lyricsSettingsPanel_.show();
            lyricsSettingsPanel_.setMinimumWidth(lyricsSettingsPanel_.widget()->minimumSizeHint().width() +
                                                 lyricsSettingsPanel_.verticalScrollBar()->sizeHint().width());
            lyricsSize_.setFocus();
        }
    });
    connect(&lyricsSize_, &QComboBox::currentIndexChanged, this, [this] { update_lyrics_font(); });
    update_lyrics_font();
    connect(&lyricsEarlier_, &QPushButton::clicked, this, [this] { adjust_lyrics_offset(100); });
    connect(&lyricsLater_, &QPushButton::clicked, this, [this] { adjust_lyrics_offset(-100); });
    connect(&resetLyricsOffset_, &QPushButton::clicked, this, [this] { adjust_lyrics_offset(std::nullopt); });
    leaveFullscreenShortcut_.setAutoRepeat(false);
    leaveFullscreenShortcut_.setEnabled(false);
    connect(&windowFullscreenShortcut_, &QShortcut::activated, this,
            [this] { setWindowState(windowState() ^ Qt::WindowFullScreen); });
    connect(&retryLyrics_, &QPushButton::clicked, this, [this] {
        closeFullscreen_.setFocus();
        request_lyrics();
        refresh_fullscreen();
    });
}

bool LocalPlaybackView::eventFilter(QObject* target, QEvent* event)
{
    if (event->type() == QEvent::Resize)
    {
        if (target == settingsViewport_)
            arrange_theme_tiles(settingsViewport_->width());
        else if (target == &stageContent_)
            arrange_stage();
        else if (target == &stageTrackTitle_)
            update_stage_title();
    }
    if (event->type() == QEvent::FocusIn || event->type() == QEvent::FocusOut)
    {
        const bool focused{event->type() == QEvent::FocusIn};
        if (target == &artworkEntry_ || target == &titleEntry_)
            set_frame_state(*static_cast<QWidget*>(target)->parentWidget(), "toneferryFocused", focused);
        else if (auto* radio{qobject_cast<QRadioButton*>(target)}; radio && radio->group() == themeChoices_)
            set_frame_state(*radio->parentWidget(), "toneferryFocused", focused);
    }
    /* en: Only the focused stage or progress slider owns seeking, never a key bubbling up from a child.
       zh_CN: 仅聚焦的舞台或进度条处理定位，不接管子控件向上传递的按键。 */
    if (event->type() == QEvent::KeyPress && (target == &fullscreen_ || target == &progress_) &&
        target == QApplication::focusWidget())
    {
        const auto* key{static_cast<QKeyEvent*>(event)};
        if (target == &fullscreen_ && key->key() == Qt::Key_Space && key->modifiers() == Qt::NoModifier)
        {
            if (!key->isAutoRepeat())
                pause_.click();
            return true;
        }
        if ((key->key() == Qt::Key_Left || key->key() == Qt::Key_Right) &&
            (key->modifiers() == Qt::NoModifier || key->modifiers() == Qt::ShiftModifier))
        {
            if (progress_.isEnabled() && !progress_.isSliderDown() && playback_.state().canSeek_)
            {
                const int step{key->modifiers() == Qt::ShiftModifier ? 30000 : progress_.singleStep()};
                if (playback_.seek_by(key->key() == Qt::Key_Right ? step : -step))
                {
                    pause_.setEnabled(false);
                    show_status(text("Seeking…"));
                }
            }
            return true;
        }
    }
    if (target == lyricsList_.viewport() && event->type() == QEvent::Wheel)
        followLyrics_.start();
    if (target == &lyricsList_ && event->type() == QEvent::KeyPress)
    {
        const auto key{static_cast<QKeyEvent*>(event)->key()};
        if (key == Qt::Key_Up || key == Qt::Key_Down || key == Qt::Key_PageUp || key == Qt::Key_PageDown ||
            key == Qt::Key_Home || key == Qt::Key_End)
            followLyrics_.start();
    }
    return fluent::windowing::Window::eventFilter(target, event);
}

void LocalPlaybackView::show_fullscreen(bool visible, QWidget* opener)
{
    if (closing_ || fullscreen_.isVisible() == visible)
        return;
    /* en: The existing transport strip stays visible as the stage controls. No navigation or playback command
       is issued, and any slider gesture still belongs to the same widget and VM.
       zh_CN: 现有控制栏继续作为全屏控制栏显示。不提交导航或播放命令，滑块操作仍属于同一控件和 VM。 */
    if (visible)
        workspaceFocus_ = opener ? opener : focusWidget();
    workspace_.setVisible(!visible);
    titleBar()->setVisible(!visible);
    openFullscreen_.setVisible(!visible);
    fullscreen_.setVisible(visible);
    update_theme();
    leaveFullscreenShortcut_.setEnabled(visible);
    stageControls_->set_active(visible);
    if (visible)
    {
        closeFullscreen_.setFocus();
        artworkEntry_.setEnabled(false);
        titleEntry_.setEnabled(false);
        static_cast<void>(poll_snapshot());
        follow_current_lyric();
    }
    else
    {
        followLyrics_.stop();
        show_stage_queue(false, false);
        show_stage_source(false, false);
        lyricsSize_.hidePopup();
        lyricsSettingsPanel_.hide();
        offsetFocus_.clear();
        artworkEntry_.setEnabled(true);
        titleEntry_.setEnabled(true);
        if (workspaceFocus_ && workspaceFocus_->isVisible() && workspaceFocus_->isEnabled())
            workspaceFocus_->setFocus();
        else
            openFullscreen_.setFocus();
        workspaceFocus_.clear();
    }
}

void LocalPlaybackView::show_stage_source(bool visible, bool restoreFocus)
{
    if (stageSource_.isHidden() != visible)
        return;
    if (visible && lyricsSettingsPanel_.isVisible())
        close_lyrics_settings();
    stageSource_.setVisible(visible);
    stageLyrics_.setEnabled(!visible);
    if (visible)
    {
        stageSource_.raise();
        closeStageSource_.setFocus();
    }
    else if (restoreFocus)
        stageTrackSource_.setFocus();
}

void LocalPlaybackView::request_lyrics()
{
    if (playback_.request_lyrics() == LyricsSubmission::Admitted && !pump_.isActive())
        pump_.start(10);
}

void LocalPlaybackView::close_lyrics_settings()
{
    lyricsSize_.hidePopup();
    offsetFocus_.clear();
    lyricsSettingsPanel_.hide();
    lyricsSettings_.setFocus();
}

void LocalPlaybackView::adjust_lyrics_offset(std::optional<std::int32_t> step)
{
    const auto submission{playback_.adjust_lyrics_offset(step)};
    if (submission == LyricsSubmission::Ignored)
        return;
    if (submission == LyricsSubmission::Admitted && !pump_.isActive())
        pump_.start(10);
    refresh_lyrics_settings();
}

void LocalPlaybackView::refresh_lyrics_settings()
{
    const auto& lyrics{playback_.state().lyrics_};
    const bool  ready{lyrics.phase_ == LyricsPhase::Ready};
    const bool  synced{ready && lyrics.document_->timeline_.kind() == app::LyricsKind::Synced};
    if (!ready || lyrics.revision_ != shownLyricsRevision_)
    {
        if (lyricsSettingsPanel_.isVisible())
            lyricsSize_.hidePopup();
        if (lyricsSettings_.hasFocus() || lyricsSettingsPanel_.isAncestorOf(focusWidget()))
            closeFullscreen_.setFocus();
        lyricsSettingsPanel_.hide();
        offsetFocus_.clear();
    }
    lyricsSettings_.setVisible(ready);
    lyricsOffsetControls_.setVisible(synced);
    if (!synced)
        return;
    const auto offset{lyrics.document_->offsetMs_};
    const auto value{text("Lyrics offset: %1 ms")
                         .arg(offset > 0 ? QStringLiteral("+") + QString::number(offset) : QString::number(offset))};
    if (lyricsOffsetValue_.text() != value)
        lyricsOffsetValue_.setText(value);
    if (lyrics.offsetSaving_ && lyricsOffsetControls_.isAncestorOf(focusWidget()))
    {
        offsetFocus_ = focusWidget();
        lyricsSettings_.setFocus();
    }
    const auto saving{playback_.lyrics_offset_pending()};
    lyricsEarlier_.setEnabled(!saving && offset < domain::kMaxLyricsOffsetMs);
    lyricsLater_.setEnabled(!saving && offset > -domain::kMaxLyricsOffsetMs);
    resetLyricsOffset_.setEnabled(!saving && offset != 0);
    if (!saving && offsetFocus_)
    {
        if (lyricsSettings_.hasFocus() && offsetFocus_->isVisible() && offsetFocus_->isEnabled())
            offsetFocus_->setFocus();
        offsetFocus_.clear();
    }
    const auto message{lyrics.offsetSaving_   ? text("Saving lyrics timing…")
                       : lyrics.offsetFailed_ ? text("Lyrics timing could not be saved. Try again.")
                                              : QString{}};
    if (lyricsOffsetStatus_.text() != message)
    {
        lyricsOffsetStatus_.setText(message);
        lyricsOffsetStatus_.setVisible(!message.isEmpty());
        if (lyrics.offsetFailed_)
        {
            QAccessibleAnnouncementEvent announcement{&lyricsOffsetStatus_, message};
            QAccessible::updateAccessibility(&announcement);
        }
    }
}

void LocalPlaybackView::refresh_fullscreen()
{
    if (playback_.state().lyrics_.phase_ == LyricsPhase::Unrequested)
        request_lyrics();
    const auto& lyrics{playback_.state().lyrics_};
    const bool  ready{lyrics.phase_ == LyricsPhase::Ready};
    QString     message;
    switch (lyrics.phase_)
    {
    case LyricsPhase::Loading:
        message = text("Loading lyrics…");
        break;
    case LyricsPhase::Failed:
        message = text("Lyrics could not be loaded.");
        break;
    case LyricsPhase::Missing:
    case LyricsPhase::Unrequested:
        message = text("No lyrics available.");
        break;
    case LyricsPhase::Ready:
        message = lyrics.document_->timeline_.kind() == app::LyricsKind::Synced ? text("Synced lyrics")
                                                                                : text("Unsynced lyrics");
        break;
    }
    if (lyricsStatus_.text() != message)
        lyricsStatus_.setText(message);
    retryLyrics_.setVisible(lyrics.phase_ == LyricsPhase::Failed);
    refresh_lyrics_settings();
    if (shownLyricsRevision_ != lyrics.revision_ || (ready && lyricsList_.count() == 0))
    {
        lyricsList_.clear();
        shownLine_.reset();
        followLyrics_.stop();
        shownLyricsRevision_ = lyrics.revision_;
        if (ready)
            for (const auto& line : lyrics.document_->timeline_.lines())
                lyricsList_.addItem(QString::fromUtf8(line.text_));
    }
    lyricsList_.setVisible(ready);
    if (shownLine_ != lyrics.currentLine_)
    {
        mark_lyric(shownLine_, false);
        shownLine_ = lyrics.currentLine_;
        mark_lyric(shownLine_, true);
        follow_current_lyric();
    }
}

void LocalPlaybackView::update_lyrics_font()
{
    /* en: Retain the reader's top line during manual scrolling or when the text has no timed highlight.
       zh_CN: 手动滚动期间或歌词没有时间高亮时，保留当前视口顶部的行。 */
    const auto anchor{lyricsList_.indexAt(QPoint{0, 0})};
    auto       scaled{font()};
    const auto factor{lyricsSize_.currentData().toDouble()};
    if (scaled.pixelSize() > 0)
        scaled.setPixelSize(qRound(scaled.pixelSize() * factor));
    else if (scaled.pointSizeF() > 0)
        scaled.setPointSizeF(scaled.pointSizeF() * factor);
    lyricsList_.setFont(scaled);
    mark_lyric(shownLine_, true);
    if (shownLine_ && !followLyrics_.isActive())
        follow_current_lyric();
    else if (anchor.isValid())
        lyricsList_.scrollTo(anchor, QAbstractItemView::PositionAtTop);
}

void LocalPlaybackView::mark_lyric(std::optional<std::size_t> line, bool current)
{
    if (!line)
        return;
    if (auto* item{lyricsList_.item(static_cast<int>(*line))})
    {
        auto font{lyricsList_.font()};
        font.setBold(true);
        item->setData(Qt::FontRole, current ? QVariant{font} : QVariant{});
        item->setBackground(current ? lyricHighlightSurface_ : QBrush{});
        item->setForeground(current ? lyricHighlightText_ : QBrush{});
    }
}

void LocalPlaybackView::follow_current_lyric()
{
    if (fullscreen_.isVisible() && !lyricsList_.verticalScrollBar()->isSliderDown() && !followLyrics_.isActive() &&
        shownLine_)
        if (auto* item{lyricsList_.item(static_cast<int>(*shownLine_))})
            lyricsList_.scrollToItem(item, QAbstractItemView::PositionAtCenter);
}

} /* namespace tone_ferry::ui::desktop::view_detail */
