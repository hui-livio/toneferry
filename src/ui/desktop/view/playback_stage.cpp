module;

#include <QAccessible>
#include <QApplication>
#include <QBoxLayout>
#include <QBrush>
#include <QFile>
#include <QFocusEvent>
#include <QFontMetrics>
#include <QFrame>
#include <QGraphicsOpacityEffect>
#include <QGridLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QPointer>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QSlider>
#include <QTimer>
#include <QVariantAnimation>
#include <FluentQt/components/basicinput/Button.h>
#include <FluentQt/components/basicinput/ComboBox.h>
#include <FluentQt/components/foundation/MotionPolicy.h>
#include <FluentQt/components/scrolling/ScrollBar.h>
#include <FluentQt/design/Animation.h>

module ToneFerry.UI.Desktop.PlaybackStage;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Domain;
import ToneFerry.UI.Desktop.PlaybackViewModel;
import ToneFerry.UI.Desktop.ViewSupport;
import ToneFerry.Platform.Arch.LocalPlaybackSession;

namespace tone_ferry::ui::desktop::view_detail
{
namespace
{
namespace app       = core::application;
namespace domain    = core::domain;
using ShellButton   = fluent::basicinput::Button;
using ShellComboBox = fluent::basicinput::ComboBox;

class StageView final : public QObject, public PlaybackStage
{
public:
    explicit StageView(StageHost host) : host_{std::move(host)}
    {
        /* en: Install Fluent scroll bars before wiring the reading timer to slider gestures.
           zh_CN: 在绑定手动阅读计时器与滑块手势前安装 Fluent 滚动条。 */
        for (auto* list : {&lyricsList_, &stageSourceList_})
        {
            list->setVerticalScrollBar(new fluent::scrolling::ScrollBar{Qt::Vertical, list});
            list->setProperty("toneferryFallback", true);
        }
        lyricsSettingsPanel_.setVerticalScrollBar(
            new fluent::scrolling::ScrollBar{Qt::Vertical, &lyricsSettingsPanel_});
        lyricsSize_.setChevronGlyph(QStringLiteral("▾"));
    }

    ~StageView() override
    {
        shutdown();
    }

    QWidget& widget() override
    {
        return fullscreen_;
    }

    QWidget& source_panel() override
    {
        return stageSource_;
    }

    QWidget& lyrics_panel() override
    {
        return lyricsSettingsPanel_;
    }

    QPushButton& reduce_motion() override
    {
        return reduceStageMotion_;
    }

    void setup_fullscreen(QVBoxLayout& shell, QBoxLayout& player, QPushButton& favorite) override;
    void show_fullscreen(bool visible, QWidget* opener = nullptr) override;

    void set_queue_overlay(bool visible) override
    {
        if (visible)
        {
            settle_detail();
            if (lyricsSettingsPanel_.isVisible())
                close_lyrics_settings(false);
            show_stage_source(false, false);
        }
        stageContent_.setEnabled(!visible);
    }

    void set_source_state(const QString& summary) override
    {
        stageSourceState_.setText(summary);
    }

    void set_queue_source(bool saved, const QString& title) override;
    void set_title(const QString& displayTitle, bool hasTrack) override;
    void update_stage_title() override;
    void refresh_fullscreen() override;
    void set_highlight(const QBrush& ink, const QBrush& marker) override;
    void update_lyrics_font() override;
    void shutdown() override;

private:
    void show_stage_source(bool visible, bool restoreFocus = true);
    void close_lyrics_settings(bool restoreFocus = true);
    void present_detail(QWidget& panel, bool visible, bool animate = true);
    void render_detail(double progress);
    void settle_detail();
    void setup_stage_content(QGridLayout& body);
    void arrange_stage();
    void sync_favorite();
    void sync_motion_icon();
    bool eventFilter(QObject* target, QEvent* event) override;
    void request_lyrics();
    void adjust_lyrics_offset(std::optional<std::int32_t> step);
    void refresh_lyrics_settings();
    void mark_lyric(std::optional<std::size_t> line, bool current);
    void follow_current_lyric();

