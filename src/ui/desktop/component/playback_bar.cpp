module;

#include <QApplication>
#include <QBoxLayout>
#include <QFile>
#include <QFrame>
#include <QGraphicsOpacityEffect>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QShortcut>
#include <QSlider>
#include <QStyle>
#include <QStyleOptionSlider>
#include <FluentQt/components/basicinput/Button.h>
#include <FluentQt/components/foundation/MotionPolicy.h>
#include <FluentQt/components/status_info/ToolTip.h>
#include <FluentQt/design/Animation.h>

module ToneFerry.UI.Desktop.PlaybackBar;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.LocalPlaybackSession;
import ToneFerry.UI.Desktop.PlaybackViewModel;
import ToneFerry.UI.Desktop.ViewSupport;

namespace tone_ferry::ui::desktop::view_detail
{
namespace
{
namespace domain  = core::domain;
using ShellButton = fluent::basicinput::Button;

class StageEntryButton final : public ShellButton
{
public:
    using ShellButton::ShellButton;

    /** en: Size from the real presentation inside the button, including a title that wraps at large scales.
        zh_CN: 按按钮内的实际内容定尺寸，包含大字号下可换行的曲名。 */
    QSize sizeHint() const override;

    /** en: Preserve the contained widget's minimum and keep a usable pointer target.
        zh_CN: 保留内容的最小尺寸，同时保持可操作的点击区域。 */
    QSize minimumSizeHint() const override;
};

QSize StageEntryButton::sizeHint() const
{
    return layout() ? layout()->totalSizeHint().expandedTo(QSize{40, 24}) : ShellButton::sizeHint();
}

QSize StageEntryButton::minimumSizeHint() const
{
    return layout() ? layout()->totalMinimumSize().expandedTo(QSize{40, 24}) : ShellButton::minimumSizeHint();
}

class SeekSlider final : public QSlider
{
public:
    using QSlider::QSlider;

private:
    void mousePressEvent(QMouseEvent* event) override;

    void mouseReleaseEvent(QMouseEvent* event) override;
};

void SeekSlider::mousePressEvent(QMouseEvent* event)
{
    /* en: Groove presses can change the value before QSlider marks the handle down. Include both
     * style-defined groove actions in the same press/preview/release gesture as a handle drag.
     * zh_CN: 轨道按下可能先改值再标记把手按下。把样式定义的跳转和翻页都纳入与拖动把手相同的按下、预览、释放流程。
     */
    QStyleOptionSlider option{};
    initStyleOption(&option);
    const auto buttons{style()->styleHint(QStyle::SH_Slider_AbsoluteSetButtons, &option, this) |
                       style()->styleHint(QStyle::SH_Slider_PageSetButtons, &option, this)};
    if (minimum() != maximum() && event->buttons() == event->button() && (buttons & event->button()))
    {
        setSliderDown(true);
    }
    QSlider::mousePressEvent(event);
}

void SeekSlider::mouseReleaseEvent(QMouseEvent* event)
{
    QSlider::mouseReleaseEvent(event);
    if (event->buttons() == Qt::NoButton)
    {
        setSliderDown(false);
    }
}

class BarController final : public QObject, public PlaybackBar
{
public:
    explicit BarController(BarHost host) : host_{std::move(host)}
    {
        progress_.setProperty("toneferryFallback", true);
    }

    ~BarController() override
    {
        for (auto* button : playback_buttons())
            button->removeEventFilter(this);
        host_.optionsBar_.removeEventFilter(this);
        artworkEntry_.removeEventFilter(this);
        titleEntry_.removeEventFilter(this);
    }

    QSlider& progress() override
    {
        return progress_;
    }

    QWidget& slot() override
    {
        return *slot_;
    }

    QWidget& frame() override
    {
        return *frame_;
    }

    QBoxLayout& setup() override;
    void set_title(const QString& displayTitle, bool hasTrack) override;
    void refresh_icons() override;
    void arrange_player_columns() override;

    void set_stage_active(bool active) override
    {
        stageActive_ = active;
        artworkEntry_.setEnabled(!active);
        titleEntry_.setEnabled(!active);
        arrange_player_columns();
    }

private:
    std::array<QPushButton*, 9> playback_buttons() const
    {
        return {&host_.pause_,           &host_.previous_, &host_.next_,    &host_.stop_,  &host_.openQueue_,
                &host_.favoriteCurrent_, &host_.muted_,    &host_.shuffle_, &host_.repeat_};
    }

    void refresh_button_icons();

    bool eventFilter(QObject* target, QEvent* event) override
    {
        if (event->type() == QEvent::EnabledChange && std::ranges::contains(playback_buttons(), target))
            refresh_button_icons();
        /* en: Mode buttons share volume's receipt lock even after moving to the center.
           zh_CN: 模式按钮移到中间后仍与音量共用回执等待期间的禁用状态。 */
        if (target == &host_.optionsBar_ && event->type() == QEvent::EnabledChange)
            for (auto* mode : {&host_.shuffle_, &host_.repeat_})
                mode->setEnabled(host_.optionsBar_.isEnabled());
        /* en: Preserve the old selector's direct keys on the focused cycle button.
           zh_CN: 循环按钮获得焦点时保留原选择器的直接选择键。 */
        if (target == &host_.repeat_ && event->type() == QEvent::KeyPress && host_.repeat_.isEnabled())
        {
            const auto* key{static_cast<QKeyEvent*>(event)};
            if (key->modifiers() == Qt::NoModifier && (key->key() == Qt::Key_End || key->key() == Qt::Key_Home))
            {
                host_.changeOptions_(
                    {.repeat_ = key->key() == Qt::Key_End ? domain::RepeatMode::One : domain::RepeatMode::Off});
                return true;
            }
        }
        if ((target == &artworkEntry_ || target == &titleEntry_) &&
            (event->type() == QEvent::FocusIn || event->type() == QEvent::FocusOut))
            set_frame_state(*static_cast<QWidget*>(target)->parentWidget(), "toneferryFocused",
                            event->type() == QEvent::FocusIn);
        return QObject::eventFilter(target, event);
    }

    void finish_title_fade();

    static constexpr int kPlayerColumnGap{16};
    static constexpr int kPlayerRowGap{6};