    StageHost                  host_;
    QString                    trackTitle_{text("No track playing")};
    QWidget                    fullscreen_{&host_.window_};
    ShellButton                openFullscreen_{text("Full-screen playback"), &host_.window_};
    ShellButton                closeFullscreen_{text("Back to workspace"), &fullscreen_};
    QWidget                    stageBody_{&fullscreen_};
    QWidget                    stageContent_{&stageBody_};
    QWidget                    stageTrack_{&stageContent_};
    QLabel                     stageArtwork_{&stageTrack_};
    QWidget                    stageTrackDetails_{&stageTrack_};
    QLabel                     stageTrackTitle_{&stageTrackDetails_};
    QPushButton*               favoriteAction_{};
    ShellButton                stageFavorite_{&stageTrackDetails_};
    ShellButton                stageTrackSource_{text("Local source"), &stageTrackDetails_};
    QBoxLayout*                stageTrackLayout_{};
    QBoxLayout*                stageContentLayout_{};
    QWidget                    stageLyrics_{&stageContent_};
    QLabel                     lyricsStatus_{&stageLyrics_};
    QListWidget                lyricsList_{&stageLyrics_};
    ShellButton                retryLyrics_{text("Retry lyrics"), &stageLyrics_};
    QFrame                     stageSource_{&stageBody_};
    ShellButton                closeStageSource_{text("Close sources"), &stageSource_};
    QLabel                     stageSourceState_{&stageSource_};
    QListWidget                stageSourceList_{&stageSource_};
    ShellButton                lyricsSettings_{text("Lyrics settings…"), &fullscreen_};
    ShellButton                reduceStageMotion_{text("Reduce motion"), &fullscreen_};
    QScrollArea                lyricsSettingsPanel_{&stageBody_};
    ShellComboBox              lyricsSize_{&lyricsSettingsPanel_};
    QWidget                    lyricsOffsetControls_{&lyricsSettingsPanel_};
    QLabel                     lyricsOffsetValue_{&lyricsOffsetControls_};
    QLabel                     lyricsOffsetStatus_{&lyricsOffsetControls_};
    ShellButton                lyricsEarlier_{text("Earlier +100 ms"), &lyricsOffsetControls_};
    ShellButton                lyricsLater_{text("Later −100 ms"), &lyricsOffsetControls_};
    ShellButton                resetLyricsOffset_{text("Reset"), &lyricsOffsetControls_};
    QShortcut                  fullscreenShortcut_{QKeySequence{Qt::CTRL | Qt::SHIFT | Qt::Key_F}, &host_.window_};
    QShortcut                  leaveFullscreenShortcut_{QKeySequence{Qt::Key_Escape}, &host_.window_};
    QShortcut                  windowFullscreenShortcut_{QKeySequence{Qt::Key_F11}, &host_.window_};
    QPointer<QWidget>          workspaceFocus_;
    QPointer<QWidget>          offsetFocus_;
    QTimer                     followLyrics_;
    QLabel                     detailExit_{&stageBody_};
    QVariantAnimation          detailMotion_{&stageBody_};
    QWidget*                   detailPanel_{};
    QBrush                     lyricHighlightText_;
    QIcon                      lyricMarker_;
    std::uint64_t              shownLyricsRevision_{};
    std::optional<std::size_t> shownLine_;
};

void StageView::shutdown()
{
    /* en: The shared slider outlives this page. Remove all filters and scroll callbacks before
       child teardown, which can issue synchronous resize and value-change events.
       zh_CN: 共享滑块比舞台页面长寿。子控件销毁时可能同步发出尺寸与数值变化事件，
       必须先移除所有过滤器和滚动回调。 */
    settle_detail();
    followLyrics_.stop();
    if (favoriteAction_)
        favoriteAction_->removeEventFilter(this);
    reduceStageMotion_.removeEventFilter(this);
    host_.progress_.removeEventFilter(this);
    fullscreen_.removeEventFilter(this);
    stageContent_.removeEventFilter(this);
    stageTrackTitle_.removeEventFilter(this);
    lyricsList_.removeEventFilter(this);
    lyricsList_.viewport()->removeEventFilter(this);
    disconnect(lyricsList_.verticalScrollBar(), nullptr, this, nullptr);
}

void StageView::set_highlight(const QBrush& ink, const QBrush& marker)
{
    playback_icon(openFullscreen_, "fullscreen");
    playback_icon(closeFullscreen_, "back");
    sync_motion_icon();
    lyricHighlightText_ = ink;
    playback_icon(lyricsSettings_, "lyrics");
    sync_favorite();
    const auto icon{[](const QString& path, const QBrush& color) {
        QFile   file{path};
        QPixmap image;
        if (file.open(QIODevice::ReadOnly))
            image.loadFromData(file.readAll().replace("#000000", color.color().name().toLatin1()), "SVG");
        return QIcon{image};
    }};
    stageTrackSource_.setIcon(icon(QStringLiteral(":/toneferry/assets/playback/source.svg"), ink));
    lyricMarker_ = icon(QStringLiteral(":/toneferry/assets/playback/line.svg"), marker);
    mark_lyric(shownLine_, true);
}

void StageView::set_queue_source(bool saved, const QString& title)
{
    /* en: A sample or uncommitted open cannot expose the previous saved source.
       zh_CN: 样例和未提交的打开操作不得继续展示上一条已保存来源。 */
    if (detailPanel_ == &stageSource_ &&
        (!saved || stageSourceList_.count() == 0 || stageSourceList_.item(0)->text() != title))
        settle_detail();
    if (!saved && !stageSource_.isHidden())
    {
        show_stage_source(false, false);
        closeFullscreen_.setFocus();
    }
    stageTrackSource_.setEnabled(saved);
    stageSourceList_.clear();
    if (saved)
        stageSourceList_.addItem(title);
}

void StageView::set_title(const QString& displayTitle, bool hasTrack)
{
    trackTitle_ = displayTitle;
    update_stage_title();
    if (!hasTrack)
        stageTrackSource_.setEnabled(false);
}

void StageView::setup_stage_content(QGridLayout& body)
{
    stageArtwork_.setObjectName(QStringLiteral("fullscreenArtwork"));
    stageArtwork_.setAlignment(Qt::AlignCenter);
    stageTrackTitle_.setObjectName(QStringLiteral("fullscreenTrackTitle"));
    stageTrackTitle_.setProperty("toneferryHeadingScale", 2.0);
    stageTrackTitle_.setTextFormat(Qt::PlainText);
    stageTrackTitle_.setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    stageTrackSource_.setObjectName(QStringLiteral("fullscreenTrackSource"));
    stageTrackSource_.setAccessibleName(text("Show local source"));
    stageTrackSource_.setEnabled(false);
    stageTrackSource_.setFluentLayout(ShellButton::IconBefore);
    stageFavorite_.setObjectName(QStringLiteral("fullscreenFavorite"));
    stageFavorite_.setCheckable(true);
    auto* details{
        new QBoxLayout{QBoxLayout::TopToBottom, &stageTrackDetails_}
    };
    details->setContentsMargins(0, 0, 0, 0);
    details->setSpacing(4);
    details->addWidget(&stageTrackTitle_, 1);
    auto* actions{new QHBoxLayout{}};
    actions->addWidget(&stageFavorite_);
    actions->addWidget(&stageTrackSource_);
    actions->addStretch();
    details->addLayout(actions);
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

void StageView::arrange_stage()
{
    constexpr int kSideBySideWidth{850};
    constexpr int kSideBySideHeight{420};
    const auto    area{stageContent_.size()};
    /* en: On short windows prioritize the lyrics viewport over a tall cover. Change only the layouts,
       so the lyrics model, selection and queue overlay stay attached to the same stage.
       zh_CN: 矮窗口中优先给歌词视口留空间，不强制显示大封面。只重排布局，歌词模型、选中状态和队列浮层仍挂在原舞台。 */
    const bool wide{area.width() >= kSideBySideWidth && area.height() >= kSideBySideHeight};
    /* en: Center five normal lyric rows on the wide stage. Keep the full viewport for compact layouts.
       zh_CN: 宽舞台居中呈现五行标准歌词，紧凑布局保留整个可用阅读区域。 */
    const int lineHeight{lyricsList_.fontMetrics().height() + 18};
    stageLyrics_.setMaximumHeight(wide ? 5 * lineHeight : QWIDGETSIZE_MAX);
    const int side{wide ? std::min((area.width() + 48) / 4, area.height() - stageTrackDetails_.sizeHint().height() - 48)
                        : 64};
    const int inset{wide ? area.width() / 13 : 0};
    stageContentLayout_->setDirection(wide ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
    stageContentLayout_->setContentsMargins(inset, wide ? 20 : 0, inset, 0);
    stageContentLayout_->setAlignment(&stageTrack_, wide ? Qt::AlignVCenter : Qt::Alignment{});
    stageTrackLayout_->setDirection(wide ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
    stageTrackLayout_->setSpacing(wide ? 16 : 12);
    /* en: At large font sizes the Fluent frame can leave less than a full lyric row. Place the
       source beside the elidable title instead of reducing either font or shrinking the viewport.
       zh_CN: 大字号下 Fluent 窗框可能让歌词不足一行。将来源移至可省略的曲名旁，不缩小字号或压缩歌词视口。 */
    const bool compact{!wide && area.height() < 4 * stageTrackTitle_.fontMetrics().height()};
    stageContentLayout_->setSpacing(wide ? area.width() / 13 : (compact ? 4 : 12));
    auto* details{static_cast<QBoxLayout*>(stageTrackDetails_.layout())};
    details->setDirection(compact ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
    stageTrack_.setMaximumWidth(wide ? side : QWIDGETSIZE_MAX);
    if (stageArtwork_.width() != side || stageArtwork_.height() != side)
    {
        stageArtwork_.setFixedSize(side, side);
        static const QPixmap cover{QStringLiteral(":/toneferry/assets/playback/cover.svg")};
        stageArtwork_.setPixmap(cover.scaled(side, side, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    }
}

void StageView::sync_motion_icon()
{
    /* en: Reflect the effective preference, including system changes and failed-save rollback.
       zh_CN: 跟随实际生效的偏好，包括系统变化及保存失败后的回滚。 */
    const bool reduced{reduceStageMotion_.isChecked()};
    playback_icon(reduceStageMotion_, reduced ? "motion_off" : "motion", reduced);
    reduceStageMotion_.setToolTip(reduced ? text("Restore motion") : text("Reduce motion"));
}

void StageView::sync_favorite()
{
    if (!favoriteAction_)
        return;
    const bool saved{favoriteAction_->isChecked()};
    stageFavorite_.setChecked(saved);
    stageFavorite_.setEnabled(favoriteAction_->isEnabled());
    const auto label{saved ? text("Remove current track from favorites") : text("Add current track to favorites")};
    stageFavorite_.setText(label);
    stageFavorite_.setAccessibleName(label);
    stageFavorite_.setToolTip(label);
    playback_icon(stageFavorite_, saved ? "saved" : "heart");
}

void StageView::update_stage_title()
{
    const auto& title{trackTitle_};
    const auto  visible{QFontMetrics{stageTrackTitle_.font()}.elidedText(title, Qt::ElideRight,
                                                                         stageTrackTitle_.contentsRect().width())};
    stageTrackTitle_.setText(visible);
    stageTrackTitle_.setAccessibleName(title);
    stageTrackTitle_.setToolTip(visible != title ? QStringLiteral("<p>%1</p>").arg(title.toHtmlEscaped()) : QString{});
}

void StageView::setup_fullscreen(QVBoxLayout& shell, QBoxLayout& player, QPushButton& favorite)
{
    /* en: Both hearts invoke the same action, including its pending-write lock and rollback.
       zh_CN: 两个收藏入口共用同一操作及其等待写入时的禁用与回滚行为。 */
    favoriteAction_ = &favorite;
    favorite.installEventFilter(this);
    connect(&favorite, &QPushButton::toggled, this, [this] { sync_favorite(); });
    connect(&stageFavorite_, &QPushButton::clicked, &favorite, &QPushButton::click);
    closeFullscreen_.setAccessibleName(closeFullscreen_.text());
    fullscreen_.setObjectName(QStringLiteral("fullscreenPlayback"));
    fullscreen_.setAccessibleName(text("Full-screen playback"));
    fullscreen_.setFocusPolicy(Qt::StrongFocus);
    fullscreen_.setAttribute(Qt::WA_StyledBackground);
    fullscreen_.installEventFilter(this);
    host_.progress_.installEventFilter(this);
    openFullscreen_.setObjectName(QStringLiteral("openFullscreenPlayback"));
    closeFullscreen_.setObjectName(QStringLiteral("closeFullscreenPlayback"));
    lyricsStatus_.setObjectName(QStringLiteral("fullscreenLyricsStatus"));
    lyricsList_.setObjectName(QStringLiteral("fullscreenLyrics"));
    retryLyrics_.setObjectName(QStringLiteral("retryFullscreenLyrics"));
    lyricsSettings_.setObjectName(QStringLiteral("fullscreenLyricsTiming"));
    lyricsSize_.setObjectName(QStringLiteral("fullscreenLyricsSize"));
    lyricsSize_.setAccessibleName(text("Lyrics font size"));
    lyricsSize_.addItem(text("Small"), 1.30);
    lyricsSize_.addItem(text("Medium"), 1.80);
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
    lyricsStatus_.setAlignment(Qt::AlignCenter);
    lyricsStatus_.setProperty("toneferryMuted", true);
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
    lyricsSettings_.setEnabled(false);
    lyricsSettings_.hide();
    reduceStageMotion_.setObjectName(QStringLiteral("fullscreenReduceMotion"));
    reduceStageMotion_.setCheckable(true);
    reduceStageMotion_.setAccessibleName(reduceStageMotion_.text());
    reduceStageMotion_.setAccessibleDescription(
        text("Keep playback controls visible while using full-screen playback"));
    reduceStageMotion_.installEventFilter(this);
    connect(&reduceStageMotion_, &QPushButton::toggled, this, &StageView::sync_motion_icon);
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
    detailExit_.setObjectName(QStringLiteral("fullscreenDetailExit"));
    detailExit_.setAttribute(Qt::WA_TransparentForMouseEvents);
    detailExit_.hide();
    for (QWidget* panel : std::array<QWidget*, 3>{&stageSource_, &lyricsSettingsPanel_, &detailExit_})
    {
        auto* opacity{new QGraphicsOpacityEffect{panel}};
        opacity->setEnabled(false);
        panel->setGraphicsEffect(opacity);
    }
    detailMotion_.setObjectName(QStringLiteral("fullscreenDetailMotion"));
    connect(&detailMotion_, &QVariantAnimation::valueChanged, this,
            [this](const QVariant& value) { render_detail(value.toDouble()); });
    connect(&detailMotion_, &QVariantAnimation::finished, this, &StageView::settle_detail);
    connect(&fluent::MotionPolicy::instance(), &fluent::MotionPolicy::modeChanged, this, &StageView::settle_detail);
    connect(&stageTrackSource_, &QPushButton::clicked, this, [this] { show_stage_source(!stageSource_.isVisible()); });
    connect(&closeStageSource_, &QPushButton::clicked, this, [this] { show_stage_source(false); });
    body->addWidget(&host_.queuePanel_(), 0, 0, Qt::AlignRight);
    stage->addWidget(&stageBody_, 1);
    shell.addWidget(&fullscreen_, 1);
    fullscreen_.hide();
    player.insertWidget(player.count() - 1, &openFullscreen_);
    player.insertWidget(player.count() - 1, &lyricsSettings_);
    connect(&openFullscreen_, &QPushButton::clicked, this, [this] { show_fullscreen(true, &openFullscreen_); });
    connect(&closeFullscreen_, &QPushButton::clicked, this, [this] { show_fullscreen(false); });
    connect(&fullscreenShortcut_, &QShortcut::activated, this, [this] { show_fullscreen(!fullscreen_.isVisible()); });
    connect(&leaveFullscreenShortcut_, &QShortcut::activated, this, [this] {
        if (host_.queuePanel_().isVisible())
            host_.showStageQueue_(false, true);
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
            host_.showStageQueue_(false, false);
            show_stage_source(false, false);
            /* en: Showing applies pending font changes before we measure the scroll content.
               zh_CN: 先显示以应用挂起的字号变更，再测量滚动内容。 */
            lyricsSettingsPanel_.show();
            lyricsSettingsPanel_.setMinimumWidth(lyricsSettingsPanel_.widget()->minimumSizeHint().width() +
                                                 lyricsSettingsPanel_.verticalScrollBar()->sizeHint().width());
            present_detail(lyricsSettingsPanel_, true);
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
            [this] { host_.window_.setWindowState(host_.window_.windowState() ^ Qt::WindowFullScreen); });
    connect(&retryLyrics_, &QPushButton::clicked, this, [this] {
        closeFullscreen_.setFocus();
        request_lyrics();
        refresh_fullscreen();
    });
}

bool StageView::eventFilter(QObject* target, QEvent* event)
{
    /* en: Keep the stage as the Space/seek target after a pointer click. Show the panel outline
       only for keyboard navigation, or when explicit accessibility feedback is requested.
       zh_CN: 鼠标点击后舞台仍接收空格和定位键，仅在键盘导航或明确开启无障碍反馈时显示面板焦点框。 */
    if (target == &fullscreen_)
    {
        const auto type{event->type()};
        if (type == QEvent::FocusIn || type == QEvent::MouseButtonPress || type == QEvent::KeyPress)
        {
            const bool keyboard{
                type == QEvent::KeyPress ||
                (type == QEvent::FocusIn && static_cast<QFocusEvent*>(event)->reason() != Qt::MouseFocusReason)};
            const bool outline{keyboard || host_.window_.property("accessibilityMode").toBool() ||
                               QAccessible::isActive()};
            if (fullscreen_.property("toneferryFocused").toBool() != outline)
                set_frame_state(fullscreen_, "toneferryFocused", outline);
        }
    }
    if (target == &reduceStageMotion_ && event->type() == QEvent::EnabledChange)
        sync_motion_icon();
    if (target == favoriteAction_ && event->type() == QEvent::EnabledChange)
        sync_favorite();
    if (target == &fullscreen_ && (event->type() == QEvent::Resize || event->type() == QEvent::Hide))
        settle_detail();
    if (event->type() == QEvent::Resize)
    {
        if (target == &stageContent_)
            arrange_stage();
        else if (target == &stageTrackTitle_)
            update_stage_title();
    }
    /* en: Only the focused stage or progress slider owns seeking, never a key bubbling up from a child.
       zh_CN: 仅聚焦的舞台或进度条处理定位，不接管子控件向上传递的按键。 */
    if (event->type() == QEvent::KeyPress && (target == &fullscreen_ || target == &host_.progress_) &&
        target == QApplication::focusWidget())
    {
        const auto* key{static_cast<QKeyEvent*>(event)};
        if (target == &fullscreen_ && key->key() == Qt::Key_Space && key->modifiers() == Qt::NoModifier)
        {
            if (!key->isAutoRepeat())
                host_.pause_.click();
            return true;
        }
        if ((key->key() == Qt::Key_Left || key->key() == Qt::Key_Right) &&
            (key->modifiers() == Qt::NoModifier || key->modifiers() == Qt::ShiftModifier))
        {
            if (host_.progress_.isEnabled() && !host_.progress_.isSliderDown() && host_.playback_.state().canSeek_)
            {
                const int step{key->modifiers() == Qt::ShiftModifier ? 30000 : host_.progress_.singleStep()};
                if (host_.playback_.seek_by(key->key() == Qt::Key_Right ? step : -step))
                {
                    host_.pause_.setEnabled(false);
                    host_.showStatus_(text("Seeking…"));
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
    return QObject::eventFilter(target, event);
}

void StageView::show_fullscreen(bool visible, QWidget* opener)
{
    if (host_.closing_ || fullscreen_.isVisible() == visible)
        return;
    /* en: The existing transport strip stays visible as the stage controls. No navigation or playback command
       is issued, and any slider gesture still belongs to the same widget and VM.
       zh_CN: 现有控制栏继续作为全屏控制栏显示。不提交导航或播放命令，滑块操作仍属于同一控件和 VM。 */
    if (visible)
        workspaceFocus_ = opener ? opener : host_.window_.focusWidget();
    openFullscreen_.setVisible(!visible);
    lyricsSettings_.setVisible(visible);
    fullscreen_.setVisible(visible);
    leaveFullscreenShortcut_.setEnabled(visible);
    host_.setStageActive_(visible);
    if (visible)
    {
        closeFullscreen_.setFocus();
        /* en: Polling an unstarted session would replace the home recovery action with an idle snapshot.
           zh_CN: 轮询未启动的会话会用空闲快照覆盖首页的恢复入口。 */
        if (host_.playback_.state().snapshot_.queue_.revision_)
            host_.pollSnapshot_();
        else
            refresh_fullscreen();
        follow_current_lyric();
    }
    else
    {
        followLyrics_.stop();
        host_.showStageQueue_(false, false);
        show_stage_source(false, false);
        lyricsSize_.hidePopup();
        lyricsSettingsPanel_.hide();
        offsetFocus_.clear();
        if (workspaceFocus_ && workspaceFocus_->isVisible() && workspaceFocus_->isEnabled())
            workspaceFocus_->setFocus();
        else
            openFullscreen_.setFocus();
        workspaceFocus_.clear();
    }
}

void StageView::render_detail(double progress)
{
    if (!detailPanel_)
        return;
    QWidget& surface{detailPanel_->isHidden() ? static_cast<QWidget&>(detailExit_) : *detailPanel_};
    static_cast<QGraphicsOpacityEffect*>(surface.graphicsEffect())->setOpacity(progress);
    const int edge{stageBody_.contentsRect().right() + 1};
    surface.move(edge - surface.width() + qRound(12 * (1.0 - progress)), surface.y());
}

void StageView::settle_detail()
{
    detailMotion_.stop();
    if (!detailPanel_)
        return;
    if (!detailPanel_->isHidden())
        render_detail(1.0);
    detailPanel_->graphicsEffect()->setEnabled(false);
    detailExit_.hide();
    detailExit_.clear();
    detailPanel_ = nullptr;
}

void StageView::present_detail(QWidget& panel, bool visible, bool animate)
{
    /* en: Only a reversal on the same panel inherits progress. Switching panels discards the
       previous snapshot before the new panel can accept focus.
       zh_CN: 只有同一面板反向时才继承进度。换面板时先清除旧快照，再允许新面板接收焦点。 */
    const double from{detailPanel_ == &panel ? detailMotion_.currentValue().toDouble() : (visible ? 0.0 : 1.0)};
    settle_detail();
    const double to{visible ? 1.0 : 0.0};
    const int    duration{fluent::MotionPolicy::instance().resolvedDuration(
        visible ? Animation::Duration::Fast : 100, animate && !QAccessible::isActive() && from != to)};
    /* en: Hide real controls immediately on close. The outgoing image cannot receive input.
       zh_CN: 关闭时立即隐藏真实控件，退场图像不接收输入。 */
    if (!visible && duration)
    {
        detailExit_.setGeometry(panel.geometry());
        detailExit_.setPixmap(panel.grab());
        detailExit_.show();
        detailExit_.raise();
    }
    panel.setVisible(visible);
    stageBody_.layout()->activate();
    if (!duration)
        return;
    detailMotion_.setDuration(duration);
    detailMotion_.setEasingCurve(
        Animation::getEasing(visible ? Animation::EasingType::Decelerate : Animation::EasingType::Accelerate));
    detailMotion_.setStartValue(from);
    detailMotion_.setEndValue(to);
    detailPanel_ = &panel;
    (visible ? panel.graphicsEffect() : detailExit_.graphicsEffect())->setEnabled(true);
    render_detail(from);
    detailMotion_.start();
}

void StageView::show_stage_source(bool visible, bool restoreFocus)
{
    if (stageSource_.isHidden() != visible)
        return;
    if (visible)
    {
        host_.showStageQueue_(false, false);
        if (lyricsSettingsPanel_.isVisible())
            close_lyrics_settings(false);
    }
    present_detail(stageSource_, visible, visible || restoreFocus);
    stageLyrics_.setEnabled(!visible);
    if (visible)
    {
        stageSource_.raise();
        closeStageSource_.setFocus();
    }
    else if (restoreFocus)
        stageTrackSource_.setFocus();
}

void StageView::request_lyrics()
{
    if (host_.playback_.request_lyrics() == LyricsSubmission::Admitted && !host_.pump_.isActive())
        host_.pump_.start(10);
}

void StageView::close_lyrics_settings(bool restoreFocus)
{
    lyricsSize_.hidePopup();
    offsetFocus_.clear();
    present_detail(lyricsSettingsPanel_, false, restoreFocus);
    if (restoreFocus)
        lyricsSettings_.setFocus();
}

void StageView::adjust_lyrics_offset(std::optional<std::int32_t> step)
{
    const auto submission{host_.playback_.adjust_lyrics_offset(step)};
    if (submission == LyricsSubmission::Ignored)
        return;
    if (submission == LyricsSubmission::Admitted && !host_.pump_.isActive())
        host_.pump_.start(10);
    refresh_lyrics_settings();
}

void StageView::refresh_lyrics_settings()
{
    const auto& lyrics{host_.playback_.state().lyrics_};
    const bool  ready{lyrics.phase_ == LyricsPhase::Ready};
    const bool  synced{ready && lyrics.document_->timeline_.kind() == app::LyricsKind::Synced};
    if (!ready || lyrics.revision_ != shownLyricsRevision_)
    {
        if (detailPanel_ == &lyricsSettingsPanel_)
            settle_detail();
        if (lyricsSettingsPanel_.isVisible())
            lyricsSize_.hidePopup();
        if (lyricsSettings_.hasFocus() || lyricsSettingsPanel_.isAncestorOf(host_.window_.focusWidget()))
            closeFullscreen_.setFocus();
        lyricsSettingsPanel_.hide();
        offsetFocus_.clear();
    }
    if (lyricsSettings_.isEnabled() != ready)
    {
        lyricsSettings_.setEnabled(ready);
        playback_icon(lyricsSettings_, "lyrics");
    }
    lyricsOffsetControls_.setVisible(synced);
    if (!synced)
        return;
    const auto offset{lyrics.document_->offsetMs_};
    const auto value{text("Lyrics offset: %1 ms")
                         .arg(offset > 0 ? QStringLiteral("+") + QString::number(offset) : QString::number(offset))};
    if (lyricsOffsetValue_.text() != value)
        lyricsOffsetValue_.setText(value);
    if (lyrics.offsetSaving_ && lyricsOffsetControls_.isAncestorOf(host_.window_.focusWidget()))
    {
        offsetFocus_ = host_.window_.focusWidget();
        lyricsSettings_.setFocus();
    }
    const auto saving{host_.playback_.lyrics_offset_pending()};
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

void StageView::refresh_fullscreen()
{
    if (host_.playback_.state().lyrics_.phase_ == LyricsPhase::Unrequested)
        request_lyrics();
    const auto& lyrics{host_.playback_.state().lyrics_};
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
    {
        lyricsStatus_.setText(message);
        lyricsList_.setAccessibleDescription(message);
    }
    retryLyrics_.setVisible(lyrics.phase_ == LyricsPhase::Failed);
    refresh_lyrics_settings();
    if (shownLyricsRevision_ != lyrics.revision_ || (ready && lyricsList_.count() == 0))
    {
        /* en: Equal-length documents can retain the previous pixel offset. Reset only on rebuild
           so progress updates preserve manual reading within the same song.
           zh_CN: 行数相同的文档可能沿用旧像素偏移。仅在重建时归顶，避免进度刷新打断同曲手动阅读。 */
        lyricsList_.clear();
        lyricsList_.scrollToTop();
        shownLine_.reset();
        followLyrics_.stop();
        shownLyricsRevision_ = lyrics.revision_;
        if (ready)
            for (const auto& line : lyrics.document_->timeline_.lines())
                lyricsList_.addItem(QString::fromUtf8(line.text_));
    }
    lyricsStatus_.setVisible(!ready);
    lyricsList_.setVisible(ready);
    if (shownLine_ != lyrics.currentLine_)
    {
        mark_lyric(shownLine_, false);
        shownLine_ = lyrics.currentLine_;
        mark_lyric(shownLine_, true);
        follow_current_lyric();
    }
}

void StageView::update_lyrics_font()
{
    /* en: Retain the reader's top line during manual scrolling or when the text has no timed highlight.
       zh_CN: 手动滚动期间或歌词没有时间高亮时，保留当前视口顶部的行。 */
    const auto anchor{lyricsList_.indexAt(QPoint{0, 0})};
    auto       scaled{host_.window_.font()};
    lyricsSize_.setFont(scaled);
    const auto factor{lyricsSize_.currentData().toDouble()};
    if (scaled.pixelSize() > 0)
        scaled.setPixelSize(qRound(scaled.pixelSize() * factor));
    else if (scaled.pointSizeF() > 0)
        scaled.setPointSizeF(scaled.pointSizeF() * factor);
    scaled.setWeight(QFont::Medium);
    lyricsList_.setFont(scaled);
    lyricsList_.setIconSize(QSize{4, QFontMetrics{scaled}.height()});
    if (stageContentLayout_)
        arrange_stage();
    mark_lyric(shownLine_, true);
    if (shownLine_ && !followLyrics_.isActive())
        follow_current_lyric();
    else if (anchor.isValid())
        lyricsList_.scrollTo(anchor, QAbstractItemView::PositionAtTop);
}

void StageView::mark_lyric(std::optional<std::size_t> line, bool current)
{
    if (!line)
        return;
    if (auto* item{lyricsList_.item(static_cast<int>(*line))})
    {
        auto font{lyricsList_.font()};
        font.setWeight(QFont::Bold);
        if (font.pixelSize() > 0)
            font.setPixelSize(qRound(font.pixelSize() * 1.12));
        else if (font.pointSizeF() > 0)
            font.setPointSizeF(font.pointSizeF() * 1.12);
        item->setData(Qt::FontRole, current ? QVariant{font} : QVariant{});
        /* en: Mark playback independently of selection so keyboard reading never moves the indicator.
           zh_CN: 播放标记独立于选中状态，键盘阅读不会改变当前歌词标记。 */
        item->setIcon(current ? lyricMarker_ : QIcon{});
        item->setForeground(current ? lyricHighlightText_ : QBrush{});
    }
}

void StageView::follow_current_lyric()
{
    if (fullscreen_.isVisible() && !lyricsList_.verticalScrollBar()->isSliderDown() && !followLyrics_.isActive() &&
        shownLine_)
        if (auto* item{lyricsList_.item(static_cast<int>(*shownLine_))})
            lyricsList_.scrollToItem(item, QAbstractItemView::PositionAtCenter);
}

} /* namespace */

std::unique_ptr<PlaybackStage> make_playback_stage(StageHost host)
{
    return std::make_unique<StageView>(std::move(host));
}

} /* namespace tone_ferry::ui::desktop::view_detail */