    bool    stageActive_{};
    BarHost host_;
    /* en: The window owns the layout tree because it also hosts controls borrowed from the shell.
       Deleting their parent here would free those value members before the shell can destroy them.
       zh_CN: 布局树还挂载了向窗口借用的控件，故由窗口拥有。若在此删除父控件，
       会在窗口析构这些值成员前提前释放它们。 */
    QWidget*                           slot_{};
    QFrame*                            frame_{};
    QVBoxLayout*                       playerLayout_{};
    QBoxLayout*                        playerColumns_{};
    QBoxLayout*                        playerOptions_{};
    QHBoxLayout*                       playerActions_{};
    QLabel*                            note_{};
    StageEntryButton                   artworkEntry_{&host_.window_};
    StageEntryButton                   titleEntry_{&host_.window_};
    QString                            trackTitle_{text("No track playing")};
    QLabel                             title_{trackTitle_, &host_.window_};
    QGraphicsOpacityEffect*            titleOpacity_{new QGraphicsOpacityEffect{&title_}};
    QPropertyAnimation                 titleFade_{titleOpacity_, "opacity", &title_};
    std::optional<domain::QueueItemId> titleItem_;
    bool                               hasTrack_{};
    SeekSlider                         progress_{Qt::Horizontal, &host_.window_};
    std::optional<domain::QueueItemId> dragItem_;
    bool                               previewMoved_{};
};

void BarController::set_title(const QString& displayTitle, bool hasTrack)
{
    /* en: A file open can preview its title under the old queue ID. Do not count its later
     * confirmation as a second change. Distinct committed IDs can share a title.
     * zh_CN: 打开文件时可能沿用旧队列 ID 预显曲名，随后确认不应重复淡入。不同已提交项也可能同名。 */
    const auto item{host_.playback_.state().snapshot_.queue_.playbackItem_};
    const bool renamed{displayTitle != trackTitle_};
    const bool changed{hasTrack && hasTrack_ && (renamed || (titleItem_ && item && titleItem_ != item))};
    titleItem_  = !hasTrack || (renamed && titleItem_ == item) ? std::nullopt : item;
    hasTrack_   = hasTrack;
    trackTitle_ = displayTitle;
    titleEntry_.setAccessibleName(text("Open full-screen playback: %1").arg(trackTitle_));
    arrange_player_columns();
    if (!hasTrack)
        return finish_title_fade();
    if (!changed)
        return;

    finish_title_fade();
    const auto duration{fluent::MotionPolicy::instance().resolvedDuration(Animation::Duration::Fast)};
    if (!duration || !title_.isVisible())
        return;
    /* en: The stage owns the frame fade. Avoid nested effects and keep the focus ring opaque.
     * zh_CN: 舞台管理整栏淡出，避免嵌套效果，并保持按钮焦点环不透明。 */
    if (auto* effect{frame_->graphicsEffect()})
    {
        if (effect->isEnabled())
            return;
        connect(effect, &QGraphicsEffect::enabledChanged, this, &BarController::finish_title_fade,
                Qt::UniqueConnection);
    }
    titleFade_.setDuration(duration);
    titleOpacity_->setEnabled(true);
    titleFade_.start();
}

void BarController::finish_title_fade()
{
    titleFade_.stop();
    titleOpacity_->setOpacity(1.0);
    titleOpacity_->setEnabled(false);
}

QBoxLayout& BarController::setup()
{
    slot_         = new QWidget{&host_.window_};
    playerLayout_ = new QVBoxLayout{slot_};
    playerLayout_->setContentsMargins(0, 0, 0, 0);
    frame_ = new QFrame{slot_};
    frame_->setObjectName(QStringLiteral("playbackControls"));
    playerLayout_->addWidget(frame_);
    frame_->setFrameShape(QFrame::StyledPanel);
    playerColumns_ = new QBoxLayout{QBoxLayout::LeftToRight, frame_};
    playerColumns_->setContentsMargins(22, 6, 22, 6);
    frame_->setMinimumHeight(88);
    playerColumns_->setSpacing(kPlayerColumnGap);
    const auto group{[this] {
        auto* widget{new QWidget{frame_}};
        /* en: The outer window may shrink before the groups reflow; don't publish a three-column minimum.
           zh_CN: 分组重排前允许外层窗口缩窄，不把三列宽度作为窗口最小宽度。 */
        widget->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        playerColumns_->addWidget(widget);
        return widget;
    }};
    auto*      summary{new QHBoxLayout{group()}};
    auto*      center{new QVBoxLayout{group()}};
    playerOptions_ = new QBoxLayout{QBoxLayout::LeftToRight, group()};
    for (auto* layout : std::array<QBoxLayout*, 3>{summary, center, playerOptions_})
        layout->setContentsMargins(0, 0, 0, 0);
    const auto entryFrame{[this](ShellButton& entry) {
        auto* frame{new QFrame{frame_}};
        frame->setProperty("toneferryStageEntry", true);
        auto* layout{new QVBoxLayout{frame}};
        layout->setContentsMargins(2, 2, 2, 2);
        layout->addWidget(&entry);
        entry.setAutoDefault(false);
        entry.setFocusPolicy(Qt::StrongFocus);
        entry.setCursor(Qt::PointingHandCursor);
        entry.setFluentStyle(ShellButton::Subtle);
        entry.setFocusVisual(false);
        entry.installEventFilter(this);
        connect(&entry, &QPushButton::clicked, this, [this, opener = &entry] { host_.openStage_(opener); });
        return frame;
    }};
    auto*      artworkEntryFrame{entryFrame(artworkEntry_)};
    artworkEntry_.setObjectName(QStringLiteral("openFullscreenFromArtwork"));
    artworkEntry_.setAccessibleName(text("Open full-screen playback from artwork"));
    artworkEntry_.setMinimumSize(48, 48);
    artworkEntry_.setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    auto* artworkLayout{new QVBoxLayout{&artworkEntry_}};
    artworkLayout->setContentsMargins(0, 0, 0, 0);
    auto* artwork{new QFrame{&artworkEntry_}};
    /* en: The cover and title remain presentation widgets; pointer events hit their real buttons.
       zh_CN: 封面和曲名仍是显示控件，指针事件交给外层按钮。 */
    artwork->setAttribute(Qt::WA_TransparentForMouseEvents);
    artworkLayout->addWidget(artwork);
    artwork->setObjectName(QStringLiteral("playbackArtwork"));
    auto* artLayout{new QHBoxLayout{artwork}};
    artLayout->setContentsMargins(3, 3, 3, 3);
    note_ = new QLabel{artwork};
    note_->setAlignment(Qt::AlignCenter);
    artLayout->addWidget(note_);
    summary->addWidget(artworkEntryFrame, 0, Qt::AlignVCenter);
    auto* trackInfo{new QVBoxLayout{}};
    trackInfo->setSpacing(2);
    trackInfo->setAlignment(Qt::AlignVCenter);
    host_.status_.setIndent(4);
    summary->addLayout(trackInfo, 1);
    summary->addWidget(&host_.favoriteCurrent_, 0, Qt::AlignVCenter);
    title_.setProperty("toneferryHeadingScale", 1.08);
    title_.setMinimumWidth(130);
    host_.status_.setMinimumWidth(130);
    host_.status_.setProperty("toneferryMuted", true);
    title_.setObjectName(QStringLiteral("playbackTitle"));
    title_.setGraphicsEffect(titleOpacity_);
    finish_title_fade();
    titleFade_.setObjectName(QStringLiteral("playbackTitleFade"));
    titleFade_.setStartValue(0.0);
    titleFade_.setEndValue(1.0);
    titleFade_.setEasingCurve(Animation::getEasing(Animation::EasingType::Decelerate));
    connect(&titleFade_, &QPropertyAnimation::finished, this, &BarController::finish_title_fade);
    connect(&fluent::MotionPolicy::instance(), &fluent::MotionPolicy::modeChanged, this,
            &BarController::finish_title_fade);
    host_.status_.setObjectName(QStringLiteral("playbackStatus"));
    auto* titleEntryFrame{entryFrame(titleEntry_)};
    titleEntry_.setObjectName(QStringLiteral("openFullscreenFromTitle"));
    QSizePolicy titleEntryPolicy{QSizePolicy::Preferred, QSizePolicy::Preferred};
    titleEntryPolicy.setHeightForWidth(true);
    titleEntry_.setSizePolicy(titleEntryPolicy);
    titleEntry_.setMinimumHeight(24);
    title_.setAttribute(Qt::WA_TransparentForMouseEvents);
    auto* titleLayout{new QVBoxLayout{&titleEntry_}};
    titleLayout->setContentsMargins(2, 0, 2, 0);
    titleLayout->addWidget(&title_);
    trackInfo->addWidget(titleEntryFrame);
    trackInfo->addWidget(&host_.status_);
    titleEntry_.setAccessibleName(text("Open full-screen playback: %1").arg(trackTitle_));
    for (auto* label : {&title_, &host_.status_})
    {
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(true);
        label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    }
    auto* seekRow{new QHBoxLayout{}};
    seekRow->addWidget(&host_.time_);
    seekRow->addWidget(&progress_, 1);
    seekRow->addWidget(&host_.duration_);
    host_.time_.setProperty("toneferryMuted", true);
    host_.duration_.setProperty("toneferryMuted", true);
    connect(&progress_, &QSlider::sliderMoved, this, [this](int value) {
        previewMoved_ = true;
        host_.showTime_(value);
    });
    progress_.setObjectName(QStringLiteral("playbackProgress"));
    progress_.setAccessibleName(text("Playback position in milliseconds"));
    progress_.setSingleStep(5000);
    progress_.setPageStep(10000);
    progress_.setEnabled(false);
    const auto seek = [this](int value, std::optional<domain::QueueItemId> item) {
        if (host_.playback_.seek(static_cast<std::uint32_t>(value), item))
        {
            host_.pause_.setEnabled(false);
            host_.showStatus_(text("Seeking…"));
        }
    };
    /* en: Commit a drag on release even if it returned to its start. Non-drag changes (e.g. keys) seek directly.
       zh_CN: 拖回起点也在释放时定位；键盘等非拖动改值直接定位。 */
    connect(&progress_, &QSlider::sliderPressed, this,
            [this] { dragItem_ = host_.playback_.state().snapshot_.queue_.playbackItem_; });
    connect(&progress_, &QSlider::sliderReleased, this, [this, seek] {
        if (std::exchange(previewMoved_, false) && progress_.isEnabled())
        {
            seek(progress_.sliderPosition(), dragItem_);
        }
    });
    connect(&progress_, &QSlider::valueChanged, this, [this, seek](int value) {
        if (!progress_.isSliderDown() && progress_.isEnabled())
        {
            seek(value, host_.playback_.state().snapshot_.queue_.playbackItem_);
        }
    });
    trackInfo->addWidget(&host_.resumeSaved_);
    host_.resumeSaved_.setObjectName(QStringLiteral("resumeSavedPlayback"));
    host_.resumeSaved_.hide();
    auto* transport{new QHBoxLayout{}};
    transport->setSpacing(6);
    transport->addStretch();
    transport->addWidget(&host_.shuffle_);
    transport->addWidget(&host_.previous_);
    transport->addWidget(&host_.pause_);
    transport->addWidget(&host_.next_);
    transport->addWidget(&host_.repeat_);
    transport->addStretch();
    center->setAlignment(Qt::AlignVCenter);
    center->setSpacing(2);
    center->addLayout(transport);
    center->addLayout(seekRow);
    auto* optionsRow{new QHBoxLayout{&host_.optionsBar_}};
    optionsRow->setContentsMargins(0, 0, 0, 0);
    host_.optionsBar_.installEventFilter(this);
    host_.shuffle_.setCheckable(true);
    host_.muted_.setCheckable(true);
    host_.repeat_.setObjectName(QStringLiteral("playbackRepeat"));
    host_.shuffle_.setObjectName(QStringLiteral("playbackShuffle"));
    host_.optionsBar_.setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    host_.volume_.setMaximumWidth(100);
    host_.volume_.setAccessibleName(text("Volume percent"));
    host_.volume_.setObjectName(QStringLiteral("playbackVolume"));
    host_.volume_.setRange(0, 100);
    host_.volume_.setTracking(false);
    /* en: Keep drag feedback synchronous and separate from the gain committed on release.
       zh_CN: 拖动反馈同步跟手，实际增益仍在松开后提交。 */
    auto* preview{new fluent::status_info::ToolTip{&host_.volume_}};
    preview->setObjectName(QStringLiteral("volumePreview"));
    preview->setThemeSource(&host_.volume_);
    preview->setAnimationEnabled(false);
    const auto showPreview{[this, preview] {
        auto& slider{host_.volume_};
        if (!slider.isSliderDown())
            return;
        preview->setText(QString::number(slider.sliderPosition()) + QLatin1Char('%'));
        preview->adjustSize();
        preview->move(slider.mapToGlobal(QPoint{(slider.width() - preview->width()) / 2, -preview->height()}));
        preview->show();
    }};
    connect(&host_.volume_, &QSlider::sliderPressed, this, showPreview);
    connect(&host_.volume_, &QSlider::sliderMoved, this, showPreview);
    connect(&host_.volume_, &QSlider::sliderReleased, preview, &QWidget::hide);
    host_.muted_.setObjectName(QStringLiteral("playbackMuted"));
    optionsRow->addWidget(&host_.muted_);
    optionsRow->addWidget(&host_.volume_, 1);
    playerOptions_->addStretch();
    playerOptions_->addWidget(&host_.optionsBar_);
    host_.optionsBar_.setEnabled(false);
    connect(&host_.repeat_, &QPushButton::clicked, this, [this] {
        using enum domain::RepeatMode;
        const auto mode{host_.playback_.state().snapshot_.options_.repeat_};
        host_.changeOptions_({.repeat_ = mode == Off ? All : mode == All ? One : Off});
    });
    connect(&host_.shuffle_, &QPushButton::clicked, this,
            [this](bool checked) { host_.changeOptions_({.shuffle_ = checked}); });
    connect(&host_.muted_, &QPushButton::clicked, this,
            [this](bool checked) { host_.changeOptions_({.muted_ = checked}); });
    connect(&host_.volume_, &QSlider::valueChanged, this,
            [this](int value) { host_.changeOptions_({.volume_ = static_cast<float>(value) / 100.0F}); });
    host_.previous_.setObjectName(QStringLiteral("previousPlayback"));
    host_.next_.setObjectName(QStringLiteral("nextPlayback"));
    connect(&host_.previous_, &QPushButton::clicked, this, [this] { host_.submitQueue_(host_.playback_.previous()); });
    connect(&host_.next_, &QPushButton::clicked, this, [this] { host_.submitQueue_(host_.playback_.next()); });
    const auto shortcut{[this](Qt::Key key, auto action) {
        auto* binding{
            new QShortcut{QKeySequence{Qt::CTRL | key}, &host_.window_}
        };
        binding->setAutoRepeat(key == Qt::Key_Up || key == Qt::Key_Down);
        if (key != Qt::Key_M)
        {
            /* en: Disable before shortcut dispatch so editors keep their native word navigation.
               zh_CN: 在分派快捷键前禁用绑定，保留编辑框原生的按词移动操作。 */
            connect(qApp, &QApplication::focusChanged, this, [binding](QWidget*, QWidget* focus) {
                binding->setEnabled(!focus || !focus->testAttribute(Qt::WA_InputMethodEnabled));
            });
        }
        connect(binding, &QShortcut::activated, this, [this, action] {
            if (!host_.closing_ && !host_.volume_.isSliderDown())
                action();
        });
    }};
    shortcut(Qt::Key_Left, [this] { host_.previous_.click(); });
    shortcut(Qt::Key_Right, [this] { host_.next_.click(); });
    shortcut(Qt::Key_M, [this] { host_.muted_.click(); });
    const auto adjustVolume{[this](int step) {
        if (host_.volume_.isEnabled())
            host_.volume_.setValue(host_.volume_.value() + step);
    }};
    shortcut(Qt::Key_Up, [adjustVolume] { adjustVolume(5); });
    shortcut(Qt::Key_Down, [adjustVolume] { adjustVolume(-5); });
    host_.pause_.setObjectName(QStringLiteral("pausePlayback"));
    host_.pause_.setEnabled(false);
    for (auto* button : playback_buttons())
        button->installEventFilter(this);
    playerActions_ = new QHBoxLayout{};
    playerActions_->addWidget(&host_.stop_);
    playerActions_->addWidget(&host_.openDevices_);
    playerActions_->addWidget(&host_.openQueue_);
    playerOptions_->addLayout(playerActions_);
    playerActions_->setSpacing(4);
    host_.stop_.setObjectName(QStringLiteral("stopPlayback"));
    host_.stop_.setEnabled(false);
    return *playerActions_;
}

void BarController::refresh_icons()
{
    const auto palette{host_.window_.property("playbackPalette").value<QPalette>()};
    QFile      file{QStringLiteral(":/toneferry/assets/playback/note.svg")};
    QPixmap    note;
    if (file.open(QIODevice::ReadOnly) &&
        note.loadFromData(file.readAll().replace("#000000", palette.text().color().name().toLatin1()), "SVG"))
    {
        note.setDevicePixelRatio(3);
        note_->setPixmap(note);
    }
    refresh_button_icons();
}

void BarController::refresh_button_icons()
{
    playback_icon(host_.favoriteCurrent_, host_.favoriteCurrent_.isChecked() ? "saved" : "heart");
    playback_icon(host_.previous_, "previous");
    playback_icon(host_.next_, "next");
    playback_icon(host_.stop_, "stop");
    playback_icon(host_.openQueue_, "queue");
    playback_icon(host_.pause_, host_.pause_.text() == text("Pause") ? "pause" : "play");
    const auto& options{host_.playback_.state().snapshot_.options_};
    playback_icon(host_.shuffle_, "shuffle", options.shuffle_);
    playback_icon(host_.muted_, options.muted_ ? "muted" : "speaker");
    playback_icon(host_.repeat_, options.repeat_ == domain::RepeatMode::One ? "one" : "repeat",
                  options.repeat_ != domain::RepeatMode::Off);
}

void BarController::arrange_player_columns()
{
    if (!playerActions_)
        return;
    /* en: Large type needs more space for the two text lines beside the cover.
       zh_CN: 大字号时为封面旁的两行文字分配更多空间。 */
    const auto weights{
        title_.fontMetrics().height() > 24 ? std::array{3, 4, 3}
            : std::array{1, 8, 1}
    };
    const auto margins{playerColumns_->contentsMargins()};
    const int  innerWidth{host_.content_.width() - margins.left() - margins.right() - 2};
    const int  actionsWidth{playerActions_->sizeHint().width()};
    const int  optionsWidth{host_.optionsBar_.sizeHint().width()};
    const int  summaryWidth{playerColumns_->itemAt(0)->widget()->sizeHint().width()};
    std::array widths{summaryWidth, playerColumns_->itemAt(1)->widget()->sizeHint().width(),
                      actionsWidth + optionsWidth + playerOptions_->spacing()};
    /* en: Equal side columns anchor Play to the window center whenever both sides fit.
       zh_CN: 两侧空间足够时使用等宽侧栏，让播放按钮对齐窗口中心。 */
    const int side{std::max(widths.front(), widths.back())};
    if (2 * side + widths[1] + 2 * kPlayerColumnGap <= innerWidth)
        widths.front() = widths.back() = side;
    const auto extra{innerWidth - 2 * kPlayerColumnGap - std::ranges::fold_left(widths, 0, std::plus{})};
    /* en: The summary ignores its preferred width. Give a long title a full row rather than clipping
       wrapped lines in the narrow first column.
       zh_CN: 摘要忽略首选宽度；长曲名改用整行，避免在狭窄首列裁掉换行后的文字。 */
    const auto metrics{title_.fontMetrics()};
    /* en: Use the same layout rounding for both heights. At high scale two rendered lines
       can exceed twice the rounded font spacing.
       zh_CN: 两个高度使用相同的排版取整方式。高缩放下两行实际高度可能超过取整行距的两倍。 */
    const int  twoLines{metrics.boundingRect(0, 0, 0, 0, Qt::AlignLeft, QStringLiteral("M\nM")).height()};
    const auto fits{[&](int width) {
        const auto bounds{metrics.boundingRect(0, 0, width, 0, Qt::TextWordWrap, trackTitle_)};
        return bounds.width() <= width && bounds.height() <= twoLines;
    }};
    const int  columnWidth{title_.minimumWidth() + widths.front() - summaryWidth + extra * weights.front() / 10};
    /* en: The stage already presents the full track summary. Elide the duplicate title before taking
       space from lyrics, but still reflow if the controls themselves cannot fit.
       zh_CN: 舞台已有曲目摘要，底栏重复曲名先省略以保留歌词空间，控件自身放不下时仍然重排。 */
    const bool stacked{extra < 0 || (!stageActive_ && !fits(columnWidth))};
    /* en: Before Fluent lays out its content host, the provisional width may leave no title
       space. The label cannot shrink below its minimum, even during this first measurement.
       zh_CN: Fluent 内容区首次布局前，临时宽度可能没有给标题留出空间。
       即使在这次预测量中，标题也不会缩到标签的最小宽度以下。 */
    const int  available{stacked ? title_.minimumWidth() + std::max(0, innerWidth - summaryWidth) : columnWidth};
    const auto shown{(stageActive_ || stacked) && !fits(available)
                         ? metrics.elidedText(trackTitle_, Qt::ElideRight, available)
                         : trackTitle_};
    if (shown != title_.text())
        title_.setText(shown);
    titleEntry_.setToolTip(shown == trackTitle_ ? QString{}
                                                : QStringLiteral("<p>%1</p>").arg(trackTitle_.toHtmlEscaped()));
    const int titleHeight{std::max(24, title_.heightForWidth(available))};
    if (titleEntry_.minimumHeight() != titleHeight)
        titleEntry_.setMinimumHeight(titleHeight);
    const bool aligned{innerWidth >= actionsWidth + optionsWidth + playerOptions_->spacing()};
    const auto optionsDirection{aligned ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom};
    const auto direction{stacked ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight};
    const bool reflow{playerOptions_->direction() != optionsDirection || playerColumns_->direction() != direction};
    if (playerOptions_->direction() != optionsDirection)
        playerOptions_->setDirection(optionsDirection);
    if (playerColumns_->direction() != direction)
    {
        playerColumns_->setDirection(direction);
        playerColumns_->setSpacing(stacked ? kPlayerRowGap : kPlayerColumnGap);
        /* en: Give the taller player room by tightening only the navigation's gaps, not its hit targets.
           zh_CN: 播放栏变高时只收紧导航间距，不缩小可点击区域。 */
        host_.compactNavigation_(stacked);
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
    if (reflow)
    {
        /* en: Propagate the new row height before the first paint at this width.
           zh_CN: 在新宽度首次绘制前将重排后的行高传给外层布局。 */
        playerColumns_->activate();
        playerLayout_->activate();
        host_.content_.layout()->activate();
    }
}

} /* namespace */

std::unique_ptr<PlaybackBar> make_playback_bar(BarHost host)
{
    return std::make_unique<BarController>(std::move(host));
}

} /* namespace tone_ferry::ui::desktop::view_detail */
