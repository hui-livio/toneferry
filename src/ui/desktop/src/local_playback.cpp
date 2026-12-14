module;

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

module ToneFerry.UI.Desktop.LocalPlayback;

import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.UI.Desktop.PlaybackViewModel;
import ToneFerry.UI.Desktop.LocalRoutes;
import ToneFerry.Platform.Arch.LocalPlaybackSession;

namespace tone_ferry::ui::desktop
{
namespace
{

namespace app         = core::application;
namespace domain      = core::domain;
namespace arch        = platform::arch;
using LocalPlaybackVM = PlaybackViewModel<arch::LocalPlaybackSession>;

#ifdef TONE_FERRY_USE_FLUENT_QT
using ShellButton      = fluent::basicinput::Button;
using ShellComboBox    = fluent::basicinput::ComboBox;
using ShellRadioButton = fluent::basicinput::RadioButton;
#else
using ShellButton      = QPushButton;
using ShellComboBox    = QComboBox;
using ShellRadioButton = QRadioButton;
#endif

class ThemeChoice final : public ShellRadioButton
{
public:
    using ShellRadioButton::ShellRadioButton;

    /** en: Treat the full tile as a hit target without changing the radio's accessibility role.
        zh_CN: 让整张选项卡可点击，同时保留单选按钮的无障碍角色。 */
    bool hitButton(const QPoint& position) const override
    {
        return rect().contains(position);
    }
};

class StageEntryButton final : public ShellButton
{
public:
    using ShellButton::ShellButton;

    /** en: Size from the real presentation inside the button, including a title that wraps at large scales.
        zh_CN: 按按钮内的实际内容定尺寸，包含大字号下可换行的曲名。 */
    QSize sizeHint() const override
    {
        return layout() ? layout()->totalSizeHint().expandedTo(QSize{40, 24}) : ShellButton::sizeHint();
    }

    /** en: Preserve the contained widget's minimum and keep a usable pointer target.
        zh_CN: 保留内容的最小尺寸，同时保持可操作的点击区域。 */
    QSize minimumSizeHint() const override
    {
        return layout() ? layout()->totalMinimumSize().expandedTo(QSize{40, 24}) : ShellButton::minimumSizeHint();
    }
};

void accent_button(ShellButton& button, bool primary = true)
{
#ifdef TONE_FERRY_USE_FLUENT_QT
    button.setFluentStyle(primary ? ShellButton::Accent : ShellButton::Standard);
#endif
    button.setProperty("toneferryAccent", primary);
}

QJsonObject desktop_themes()
{
    QFile tokens{QStringLiteral(":/toneferry/design/tokens/toneferry-tokens.json")};
    if (!tokens.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(tokens.readAll()).object().value(QStringLiteral("themes")).toObject();
}

QPalette apply_desktop_theme(QWidget& window, const QString& name)
{
    static const auto themes{desktop_themes()};
    const auto        theme{themes.value(name).toObject()};
    if (theme.isEmpty())
        return window.palette();
    const auto color{[&](const char* role) { return QColor{theme.value(QLatin1StringView{role}).toString()}; }};
    auto       palette{QApplication::palette()};
    const auto surface{color("surface")};
    const auto background{color("background")};
    const auto elevated{color("elevatedSurface")};
    const auto border{color("border")};
    const auto foreground{color("textPrimary")};
    const auto secondary{color("textSecondary")};
    const auto focus{color("focusRing")};
    const auto accent{color("accentText")};
    const auto onAccent{color("onAccent")};
    palette.setColor(QPalette::Window, background);
    palette.setColor(QPalette::Base, surface);
    palette.setColor(QPalette::AlternateBase, elevated);
    palette.setColor(QPalette::Button, surface);
    palette.setColor(QPalette::WindowText, foreground);
    palette.setColor(QPalette::Text, foreground);
    palette.setColor(QPalette::ButtonText, foreground);
    palette.setColor(QPalette::Highlight, accent);
    palette.setColor(QPalette::HighlightedText, onAccent);
    palette.setColor(QPalette::Link, accent);
    palette.setColor(QPalette::Disabled, QPalette::Text, secondary);
    palette.setColor(QPalette::Disabled, QPalette::WindowText, secondary);
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, secondary);
    window.setPalette(palette);
#ifdef TONE_FERRY_USE_FLUENT_QT
    const auto mode{name == QStringLiteral("highContrast") ? fluent::FluentElement::HighContrast
                    : name == QStringLiteral("dark")       ? fluent::FluentElement::Dark
                                                           : fluent::FluentElement::Light};
    auto&      registry{fluent::ThemeRegistry::instance()};
    auto       colors{registry.colors(mode)};
    colors.bgCanvas = background;
    colors.bgLayer = colors.bgSolid = surface;
    colors.controlDefault           = surface;
    colors.controlSecondary = colors.controlTertiary = elevated;
    colors.strokeDefault = colors.strokeCard = colors.strokeDivider = border;
    colors.strokeFocusOuter                                         = focus;
    colors.textPrimary                                              = foreground;
    colors.textSecondary                                            = secondary;
    colors.textAccentPrimary = colors.accentDefault = colors.accentSecondary = colors.accentTertiary = accent;
    colors.textOnAccent                                                                              = onAccent;
    colors.subtleSecondary                                                                           = elevated;
    registry.setColors(mode, colors);
    fluent::FluentElement::setTheme(mode);
#endif
    auto style{
        QStringLiteral(
            "QFrame#shellHeader, QFrame#workspaceNavigation, QFrame#playbackControls { background:%1; border:1px solid "
            "%2; }"
            "QFrame[toneferryCard=\"true\"] { background:%1; border:1px solid %2; border-radius:16px; }"
            "QTabWidget#localRoutes::pane { border:0; }"
            "QListWidget { background:%1; border:1px solid %2; border-radius:8px; }"
            "QListWidget::item { padding:5px 8px; }"
            "QLabel[toneferryHeroArtwork=\"true\"] { background:%3; border-radius:16px; }"
            "QFrame#settingsDivider { background:%2; }"
            "QFrame[toneferryThemeTile=\"true\"] { background:%3; border:2px solid %6; border-radius:10px; }"
            "QFrame[toneferryThemeTile=\"true\"]:hover { background:%1; }"
            "QFrame[toneferryThemeTile=\"true\"][toneferrySelected=\"true\"] { border-color:%4; }"
            "QFrame[toneferryThemeTile=\"true\"][toneferryFocused=\"true\"] { border-color:%5; }"
            "QListWidget#fullscreenLyrics { border:0; background:transparent; }"
            "QListWidget#fullscreenLyrics::item { padding:8px 12px; }"
            "QListWidget#fullscreenLyrics:focus { border:1px solid %5; }"
            "QFrame#playbackArtwork { background:%3; border:1px solid %2; border-radius:8px; }"
            "QFrame[toneferryStageEntry=\"true\"] { border:2px solid transparent; border-radius:8px; }"
            "QFrame[toneferryStageEntry=\"true\"][toneferryFocused=\"true\"] { border-color:%5; }"
            "QLabel#fullscreenArtwork { background:%3; border:1px solid %2; border-radius:16px; }"
            "QFrame#fullscreenQueuePanel { background:%3; border:1px solid %6; border-radius:12px; }"
            "QPushButton[toneferryRoute=\"true\"] { text-align:left; padding:8px 12px; border-radius:8px; border:1px "
            "solid transparent; }"
            "QPushButton[toneferryRoute=\"true\"]:checked { background:%3; border-left:3px solid %4; }"
            "QPushButton[toneferryRoute=\"true\"]:hover { background:%3; }"
            "QPushButton[toneferryRoute=\"true\"]:focus { border:2px solid %5; }")
            .arg(surface.name(), border.name(), elevated.name(), accent.name(), focus.name(), secondary.name())};
#ifndef TONE_FERRY_USE_FLUENT_QT
    style += QStringLiteral("QPushButton[toneferryAccent=\"true\"]:enabled { background:%1; color:%2; border:1px solid "
                            "%1; border-radius:8px; padding:7px 14px; }"
                            "QPushButton[toneferryAccent=\"true\"]:focus { border:2px solid %3; }")
                 .arg(accent.name(), onAccent.name(), focus.name());
#endif
    /* en: Style sheets paint native Qt controls with their own palette roles, including after a theme switch.
       zh_CN: 样式表用明确的调色板角色绘制原生 Qt 控件，切换主题后也保持可读。 */
    style +=
        QStringLiteral(
            "QWidget#localPlaybackWindow, QWidget#workspaceCanvas, QWidget#homeContent, QWidget#settingsContent { "
            "background:%1; }"
            "QLabel, QCheckBox, QRadioButton, QListWidget, QPushButton[toneferryRoute=\"true\"] { color:%2; }"
            "QLabel[toneferryMuted=\"true\"] { color:%3; }"
            "QPushButton[toneferryRoute=\"true\"]:checked { color:%4; }"
            "QComboBox { color:%2; background:%5; border:1px solid %6; border-radius:6px; padding:4px 22px 4px 8px; }"
            "QComboBox QAbstractItemView { color:%2; background:%5; selection-background-color:%4; selection-color:%7; "
            "}"
            "QComboBox:focus { border:1px solid %8; }"
            "QListWidget#fullscreenQueueList::item:selected { background:%4; color:%7; }"
            "QListWidget#fullscreenQueueList:focus { border-color:%8; }"
            "QComboBox:disabled, QCheckBox:disabled { color:%3; }")
            .arg(background.name(), foreground.name(), secondary.name(), accent.name(), surface.name(), border.name(),
                 onAccent.name(), focus.name());
    window.setStyleSheet(style);
    return palette;
}

class StageControls final : public QObject, private QAccessible::ActivationObserver
{
public:
    StageControls(QWidget& owner, QWidget& slot, QWidget& frame, QWidget& stage, QWidget& queue, QWidget& timing,
                  QCheckBox& reduceMotion)
        : QObject{&owner}, owner_{owner}, slot_{slot}, frame_{frame}, stage_{stage}, panels_{&queue, &timing},
          reduceMotion_{reduceMotion}
    {
        frame_.setObjectName(QStringLiteral("playbackControls"));
        frame_.setGraphicsEffect(effect_);
        effect_->setOpacity(1.0);
        effect_->setEnabled(false);
        idle_.setObjectName(QStringLiteral("fullscreenControlsIdle"));
        idle_.setInterval(3000);
        idle_.setSingleShot(true);
        idle_.setTimerType(Qt::PreciseTimer);
        /* en: Mouse tracking on the stage and shared controls delivers hover motion even without a button pressed.
           zh_CN: 让舞台和共享控制栏接收无按键的鼠标移动。 */
        for (auto* root : {&stage_, &frame_})
        {
            root->setMouseTracking(true);
            for (auto* child : root->findChildren<QWidget*>())
                child->setMouseTracking(true);
        }
        owner_.setMouseTracking(true);
        slot_.setMouseTracking(true);
        connect(&idle_, &QTimer::timeout, this, [this] { begin_fade(); });
        connect(&fade_, &QPropertyAnimation::finished, this, [this] {
            if (active_ && !pinned())
            {
                /* en: Keep the exact laid-out height while hidden, not just the frame's unconstrained size hint.
                   zh_CN: 隐藏后保持实际布局高度，而不是只保留控制栏未约束的建议尺寸。 */
                slot_.setFixedHeight(slot_.height());
                frame_.hide();
                effect_->setEnabled(false);
            }
            else
                reveal();
        });
        connect(&reduceMotion_, &QCheckBox::toggled, this, [this] { activity(); });
        connect(qApp, &QApplication::focusChanged, this, [this](QWidget* from, QWidget* to) {
            if (belongs(from) || belongs(to))
                activity();
        });
        QAccessible::installActivationObserver(this);
        qApp->installEventFilter(this);
    }

    ~StageControls() override
    {
        qApp->removeEventFilter(this);
        QAccessible::removeActivationObserver(this);
    }

    void set_active(bool active)
    {
        active_ = active;
        activity();
    }

    void keep_for_status(bool keep)
    {
        if (std::exchange(statusPinned_, keep) != keep)
            activity();
    }

private:
    void accessibilityActiveChanged(bool active) override
    {
        QMetaObject::invokeMethod(this, [this, active] {
            accessibilityActive_ = active;
            activity();
        });
    }

    bool belongs(const QWidget* child) const
    {
        for (auto* widget = child; widget; widget = widget->parentWidget())
            if (widget == &owner_)
                return true;
        return false;
    }

    bool pinned() const
    {
        const auto* focus{QApplication::focusWidget()};
        return statusPinned_ || reduceMotion_.isChecked() || accessibilityActive_ || QAccessible::isActive() ||
               frame_.style()->styleHint(QStyle::SH_Widget_Animation_Duration, nullptr, &frame_) == 0 ||
               focus == &frame_ || (focus && frame_.isAncestorOf(focus)) ||
               std::ranges::any_of(panels_, [](const QWidget* panel) { return panel->isVisible(); }) ||
               belongs(QApplication::activePopupWidget()) || belongs(QApplication::activeModalWidget());
    }

    bool eventFilter(QObject* target, QEvent* event) override
    {
        if (!active_)
            return false;
        auto* widget{qobject_cast<QWidget*>(target)};
        if (belongs(widget))
        {
            switch (event->type())
            {
            case QEvent::MouseMove:
            case QEvent::MouseButtonPress:
            case QEvent::Wheel:
            case QEvent::ShortcutOverride:
            case QEvent::KeyPress:
                activity();
                break;
            case QEvent::Show:
            case QEvent::Hide:
            case QEvent::StyleChange:
                if (widget == &frame_ && event->type() != QEvent::StyleChange)
                    break;
                if (widget == &owner_ || widget == &frame_ || std::ranges::contains(panels_, widget) ||
                    widget->isWindow())
                {
                    /* en: Popup state and effective visibility can settle after the event filter runs.
                       zh_CN: 弹窗状态或实际可见性可能在事件过滤器返回后才更新。 */
                    QMetaObject::invokeMethod(
                        this,
                        [this] {
                            if (active_)
                                activity();
                        },
                        Qt::QueuedConnection);
                }
                break;
            default:
                break;
            }
        }
        return false;
    }

    void reveal()
    {
        fade_.stop();
        effect_->setOpacity(1.0);
        effect_->setEnabled(false);
        if (frame_.isHidden())
        {
            slot_.setMinimumHeight(0);
            slot_.setMaximumHeight(QWIDGETSIZE_MAX);
            frame_.show();
        }
    }

    void activity()
    {
        idle_.stop();
        reveal();
        if (active_ && !pinned())
            idle_.start();
    }

    void begin_fade()
    {
        if (!active_ || pinned())
            return;
        effect_->setEnabled(true);
        fade_.setDuration(150);
        fade_.setStartValue(1.0);
        fade_.setEndValue(0.0);
        fade_.start();
    }

    QWidget&                owner_;
    QWidget&                slot_;
    QWidget&                frame_;
    QWidget&                stage_;
    std::array<QWidget*, 2> panels_;
    const QCheckBox&        reduceMotion_;
    QGraphicsOpacityEffect* effect_{new QGraphicsOpacityEffect{&frame_}};
    QPropertyAnimation      fade_{effect_, "opacity"};
    QTimer                  idle_{this};
    bool                    active_{};
    bool                    statusPinned_{};
    bool                    accessibilityActive_{};
};

class SeekSlider final : public QSlider
{
public:
    using QSlider::QSlider;

private:
    void mousePressEvent(QMouseEvent* event) override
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

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        QSlider::mouseReleaseEvent(event);
        if (event->buttons() == Qt::NoButton)
        {
            setSliderDown(false);
        }
    }
};

QString text(const char* message)
{
    return QCoreApplication::translate("LocalPlayback", message);
}

QString playback_time(std::uint32_t milliseconds)
{
    const auto seconds{milliseconds / 1000};
    return QStringLiteral("%1:%2").arg(seconds / 60).arg(seconds % 60, 2, 10, QLatin1Char{'0'});
}

bool needs_file_reselection(domain::ErrorCode code, std::string_view messageKey)
{
    /* en: An integrity failure in the signed package is not a change to the selected file.
     * zh_CN: 签名包的完整性错误不表示所选文件发生了变化。
     */
    return (code == domain::ErrorCode::IntegrityFailure && messageKey == "local_media.file_identity_changed") ||
           (code == domain::ErrorCode::NotFound && messageKey == "local_media.file_missing");
}

QString playback_error(domain::ErrorCode code, std::string_view messageKey = {}, bool canRestartSaved = false)
{
    if (messageKey == "player.restore_media_mismatch")
        return text("The saved position belongs to a different version. Play from start or choose a file.");
    if (canRestartSaved &&
        (messageKey == "local_media.snapshot_requires_bounded_file" || messageKey == "player.seek_unsupported" ||
         messageKey == "local_playback.saved_seek_unavailable" || messageKey.starts_with("audio.flac_seek_")))
        return text("The file cannot play from that position. Play from start or choose a file.");
    if (messageKey == "local_playback.saved_source_unavailable" || messageKey == "local_media.asset_not_active" ||
        messageKey == "local_media.asset_not_found")
        return text("The saved source is unavailable. Choose the file again.");
    if (messageKey.starts_with("queue.") || messageKey.starts_with("database."))
        return text("The file could not be saved as the current item. Try opening it again.");
    if (needs_file_reselection(code, messageKey))
    {
        return code == domain::ErrorCode::IntegrityFailure
                   ? text("The selected file has changed. Choose it again to play this version.")
                   : text("The selected file was not found. Choose another file or select it in its new location.");
    }
    switch (code)
    {
    case domain::ErrorCode::AudioDeviceUnavailable:
        return text("Audio output is unavailable. Check the output device and restart ToneFerry.");
    case domain::ErrorCode::Cancelled:
        return text("Playback cancelled.");
    case domain::ErrorCode::DeadlineExceeded:
        return text("Playback timed out. Try opening the file again.");
    default:
        return text("The file could not be played. Choose a readable, supported FLAC file.");
    }
}

} /* namespace */

class LocalPlayback::Impl final : public QWidget
{
public:
    Impl(arch::LocalPlaybackSession& session, LocalPlaybackVM& playback, std::filesystem::path sample)
        : session_{session}, playback_{playback}, sample_{std::move(sample)}
    {
        setObjectName(QStringLiteral("localPlaybackWindow"));
        setWindowTitle(QCoreApplication::applicationName());
        if (const auto* screen{QApplication::primaryScreen()})
            resize(QSize{1120, 760}.boundedTo(screen->availableGeometry().size() - QSize{24, 48}));
        else
            resize(960, 680);
        auto* shell{new QVBoxLayout{this}};
        shell->setContentsMargins(0, 0, 0, 0);
        shell->setSpacing(0);
        pages_.setObjectName(QStringLiteral("localRoutes"));
        pages_.addTab(&homePage_, text("Home"));
        pages_.addTab(&queueSection_, text("Queue"));
        pages_.addTab(&libraryPage_, text("Favorites"));
        pages_.addTab(&settingsPage_, text("Settings"));
        pages_.setTabVisible(pages_.indexOf(&queueSection_), false);
        pages_.setTabVisible(pages_.indexOf(&libraryPage_), false);
        pages_.tabBar()->hide();
        setup_workspace(*shell);
        auto* pageLayout{new QVBoxLayout{&homePage_}};
        pageLayout->setContentsMargins(0, 0, 0, 0);
        auto* scroll{new QScrollArea{&homePage_}};
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        auto* homeContent{new QWidget{scroll}};
        homeContent->setObjectName(QStringLiteral("homeContent"));
        scroll->setWidget(homeContent);
        pageLayout->addWidget(scroll);
        auto* home{new QVBoxLayout{homeContent}};
        home->setContentsMargins(28, 22, 28, 22);
        home->setSpacing(16);
        home->addWidget(section_title(text("Home"), homeContent, 1.85));
        auto* hero{card(homeContent)};
        auto* heroRow{new QHBoxLayout{hero}};
        heroRow->setContentsMargins(24, 22, 24, 22);
        auto* intro{new QVBoxLayout{}};
        intro->setSpacing(10);
        heroRow->addLayout(intro, 1);
        heroKicker_.setProperty("toneferryMuted", true);
        heroTitle_.setProperty("toneferryHeadingScale", 2.15);
        heroTitle_.setWordWrap(true);
        heroDetail_.setWordWrap(true);
        heroDetail_.setProperty("toneferryMuted", true);
        for (auto* label : {&heroKicker_, &heroTitle_, &heroDetail_})
        {
            label->setTextFormat(Qt::PlainText);
            intro->addWidget(label);
        }
        auto* heroActions{new QHBoxLayout{}};
        heroActions->addWidget(&homeAction_);
        heroActions->addWidget(&playSample_);
        heroActions->addWidget(&open_);
        heroActions->addStretch(1);
        intro->addLayout(heroActions);
        accent_button(homeAction_);
        accent_button(playSample_);
        auto* heroArtwork{new QLabel{hero}};
        heroArtwork->setPixmap(QPixmap{QStringLiteral(":/toneferry/assets/branding/toneferry-icon-preview.png")}.scaled(
            96, 96, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        heroArtwork->setAlignment(Qt::AlignCenter);
        heroArtwork->setProperty("toneferryHeroArtwork", true);
        heroArtwork->setFixedSize(144, 144);
        heroRow->addWidget(heroArtwork);
        home->addWidget(hero);
        homeAction_.setObjectName(QStringLiteral("homePrimaryAction"));
        homeAction_.hide();
        connect(&homeAction_, &QPushButton::clicked, this, [this] {
            if (homeMode_ == HomeAction::ContinueSaved)
            {
                if (playback_.state().snapshot_.positionMs_)
                    begin_restored(true);
                else
                    begin_restored(false);
            }
            else if (homeMode_ == HomeAction::OpenQueue)
                open_queue_page();
            else if (homeMode_ == HomeAction::RepairSource && !toggle_.isEnabled())
                show_status(text("Repair the installed signed local provider package and restart ToneFerry."));
            else
                toggle_.click();
        });
        homeRecentLabel_.setProperty("toneferryHeadingScale", 1.3);
        homeRecent_.setObjectName(QStringLiteral("homeRecentPlays"));
        homeRecent_.setAccessibleName(text("Recent plays"));
        homeRecent_.setMaximumHeight(160);
        home->addWidget(&homeRecentLabel_);
        home->addWidget(&homeRecent_);
        homeRecentLabel_.hide();
        homeRecent_.hide();
        home->addWidget(section_title(text("Sources"), homeContent));
        auto* sourceCard{card(homeContent)};
        auto* sourceRow{new QHBoxLayout{sourceCard}};
        sourceRow->setContentsMargins(16, 12, 16, 12);
        auto* sourceCopy{new QVBoxLayout{}};
        sourceCopy->addWidget(section_title(text("Local files"), sourceCard, 1.05));
        sourceState_.setProperty("toneferryMuted", true);
        sourceState_.setWordWrap(true);
        sourceCopy->addWidget(&sourceState_);
        sourceRow->addLayout(sourceCopy, 1);
        sourceRow->addWidget(&toggle_);
        home->addWidget(sourceCard);
        toggle_.setObjectName(QStringLiteral("toggleLocalProvider"));
        toggle_.setEnabled(false);
        connect(&toggle_, &QPushButton::clicked, this, [this] {
            const bool enable{!retryDisable_ &&
                              session_.plugins().local_source_state() != app::PluginViewState::Enabled};
            if (!session_.plugins().set_local_source_enabled(enable))
            {
                show_status(text("The local source could not change state. Try again."));
                return;
            }
            sourceRequest_ = enable;
            set_enabled(false);
            toggle_.setEnabled(false);
            refresh_settings_source();
            picker_.reject();
            pause_.setEnabled(false);
            stop_.setEnabled(false);
            progress_.setEnabled(false);
            show_status(enable ? text("Verifying and enabling the local source…")
                               : text("Disabling the local source…"));
            pump_.start(10);
        });
        fontScaleLabel_.setBuddy(&fontScale_);
        fontScale_.setObjectName(QStringLiteral("fontScale"));
        fontScale_.setAccessibleName(text("Font size"));
        fontScale_.setFocusPolicy(Qt::StrongFocus);
        for (int percent{100}; percent <= 200; percent += 25)
        {
            fontScale_.addItem(text("%1%").arg(percent), percent);
        }
        auto* appearance{new QHBoxLayout{}};
        appearance->addWidget(&fontScaleLabel_);
        appearance->addWidget(&fontScale_);
        appearance->addStretch(1);
        appearance->addWidget(&libraryButton_);
        home->addLayout(appearance);
        home->addWidget(&fontScaleStatus_);
        fontScaleStatus_.setObjectName(QStringLiteral("fontScaleStatus"));
        fontScaleStatus_.setWordWrap(true);
        fontScaleStatus_.setFocusPolicy(Qt::ClickFocus);
        fontScaleStatus_.hide();
        connect(&fontScale_, &QComboBox::activated, this,
                [this](int index) { save_font_scale(fontScale_.itemData(index).toInt()); });
        setup_settings();
        connect(&fontPump_, &QTimer::timeout, this, [this] {
            /* en: Deliver settings completions while idle without running the transport's UI transitions.
             * zh_CN: 空闲时也交付设置回调，但不触发播放控件的状态转换。
             */
            if (!pump_.isActive())
            {
                static_cast<void>(poll_snapshot());
            }
        });
        setup_library();
        setup_queue();
        home->addStretch();
        auto* playerSlot{new QWidget{this}};
        auto* playerLayout{new QVBoxLayout{playerSlot}};
        playerLayout->setContentsMargins(0, 0, 0, 0);
        auto* player{new QFrame{playerSlot}};
        playerLayout->addWidget(player);
        player->setFrameShape(QFrame::StyledPanel);
        playerColumns_ = new QBoxLayout{QBoxLayout::LeftToRight, player};
        playerColumns_->setContentsMargins(16, 10, 16, 10);
        playerColumns_->setSpacing(kPlayerColumnGap);
        const auto group{[this, player] {
            auto* widget{new QWidget{player}};
            /* en: The outer window may shrink before the groups reflow; don't publish a three-column minimum.
               zh_CN: 分组重排前允许外层窗口缩窄，不把三列宽度作为窗口最小宽度。 */
            widget->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
            playerColumns_->addWidget(widget);
            return widget;
        }};
        auto*      summary{new QHBoxLayout{group()}};
        auto*      center{new QVBoxLayout{group()}};
        playerOptions_ = new QBoxLayout{QBoxLayout::TopToBottom, group()};
        for (auto* layout : std::array<QBoxLayout*, 3>{summary, center, playerOptions_})
            layout->setContentsMargins(0, 0, 0, 0);
        const auto entryFrame{[this, player](ShellButton& entry) {
            auto* frame{new QFrame{player}};
            frame->setProperty("toneferryStageEntry", true);
            auto* layout{new QVBoxLayout{frame}};
            layout->setContentsMargins(2, 2, 2, 2);
            layout->addWidget(&entry);
            entry.setAutoDefault(false);
            entry.setFocusPolicy(Qt::StrongFocus);
            entry.setCursor(Qt::PointingHandCursor);
#ifdef TONE_FERRY_USE_FLUENT_QT
            entry.setFluentStyle(ShellButton::Subtle);
            entry.setFocusVisual(false);
#else
            entry.setFlat(true);
#endif
            entry.installEventFilter(this);
            connect(&entry, &QPushButton::clicked, this, [this, opener = &entry] { show_fullscreen(true, opener); });
            return frame;
        }};
        auto* artworkEntryFrame{entryFrame(artworkEntry_)};
        artworkEntry_.setObjectName(QStringLiteral("openFullscreenFromArtwork"));
        artworkEntry_.setAccessibleName(text("Open full-screen playback from artwork"));
        artworkEntry_.setFixedSize(40, 40);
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
        auto* note{
            new QLabel{text("♪"), artwork}
        };
        note->setAlignment(Qt::AlignCenter);
        note->setProperty("toneferryHeadingScale", 1.4);
        artLayout->addWidget(note);
        summary->addWidget(artworkEntryFrame, 0, Qt::AlignVCenter);
        auto* trackInfo{new QVBoxLayout{}};
        trackInfo->setSpacing(2);
        summary->addLayout(trackInfo, 1);
        title_.setProperty("toneferryHeadingScale", 1.08);
        title_.setMinimumWidth(130);
        status_.setMinimumWidth(130);
        status_.setProperty("toneferryMuted", true);
        title_.setObjectName(QStringLiteral("playbackTitle"));
        status_.setObjectName(QStringLiteral("playbackStatus"));
        auto* titleEntryFrame{entryFrame(titleEntry_)};
        titleEntry_.setObjectName(QStringLiteral("openFullscreenFromTitle"));
        QSizePolicy titleEntryPolicy{QSizePolicy::Preferred, QSizePolicy::Preferred};
        titleEntryPolicy.setHeightForWidth(true);
        titleEntry_.setSizePolicy(titleEntryPolicy);
        title_.setAttribute(Qt::WA_TransparentForMouseEvents);
        auto* titleLayout{new QVBoxLayout{&titleEntry_}};
        titleLayout->setContentsMargins(2, 0, 2, 0);
        titleLayout->addWidget(&title_);
        trackInfo->addWidget(titleEntryFrame);
        trackInfo->addWidget(&status_);
        update_title_entry_name();
        for (auto* label : {&title_, &status_})
        {
            label->setTextFormat(Qt::PlainText);
            label->setWordWrap(true);
            label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        }
        auto* seekRow{new QHBoxLayout{}};
        seekRow->addWidget(&time_);
        seekRow->addWidget(&progress_, 1);
        connect(&progress_, &QSlider::sliderMoved, this, [this](int value) {
            previewMoved_ = true;
            show_time(value);
        });
        progress_.setObjectName(QStringLiteral("playbackProgress"));
        progress_.setAccessibleName(text("Playback position in milliseconds"));
        progress_.setSingleStep(5000);
        progress_.setPageStep(10000);
        progress_.setEnabled(false);
        const auto seek = [this](int value, std::optional<domain::QueueItemId> item) {
            if (playback_.seek(static_cast<std::uint32_t>(value), item))
            {
                pause_.setEnabled(false);
                show_status(text("Seeking…"));
            }
        };
        /* en: Commit a drag on release even if it returned to its start. Non-drag changes (e.g. keys) seek directly.
         * zh_CN: 拖回起点也在释放时定位；键盘等非拖动改值直接定位。
         */
        connect(&progress_, &QSlider::sliderPressed, this,
                [this] { dragItem_ = playback_.state().snapshot_.queue_.playbackItem_; });
        connect(&progress_, &QSlider::sliderReleased, this, [this, seek] {
            if (std::exchange(previewMoved_, false) && progress_.isEnabled())
            {
                seek(progress_.sliderPosition(), dragItem_);
            }
        });
        connect(&progress_, &QSlider::valueChanged, this, [this, seek](int value) {
            if (!progress_.isSliderDown() && progress_.isEnabled())
            {
                seek(value, playback_.state().snapshot_.queue_.playbackItem_);
            }
        });
        trackInfo->addWidget(&resumeSaved_);
        resumeSaved_.setObjectName(QStringLiteral("resumeSavedPlayback"));
        resumeSaved_.hide();
        auto* transport{new QHBoxLayout{}};
        transport->addWidget(&previous_);
        transport->addWidget(&pause_);
        transport->addWidget(&next_);
        transport->addWidget(&stop_);
        center->addLayout(transport);
        center->addLayout(seekRow);
        accent_button(pause_);
        auto* optionsRow{new QHBoxLayout{&optionsBar_}};
        optionsRow->setContentsMargins(0, 0, 0, 0);
        repeat_.addItems({text("Repeat off"), text("Repeat all"), text("Repeat one")});
        repeat_.setAccessibleName(text("Repeat mode"));
        repeat_.setObjectName(QStringLiteral("playbackRepeat"));
        shuffle_.setObjectName(QStringLiteral("playbackShuffle"));
        volume_.setAccessibleName(text("Volume percent"));
        volume_.setObjectName(QStringLiteral("playbackVolume"));
        volume_.setRange(0, 100);
        volume_.setTracking(false);
        muted_.setObjectName(QStringLiteral("playbackMuted"));
        optionsRow->addWidget(&shuffle_);
        optionsRow->addWidget(&repeat_);
        optionsRow->addWidget(&volume_, 1);
        optionsRow->addWidget(&muted_);
        playerOptions_->addWidget(&optionsBar_);
        optionsBar_.hide();
        connect(&repeat_, &QComboBox::activated, this,
                [this](int index) { change_options({.repeat_ = static_cast<domain::RepeatMode>(index)}); });
        connect(&shuffle_, &QCheckBox::clicked, this, [this](bool checked) { change_options({.shuffle_ = checked}); });
        connect(&muted_, &QCheckBox::clicked, this, [this](bool checked) { change_options({.muted_ = checked}); });
        connect(&volume_, &QSlider::valueChanged, this,
                [this](int value) { change_options({.volume_ = static_cast<float>(value) / 100.0F}); });
        previous_.setObjectName(QStringLiteral("previousPlayback"));
        next_.setObjectName(QStringLiteral("nextPlayback"));
        connect(&previous_, &QPushButton::clicked, this, [this] { submit_queue(playback_.previous()); });
        connect(&next_, &QPushButton::clicked, this, [this] { submit_queue(playback_.next()); });
        pause_.setObjectName(QStringLiteral("pausePlayback"));
        pause_.setEnabled(false);
        playerActions_ = new QHBoxLayout{};
        playerActions_->addStretch(1);
        playerActions_->addWidget(&openDevices_);
        playerActions_->addWidget(&openQueue_);
        playerOptions_->addLayout(playerActions_);
        setup_fullscreen(*shell, *playerActions_);
        shell->addWidget(playerSlot);
        shell->addWidget(&queueStatus_);
        stop_.setObjectName(QStringLiteral("stopPlayback"));
        stop_.setEnabled(false);
        open_.setObjectName(QStringLiteral("openLocalFile"));
        playSample_.setObjectName(QStringLiteral("playSample"));
        picker_.setWindowModality(Qt::WindowModal);
        picker_.setFileMode(QFileDialog::ExistingFiles);
        picker_.setNameFilter(text("FLAC with optional LRC lyrics (*.flac *.FLAC *.lrc)"));
        connect(&open_, &QPushButton::clicked, this, [this] {
            queueInsertion_.reset();
            picker_.open();
        });
        connect(&picker_, &QFileDialog::rejected, this, [this] {
            reselectTrack_.reset();
            queueInsertion_.reset();
        });
        connect(&openShortcut_, &QShortcut::activated, &open_, &QPushButton::click);
        connect(&picker_, &QFileDialog::filesSelected, this, [this](const QStringList& paths) {
            const auto favorite{std::exchange(reselectTrack_, std::nullopt)};
            const auto insertion{std::exchange(queueInsertion_, std::nullopt)};
            if (paths.isEmpty())
                return;
            QString                              audio;
            std::optional<std::filesystem::path> lyrics;
            for (const auto& path : paths)
            {
                const auto extension{QFileInfo{path}.suffix()};
                if (extension.compare(QStringLiteral("flac"), Qt::CaseInsensitive) == 0 && audio.isEmpty())
                    audio = path;
                else if (extension == QStringLiteral("lrc") && !lyrics)
                    lyrics.emplace(QFile::encodeName(path).constData());
                else
                {
                    show_status(text("Select one FLAC file and, optionally, its matching .lrc file."));
                    return;
                }
            }
            if (audio.isEmpty())
            {
                show_status(text("Select one FLAC file and, optionally, its matching .lrc file."));
                return;
            }
            const auto file{std::filesystem::path{QFile::encodeName(audio).constData()}};
            if (lyrics)
            {
                auto expected{file};
                expected.replace_extension(".lrc");
                if (*lyrics != expected)
                {
                    show_status(text("The .lrc file must share the FLAC file's name and folder."));
                    return;
                }
            }
            const auto name{QFileInfo{audio}.fileName()};
            if (favorite)
                submit_queue(session_.reselect_favorite(*favorite, file, std::move(lyrics)));
            else if (insertion)
                submit_queue(session_.queue_file(file, name.toUtf8().toStdString(), *insertion, std::move(lyrics)));
            else
                begin(file, name, open_, std::move(lyrics));
        });
        connect(&playSample_, &QPushButton::clicked, this,
                [this] { begin(sample_, text("Bundled sample"), playSample_); });
        connect(&resumeSaved_, &QPushButton::clicked, this, [this] { begin_restored(true); });
        connect(&pause_, &QPushButton::clicked, this, [this] {
            if (playback_.state().primary_ == PlaybackAction::PlayFromStart)
            {
                begin_restored(false);
                return;
            }
            if (playback_.state().primary_ == PlaybackAction::PlayQueue)
            {
                submit_queue(playback_.activate());
                return;
            }
            const bool continuing{playback_.state().primary_ == PlaybackAction::Continue};
            const auto result{playback_.activate()};
            if (result)
            {
                pause_.setEnabled(false);
                pump_.start(10);
                show_status(continuing ? text("Resuming…") : text("Pausing…"));
            }
            else
                show_status(playback_error(result.error().code_, result.error().messageKey_));
        });
        connect(&stop_, &QPushButton::clicked, this, [this] {
            if (const auto stopped{playback_.stop()}; stopped)
            {
                const auto* focus{focusWidget()};
                if (focus == &stop_ || focus == &pause_ || focus == &open_ || focus == &playSample_ ||
                    focus == &progress_)
                {
                    park_focus();
                }
                stop_.setEnabled(false);
                pause_.setEnabled(false);
                set_enabled(false);
                pump_.start(10);
                show_status(text("Stopping playback…"));
            }
        });
        connect(&pump_, &QTimer::timeout, this, [this] {
            const auto  previousPhase{playback_.state().snapshot_.state_};
            const auto  previousAction{playback_.state().primary_};
            const auto& snapshot{poll_snapshot()};
            const bool  changed{previousPhase != snapshot.state_ || previousAction != playback_.state().primary_};
            if (sourceRequest_.has_value())
            {
                using enum app::PluginViewState;
                const auto source{session_.plugins().local_source_state()};
                if (source == Disabling || source == Enabling)
                    return;
                retryDisable_ = source == Unavailable && !*sourceRequest_;
                sourceRequest_.reset();
                /* en: A source transition can settle before the independent database edit; keep delivering its receipt.
                 * zh_CN: 音源切换可能早于独立的数据库编辑完成；须继续轮询以交付编辑回执。 */
                if (!snapshot.queue_.pending_ && playback_.state().lyrics_.phase_ != LyricsPhase::Loading &&
                    !playback_.lyrics_offset_pending())
                    pump_.stop();
                set_playback_title();
                progress_.setValue(0);
                time_.clear();
                toggle_.setText(retryDisable_       ? text("Retry disable")
                                : source == Enabled ? text("Disable local source")
                                                    : text("Enable local source"));
                toggle_.setEnabled(true);
                refresh_settings_source();
                if (toggle_.isVisible())
                    toggle_.setFocus();
                const bool outputClosed{snapshot.state_ == arch::LocalPlaybackState::OutputClosed};
                set_enabled(source == Enabled && !outputClosed);
                QString message;
                if (retryDisable_)
                {
                    message = text("Disabling the local source failed. Retry disabling it.");
                }
                else if (source == Disabled)
                {
                    message = outputClosed ? text("Local source disabled.")
                                           : text("Local source disabled. Enable it to read files you choose or play "
                                                  "the bundled sample.");
                }
                else if (source != Enabled)
                {
                    message = text("Local source unavailable. Check the signed provider package, then enable it to "
                                   "read selected files.");
                }
                else if (!outputClosed)
                {
                    message = sample_.empty() ? text("Local source enabled. Open a FLAC file.")
                                              : text("Local source enabled. Choose a file or play the bundled sample.");
                }
                if (outputClosed)
                {
                    if (!message.isEmpty())
                    {
                        message += QLatin1Char{' '};
                    }
                    message += playback_error(domain::ErrorCode::AudioDeviceUnavailable);
                }
                if (playback_.state().primary_ == PlaybackAction::PlayFromStart && source == Enabled &&
                    snapshot.state_ == arch::LocalPlaybackState::Paused)
                    show_restored(snapshot.positionMs_);
                else
                {
                    show_primary();
                    show_status(message);
                }
                return;
            }
            const auto* focusBeforeUpdate{focusWidget()};
            if (snapshot.state_ == arch::LocalPlaybackState::Idle)
            {
                progress_.setEnabled(false);
                show_primary();
                stop_.setEnabled(false);
                if (!snapshot.queue_.pending_ && playback_.state().lyrics_.phase_ != LyricsPhase::Loading &&
                    !playback_.lyrics_offset_pending())
                    pump_.stop();
                return;
            }
            if (snapshot.state_ == arch::LocalPlaybackState::Paused)
                stop_.setEnabled(snapshot.queue_.canStop_);
            show_primary();
            const bool canSeek{playback_.state().canSeek_};
            /* en: Change availability on poll, outside input handlers, so Qt can finish the gesture before focus moves.
             * zh_CN: 在轮询中而非输入回调内改变可用状态，让 Qt 在焦点移动前完成手势处理。
             */
            if (!canSeek && focusBeforeUpdate == &progress_)
            {
                park_focus();
            }
            progress_.setEnabled(canSeek);
            if (canSeek && focusWidget() == &status_)
            {
                progress_.setFocus();
            }
            if (canSeek && !progress_.isSliderDown())
            {
                const QSignalBlocker blocker{progress_};
                progress_.setRange(0, static_cast<int>(std::min<std::uint32_t>(snapshot.durationMs_,
                                                                               std::numeric_limits<int>::max())));
                progress_.setValue(
                    static_cast<int>(std::min<std::uint32_t>(snapshot.positionMs_, progress_.maximum())));
                show_time(progress_.value());
            }
            /* en: Resume can return to preparation before PCM is accepted; offer Pause without announcing Playing.
             * zh_CN: 继续后可能仍在等待首帧；此时恢复暂停按钮，不提前报告正在播放。
             */
            const bool playing{snapshot.state_ == arch::LocalPlaybackState::Playing};
            if (playing || (snapshot.state_ == arch::LocalPlaybackState::Opening &&
                            playback_.state().primary_ == PlaybackAction::Pause))
            {
                stop_.setEnabled(true);
                /* en: A replacement can reach Playing between polls without an observed Opening phase.
                 * zh_CN: 换曲可能在两次轮询之间已起播，未必能观察到 Opening 阶段。 */
                if (changed || (playing && status_.text() == text("Opening audio…")))
                    show_status(playing ? text("Playing") : text("Opening audio…"));
            }
            else if (snapshot.state_ == arch::LocalPlaybackState::Paused &&
                     playback_.state().primary_ == PlaybackAction::Continue)
            {
                if (changed)
                    show_status(text("Paused"));
            }
            else if (snapshot.state_ == arch::LocalPlaybackState::Finished ||
                     snapshot.state_ == arch::LocalPlaybackState::Failed ||
                     snapshot.state_ == arch::LocalPlaybackState::Stopped ||
                     snapshot.state_ == arch::LocalPlaybackState::OutputClosed)
            {
                if (snapshot.state_ == arch::LocalPlaybackState::Finished && !time_.text().isEmpty())
                {
                    const QSignalBlocker blocker{progress_};
                    progress_.setValue(progress_.maximum());
                    show_time(progress_.maximum());
                }
                if (!snapshot.queue_.pending_ && playback_.state().lyrics_.phase_ != LyricsPhase::Loading &&
                    !playback_.lyrics_offset_pending())
                    pump_.stop();
                stop_.setEnabled(false);
                const bool canOpen{snapshot.state_ != arch::LocalPlaybackState::OutputClosed &&
                                   session_.plugins().local_source_state() == app::PluginViewState::Enabled};
                const bool retryFromStart{playback_.state().primary_ == PlaybackAction::PlayFromStart};
                /* en: Preserve a usable keyboard target; only restore the launch button if focus was lost.
                 * zh_CN: 保留仍可操作的键盘焦点；仅在原焦点失效时恢复到启动按钮。
                 */
                const bool restoreFocus{!focusBeforeUpdate || !focusBeforeUpdate->isEnabled() ||
                                        focusBeforeUpdate == &status_};
                set_enabled(canOpen);
                if (canOpen && restoreFocus)
                {
                    const bool reselect{snapshot.error_ &&
                                        needs_file_reselection(*snapshot.error_, snapshot.messageKey_)};
                    (reselect || !returnFocus_ ? &open_ : retryFromStart ? &pause_ : returnFocus_)->setFocus();
                }
                show_status(snapshot.error_ ? playback_error(*snapshot.error_, snapshot.messageKey_, retryFromStart)
                            : snapshot.state_ == arch::LocalPlaybackState::Stopped ? text("Playback stopped.")
                                                                                   : text("Playback finished."));
            }
        });
        connect(&pages_, &QTabWidget::currentChanged, this, [this] {
            refresh_navigation();
            load_page();
        });
        refresh_navigation();
        update_theme();
        update_heading_fonts();
        arrange_player_columns();
        stageControls_ = std::make_unique<StageControls>(*this, *playerSlot, *player, fullscreen_, stageQueue_,
                                                         lyricsSettingsPanel_, reduceStageMotion_);
    }

    ~Impl() override
    {
        /* en: Removing member pages emits currentChanged before QObject disconnects the window receiver.
         * zh_CN: 成员页面销毁时会发出 currentChanged，此时 QObject 尚未断开窗口接收者。 */
        disconnect(&pages_, nullptr, this, nullptr);
        disconnect(&favorites_, nullptr, this, nullptr);
        disconnect(&queueList_, nullptr, this, nullptr);
        disconnect(&stageQueueList_, nullptr, this, nullptr);
        artworkEntry_.removeEventFilter(this);
        titleEntry_.removeEventFilter(this);
        stageBody_.removeEventFilter(this);
        stageTrackTitle_.removeEventFilter(this);
        settingsViewport_->removeEventFilter(this);
        for (auto* button : themeChoices_->buttons())
            button->removeEventFilter(this);
        lyricsList_.removeEventFilter(this);
        lyricsList_.viewport()->removeEventFilter(this);
        disconnect(lyricsList_.verticalScrollBar(), nullptr, this, nullptr);
    }

    app::Status start()
    {
        app::Status started;
        try
        {
            started = session_.start();
        }
        catch (...)
        {
            started = std::unexpected(domain::ServiceError{
                .code_ = domain::ErrorCode::Internal, .messageKey_ = "desktop.start_failed", .safeDetails_ = {}});
        }
        deviceStartupFailed_ = !started && (started.error().code_ == domain::ErrorCode::AudioDeviceUnavailable ||
                                            started.error().messageKey_.starts_with("audio."));
        startupSucceeded_    = started.has_value();
        set_enabled(started.has_value());
        toggle_.setEnabled(started.has_value());
        toggle_.setVisible(started.has_value());
        const auto percent{session_.font_scale()};
        const bool canEditScale{started && percent};
        fontScaleLabel_.setVisible(canEditScale);
        fontScale_.setVisible(canEditScale);
        fontScale_.setEnabled(canEditScale);
        settingsFontScale_.setEnabled(canEditScale);
        if (const auto appearance{session_.appearance()})
            apply_appearance(*appearance);
        libraryButton_.setVisible(canEditScale);
        pages_.setTabVisible(pages_.indexOf(&libraryPage_), canEditScale);
        refresh_navigation();
        if (percent)
        {
            apply_font_scale(*percent);
        }
        if (!started)
        {
            status_.setText(
                (started.error().code_ == domain::ErrorCode::AudioDeviceUnavailable ||
                 started.error().messageKey_.starts_with("audio."))
                    ? playback_error(domain::ErrorCode::AudioDeviceUnavailable)
                : started.error().messageKey_.starts_with("database.") ||
                        started.error().messageKey_.starts_with("settings.")
                    ? text("Local settings could not be opened. Check the data directory and restart ToneFerry.")
                : started.error().code_ == domain::ErrorCode::Internal
                    ? text("Local playback could not start. Restart ToneFerry.")
                    : text("The signed local source is unavailable. Check the installed provider package."));
        }
        else
        {
            const auto& snapshot{poll_snapshot(true)};
            if (snapshot.state_ == arch::LocalPlaybackState::Paused)
            {
                show_restored(snapshot.positionMs_);
                stop_.setEnabled(snapshot.queue_.canStop_);
            }
            else
            {
                show_primary();
                if (sample_.empty())
                    status_.setText(text("The bundled sample is unavailable. You can still open a FLAC file."));
            }
        }
        if (started && canEditScale)
            load_page();
        if (!started && started.error().code_ != domain::ErrorCode::AudioDeviceUnavailable &&
            !started.error().messageKey_.starts_with("audio.") &&
            !started.error().messageKey_.starts_with("database.") &&
            !started.error().messageKey_.starts_with("settings."))
            render_home(HomeAction::RepairSource);
        refresh_settings_source();
        refresh_device_settings();
        if (!startupSucceeded_)
            diagnosticStorage_.setText(text("Local storage: Check unavailable in this session"));
        refresh_diagnostics();
        show();
        return started;
    }

    app::Status shutdown()
    {
        closing_ = true;
        fontPump_.stop();
        libraryPump_.stop();
        diagnosticsPump_.stop();
        checkStorage_.setEnabled(false);
        copyDiagnostics_.setEnabled(false);
        followLyrics_.stop();
        stageControls_->set_active(false);
        ++pageRequest_;
        fontScale_.setEnabled(false);
        settingsFontScale_.setEnabled(false);
        toggle_.setEnabled(false);
        refresh_settings_source();
        progress_.setEnabled(false);
        pump_.stop();
        pause_.setEnabled(false);
        stop_.setEnabled(false);
        set_enabled(false);
        picker_.reject();
        return session_.shutdown();
    }

private:
    static QFrame* card(QWidget* parent)
    {
        auto* frame{new QFrame{parent}};
        frame->setProperty("toneferryCard", true);
        return frame;
    }

    static QLabel* section_title(const QString& title, QWidget* parent, double scale = 1.3)
    {
        auto* label{
            new QLabel{title, parent}
        };
        label->setProperty("toneferryHeadingScale", scale);
        return label;
    }

    void update_heading_fonts()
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

    void setup_workspace(QVBoxLayout& shell)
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

    static constexpr int kPlayerColumnGap{16};
    static constexpr int kPlayerRowGap{6};

    void arrange_player_columns()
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

    void resizeEvent(QResizeEvent* event) override
    {
        QWidget::resizeEvent(event);
        arrange_player_columns();
    }

    void refresh_navigation()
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

    void setup_settings()
    {
        settingsPage_.setObjectName(QStringLiteral("localSettingsPage"));
        auto* outer{new QVBoxLayout{&settingsPage_}};
        outer->setContentsMargins(0, 0, 0, 0);
        auto* scroll{new QScrollArea{&settingsPage_}};
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        outer->addWidget(scroll);
        auto* content{new QWidget{scroll}};
        content->setObjectName(QStringLiteral("settingsContent"));
        scroll->setWidget(content);
        settingsViewport_ = scroll->viewport();
        auto* layout{new QVBoxLayout{content}};
        layout->setContentsMargins(28, 22, 28, 22);
        layout->setSpacing(16);
        layout->addWidget(section_title(text("Settings"), content, 1.85));
        auto* columns{new QHBoxLayout{}};
        columns->setSpacing(14);
        layout->addLayout(columns);
        auto* categories{card(content)};
        auto* categoryList{new QVBoxLayout{categories}};
        categoryList->setContentsMargins(8, 8, 8, 8);
        categoryList->setSpacing(4);
        const std::array buttons{&appearanceCategory_, &sourcesCategory_, &devicesCategory_, &diagnosticsCategory_};
        for (std::size_t index{}; index < buttons.size(); ++index)
        {
            auto* button{buttons[index]};
            button->setProperty("toneferryRoute", true);
            button->setCheckable(true);
            categoryList->addWidget(button);
            connect(button, &QPushButton::clicked, this,
                    [this, index] { show_settings_category(static_cast<int>(index)); });
        }
        columns->addWidget(categories, 0, Qt::AlignTop);
        columns->addWidget(&settingsCategories_, 1);
        layout->addStretch(1);

        auto* appearance{new QWidget{&settingsCategories_}};
        auto* appearanceLayout{new QVBoxLayout{appearance}};
        appearanceLayout->setContentsMargins(0, 0, 0, 0);
        appearanceLayout->setSpacing(14);
        auto* themeCard{card(appearance)};
        auto* themeCardLayout{new QVBoxLayout{themeCard}};
        themeCardLayout->setContentsMargins(16, 14, 16, 14);
        themeCardLayout->addWidget(section_title(text("Theme"), themeCard));
        themeTiles_ = new QGridLayout{};
        themeTiles_->setSpacing(8);
        themeChoices_ = new QButtonGroup{themeCard};
        for (int index{}; index < theme_.count(); ++index)
        {
            auto* tile{new QFrame{themeCard}};
            tile->setProperty("toneferryThemeTile", true);
            auto* tileLayout{new QHBoxLayout{tile}};
            tileLayout->setContentsMargins(2, 2, 2, 2);
            auto* choice{
                new ThemeChoice{theme_.itemText(index), tile}
            };
            choice->setMinimumHeight(48);
#ifndef TONE_FERRY_USE_FLUENT_QT
            choice->setStyleSheet(QStringLiteral("QRadioButton { padding: 0 10px; spacing: 8px; }"));
#endif
            tileLayout->addWidget(choice);
            themeChoices_->addButton(choice, index);
            themeTiles_->addWidget(tile, index / 2, index % 2);
            choice->installEventFilter(this);
            connect(choice, &QRadioButton::toggled, tile,
                    [tile](bool checked) { set_frame_state(*tile, "toneferrySelected", checked); });
            if (index == theme_.currentIndex())
                choice->setChecked(true);
        }
        connect(themeChoices_, &QButtonGroup::idClicked, this, [this](int index) { choose_theme(index); });
        themeCardLayout->addLayout(themeTiles_);
        appearanceLayout->addWidget(themeCard);

        auto* textCard{card(appearance)};
        auto* textLayout{new QVBoxLayout{textCard}};
        textLayout->setContentsMargins(16, 14, 16, 14);
        textLayout->addWidget(section_title(text("Text and motion"), textCard));
        auto* scaleRow{new QHBoxLayout{}};
        auto* scaleLabel{
            new QLabel{text("&Font size"), textCard}
        };
        scaleLabel->setBuddy(&settingsFontScale_);
        scaleRow->addWidget(scaleLabel, 1);
        settingsFontScale_.setAccessibleName(text("Font size"));
        settingsFontScale_.setObjectName(QStringLiteral("settingsFontScale"));
        for (int index{}; index < fontScale_.count(); ++index)
            settingsFontScale_.addItem(fontScale_.itemText(index), fontScale_.itemData(index));
        settingsFontScale_.setEnabled(false);
        scaleRow->addWidget(&settingsFontScale_);
        textLayout->addLayout(scaleRow);
        auto* divider{new QFrame{textCard}};
        divider->setObjectName(QStringLiteral("settingsDivider"));
        divider->setFixedHeight(1);
        textLayout->addWidget(divider);
        settingsFontStatus_.setWordWrap(true);
        settingsFontStatus_.setFocusPolicy(Qt::ClickFocus);
        settingsFontStatus_.hide();
        textLayout->addWidget(&settingsFontStatus_);
        connect(&settingsFontScale_, &QComboBox::activated, this,
                [this](int index) { save_font_scale(settingsFontScale_.itemData(index).toInt()); });
        auto* motionRow{new QHBoxLayout{}};
        auto* motionLabel{
            new QLabel{text("&Reduced motion"), textCard}
        };
        motionLabel->setBuddy(&settingsMotion_);
        motionRow->addWidget(motionLabel, 1);
        settingsMotion_.setObjectName(QStringLiteral("settingsReducedMotion"));
        settingsMotion_.setAccessibleName(text("Reduced motion"));
        settingsMotion_.addItems({text("Follow system"), text("On"), text("Off")});
        motionRow->addWidget(&settingsMotion_);
        textLayout->addLayout(motionRow);
        connect(&settingsMotion_, &QComboBox::activated, this, [this](int index) {
            auto requested{appearance_};
            requested.motion_ = static_cast<domain::ReducedMotion>(index);
            save_appearance(requested);
        });
        connect(&reduceStageMotion_, &QCheckBox::clicked, this, [this](bool checked) {
            auto requested{appearance_};
            requested.motion_ = checked ? domain::ReducedMotion::On : domain::ReducedMotion::Off;
            save_appearance(requested);
        });
        appearanceStatus_.setWordWrap(true);
        appearanceStatus_.hide();
        textLayout->addWidget(&appearanceStatus_);
        appearanceLayout->addWidget(textCard);
        appearanceLayout->addStretch(1);
        settingsCategories_.addWidget(appearance);

        auto* sources{new QWidget{&settingsCategories_}};
        auto* sourcesLayout{new QVBoxLayout{sources}};
        sourcesLayout->setContentsMargins(0, 0, 0, 0);
        auto* localSource{card(sources)};
        auto* sourceLayout{new QVBoxLayout{localSource}};
        sourceLayout->setContentsMargins(16, 14, 16, 14);
        sourceLayout->addWidget(section_title(text("Local files"), localSource));
        settingsSourceState_.setWordWrap(true);
        settingsSourceState_.setFocusPolicy(Qt::ClickFocus);
        sourceLayout->addWidget(&settingsSourceState_);
        settingsSourceAction_.setObjectName(QStringLiteral("settingsLocalProvider"));
        sourceLayout->addWidget(&settingsSourceAction_, 0, Qt::AlignLeft);
        sourcesLayout->addWidget(localSource);
        sourcesLayout->addStretch(1);
        settingsCategories_.addWidget(sources);
        setup_device_settings();
        setup_diagnostics();
        /* en: Both surfaces use the original Provider command and its completion; never start a second transition.
           zh_CN: 两处使用原有音源命令和回执，不另起一条状态切换路径。 */
        connect(&settingsSourceAction_, &QPushButton::clicked, &toggle_, &QPushButton::click);
        connect(&settingsShortcut_, &QShortcut::activated, this,
                [this] { open_settings(settingsCategories_.currentIndex()); });
        show_settings_category(0);
        settingsViewport_->installEventFilter(this);
    }

    static void set_frame_state(QWidget& frame, const char* property, bool value)
    {
        frame.setProperty(property, value);
        frame.style()->unpolish(&frame);
        frame.style()->polish(&frame);
        frame.update();
    }

    void arrange_theme_tiles(int viewportWidth)
    {
        /* en: The scroll viewport can shrink even when the four-column card still has a wider size hint.
           zh_CN: 即使四列卡片的建议宽度较大，滚动视口也可以缩窄。 */
        int tileWidth{};
        for (auto* choice : themeChoices_->buttons())
            tileWidth = std::max(tileWidth, choice->parentWidget()->minimumSizeHint().width());
        const int columns{viewportWidth >= std::max(840, 300 + 4 * tileWidth) ? 4 : 2};
        if (columns == themeTileColumns_)
            return;
        themeTileColumns_ = columns;
        for (int index{}; index < theme_.count(); ++index)
        {
            auto* tile{themeChoices_->button(index)->parentWidget()};
            themeTiles_->removeWidget(tile);
            themeTiles_->addWidget(tile, index / columns, index % columns);
        }
    }

    void show_settings_category(int index)
    {
        settingsCategories_.setCurrentIndex(index);
        appearanceCategory_.setChecked(index == 0);
        sourcesCategory_.setChecked(index == 1);
        devicesCategory_.setChecked(index == 2);
        diagnosticsCategory_.setChecked(index == 3);
        if (index == 3)
            refresh_diagnostics();
    }

    void open_settings(int category)
    {
        if (closing_)
            return;
        if (fullscreen_.isVisible())
            show_fullscreen(false);
        pages_.setCurrentWidget(&settingsPage_);
        show_settings_category(category);
        const std::array entries{&appearanceCategory_, &sourcesCategory_, &devicesCategory_, &diagnosticsCategory_};
        entries[static_cast<std::size_t>(category)]->setFocus();
    }

    void setup_device_settings()
    {
        auto* devices{new QWidget{&settingsCategories_}};
        auto* layout{new QVBoxLayout{devices}};
        layout->setContentsMargins(0, 0, 0, 0);
        auto* output{card(devices)};
        auto* details{new QVBoxLayout{output}};
        details->setContentsMargins(16, 14, 16, 14);
        details->addWidget(section_title(text("Audio output"), output));
        auto* route{
            new QLabel{text("Output policy: Follow system default"), output}
        };
        route->setWordWrap(true);
        details->addWidget(route);
        for (auto* label : {&deviceName_, &deviceDetails_})
        {
            label->setTextFormat(Qt::PlainText);
            label->setWordWrap(true);
            details->addWidget(label);
        }
        deviceName_.setObjectName(QStringLiteral("settingsOpenedOutput"));
        deviceDetails_.setObjectName(QStringLiteral("settingsOutputDetails"));
        deviceDetails_.setProperty("toneferryMuted", true);
        auto* guidance{
            new QLabel{text("To use another device, change the default in your system sound settings, "
                            "then restart ToneFerry."),
                       output}
        };
        guidance->setWordWrap(true);
        details->addWidget(guidance);
        layout->addWidget(output);
        layout->addStretch(1);
        settingsCategories_.addWidget(devices);
        openDevices_.setObjectName(QStringLiteral("openOutputSettings"));
        openDevices_.setAccessibleName(text("Open audio device settings"));
        connect(&openDevices_, &QPushButton::clicked, this, [this] { open_settings(2); });
        refresh_device_settings();
    }

    void setup_diagnostics()
    {
        auto* page{new QWidget{&settingsCategories_}};
        auto* layout{new QVBoxLayout{page}};
        layout->setContentsMargins(0, 0, 0, 0);
        auto* summary{card(page)};
        auto* content{new QVBoxLayout{summary}};
        content->setContentsMargins(16, 14, 16, 14);
        content->addWidget(section_title(text("Local status"), summary));
        for (auto* label : {&diagnosticVersion_, &diagnosticSource_, &diagnosticOutput_, &diagnosticStorage_})
        {
            label->setTextFormat(Qt::PlainText);
            label->setWordWrap(true);
            content->addWidget(label);
        }
        diagnosticVersion_.setText(text("ToneFerry %1").arg(QString::fromUtf8(domain::project_version())));
        diagnosticStorage_.setObjectName(QStringLiteral("diagnosticsStorageStatus"));
        diagnosticStorage_.setFocusPolicy(Qt::ClickFocus);
        checkStorage_.setObjectName(QStringLiteral("diagnosticsCheckStorage"));
        copyDiagnostics_.setObjectName(QStringLiteral("diagnosticsCopy"));
        auto* actions{new QHBoxLayout{}};
        actions->addWidget(&checkStorage_);
        actions->addWidget(&copyDiagnostics_);
        actions->addStretch(1);
        content->addLayout(actions);
        auto* note{
            new QLabel{text("The summary excludes file paths, track titles, device names and raw logs."), summary}
        };
        note->setWordWrap(true);
        note->setProperty("toneferryMuted", true);
        content->addWidget(note);
        diagnosticFeedback_.setWordWrap(true);
        diagnosticFeedback_.hide();
        content->addWidget(&diagnosticFeedback_);
        layout->addWidget(summary);
        layout->addStretch(1);
        settingsCategories_.addWidget(page);
        connect(&checkStorage_, &QPushButton::clicked, this, [this] { check_storage(); });
        connect(&copyDiagnostics_, &QPushButton::clicked, this, [this] {
            /* en: Only the four bounded presentation fields are copied. Never include errors or backend strings.
               zh_CN: 仅复制四个有界的呈现字段，不包含错误对象或后端字符串。 */
            QApplication::clipboard()->setText(QStringList{diagnosticVersion_.text(), diagnosticSource_.text(),
                                                           diagnosticOutput_.text(), diagnosticStorage_.text()}
                                                   .join(QLatin1Char{'\n'}));
            show_diagnostic_feedback(text("Summary copied."));
        });
        connect(&diagnosticsPump_, &QTimer::timeout, this, [this] {
            if (!pump_.isActive() && !fontPump_.isActive() && !libraryPump_.isActive())
                static_cast<void>(poll_snapshot());
        });
        refresh_diagnostics();
    }

    void show_diagnostic_feedback(const QString& message)
    {
        diagnosticFeedback_.setText(message);
        diagnosticFeedback_.show();
        if (diagnosticFeedback_.isVisible())
        {
            QAccessibleAnnouncementEvent announcement{&diagnosticFeedback_, message};
            QAccessible::updateAccessibility(&announcement);
        }
    }

    void check_storage()
    {
        if (closing_ || diagnosticsPump_.isActive())
            return;
        diagnosticStorage_.setText(text("Local storage: Checking…"));
        diagnosticFeedback_.hide();
        if (checkStorage_.hasFocus())
            diagnosticStorage_.setFocus();
        checkStorage_.setEnabled(false);
        diagnosticsPump_.start(10);
        auto complete{[window = QPointer<Impl>{this}](app::Status result) noexcept {
            if (!window || window->closing_)
                return;
            window->diagnosticsPump_.stop();
            using enum domain::ErrorCode;
            window->diagnosticStorage_.setText(
                result                                     ? text("Local storage: Checks passed")
                : result.error().code_ == IntegrityFailure ? text("Local storage: Integrity check failed")
                : result.error().code_ == DeadlineExceeded ? text("Local storage: Check timed out")
                : result.error().code_ == Cancelled        ? text("Local storage: Check cancelled")
                                                           : text("Local storage: Check unavailable or failed"));
            window->refresh_diagnostics();
            if (window->diagnosticStorage_.hasFocus() && window->checkStorage_.isEnabled())
                window->checkStorage_.setFocus();
            window->show_diagnostic_feedback(
                result ? text("Read-only checks completed.")
                : result.error().code_ == IntegrityFailure
                    ? text("No repairs were attempted. Keep your data and review the database recovery instructions.")
                    : text("No repairs were attempted. You can retry the check."));
        }};
        if (auto posted{session_.check_local_storage(complete)}; !posted)
            complete(std::move(posted));
    }

    bool output_unavailable() const
    {
        const auto& snapshot{playback_.state().snapshot_};
        return deviceStartupFailed_ || snapshot.state_ == arch::LocalPlaybackState::OutputClosed ||
               snapshot.error_ == domain::ErrorCode::AudioDeviceUnavailable ||
               snapshot.messageKey_.starts_with("audio.output_");
    }

    void refresh_diagnostics()
    {
        using enum app::PluginViewState;
        const auto source{session_.plugins().local_source_state()};
        diagnosticSource_.setText(source == Enabled                           ? text("Local source: Available")
                                  : source == Disabled                        ? text("Local source: Disabled")
                                  : source == Enabling || source == Disabling ? text("Local source: Changing state")
                                                                              : text("Local source: Unavailable"));
        diagnosticOutput_.setText(output_unavailable()             ? text("Audio output: Unavailable")
                                  : session_.opened_audio_output() ? text("Audio output: Opened")
                                                                   : text("Audio output: Not opened"));
        const bool canCheck{startupSucceeded_ && session_.appearance() && !closing_};
        checkStorage_.setEnabled(canCheck && !diagnosticsPump_.isActive());
        if (diagnosticStorage_.text().isEmpty())
            diagnosticStorage_.setText(text("Local storage: Not checked"));
    }

    void refresh_device_settings()
    {
        const auto* output{session_.opened_audio_output()};
        const bool  error{output_unavailable()};
        /* en: The bound output is the route opened by Audio, never a fresh system-default lookup from UI.
           zh_CN: 使用 Audio 已打开的路由，而不是由 UI 重新查询系统默认设备。 */
        const auto name{output && !output->deviceName_.empty() ? QString::fromUtf8(output->deviceName_) : QString{}};
        const auto title{error ? (name.isEmpty() ? text("Audio output unavailable") : text("Unavailable: %1").arg(name))
                         : !output        ? text("No output has been opened")
                         : name.isEmpty() ? text("System default device (name not reported)")
                                          : name};
        const auto details{
            error ? text("Check the default output and restart ToneFerry.")
            : output
                ? text("Negotiated format: %1 Hz · %2")
                      .arg(output->format_.sampleRate_)
                      .arg(output->format_.layout_ == core::audio::ChannelLayout::Mono ? text("Mono") : text("Stereo"))
                : text("The device is selected when the audio session starts.")};
        if (deviceName_.text() != title)
            deviceName_.setText(title);
        if (deviceDetails_.text() != details)
            deviceDetails_.setText(details);
        const auto outputAction{error ? text("Output unavailable") : text("Output")};
        if (openDevices_.text() != outputAction)
        {
            openDevices_.setText(outputAction);
            arrange_player_columns();
        }
    }

    void refresh_settings_source()
    {
        const auto state{session_.plugins().local_source_state()};
        using enum app::PluginViewState;
        const auto summary{state == Enabled                          ? text("Available · Offline playback")
                           : state == Disabled                       ? text("Disabled")
                           : state == Enabling || state == Disabling ? text("Changing source state…")
                                                                     : text("Unavailable · Check the local provider")};
        sourceState_.setText(summary);
        settingsSourceState_.setText(summary);
        settingsSourceAction_.setText(toggle_.isHidden() ? text("Local source unavailable") : toggle_.text());
        const bool enabled{!closing_ && toggle_.isEnabled() && !toggle_.isHidden() && !sourceRequest_};
        if (!enabled && settingsSourceAction_.hasFocus())
            settingsSourceState_.setFocus();
        settingsSourceAction_.setEnabled(enabled);
        if (enabled && settingsSourceState_.hasFocus() && state != app::PluginViewState::Unavailable)
            settingsSourceAction_.setFocus();
    }

    void apply_appearance(domain::AppearancePreferences committed)
    {
        const bool themeChanged{committed.theme_ != appearance_.theme_};
        appearance_ = committed;
        const auto index{static_cast<int>(committed.theme_)};
        theme_.setCurrentIndex(index);
        if (auto* choice{themeChoices_->button(index)})
            choice->setChecked(true);
        settingsMotion_.setCurrentIndex(static_cast<int>(committed.motion_));
        reduceStageMotion_.setChecked(committed.motion_ == domain::ReducedMotion::On);
        if (themeChanged)
            update_theme();
    }

    void choose_theme(int index)
    {
        auto requested{appearance_};
        requested.theme_ = static_cast<domain::AppearanceTheme>(index);
        save_appearance(requested);
    }

    void save_appearance(domain::AppearancePreferences requested)
    {
        apply_appearance(appearance_);
        if (closing_ || !session_.appearance())
        {
            /* en: Startup diagnostics can still preview a theme without an available settings store.
               zh_CN: 设置存储不可用时，启动诊断界面仍可临时预览主题。 */
            if (!closing_)
                apply_appearance(requested);
            return;
        }
        if (requested == appearance_ || fontPump_.isActive())
            return;
        appearanceStatus_.setText(text("Saving appearance…"));
        appearanceStatus_.show();
        fontPump_.start(10);
        const auto complete{[window = QPointer<Impl>{this}](app::Status result) {
            if (!window || window->closing_)
                return;
            window->fontPump_.stop();
            if (const auto committed{window->session_.appearance()})
                window->apply_appearance(*committed);
            if (const auto scale{window->session_.font_scale()};
                scale && !result && result.error().code_ == domain::ErrorCode::Conflict)
                window->apply_font_scale(*scale);
            const auto message{result ? text("Appearance saved.") : text("Appearance could not be saved. Try again.")};
            window->appearanceStatus_.setText(message);
            if (!result && !window->appearanceStatus_.isVisible())
                window->show_status(message);
        }};
        if (auto submitted{session_.set_appearance(requested, complete)}; !submitted)
            complete(std::move(submitted));
    }

    void update_theme()
    {
        const auto index{theme_.currentIndex()};
        const bool dark{index == 2 ||
                        (index == 0 && QApplication::styleHints()->colorScheme() == Qt::ColorScheme::Dark)};
        const auto palette{apply_desktop_theme(*this, index == 3 ? QStringLiteral("highContrast")
                                                      : dark     ? QStringLiteral("dark")
                                                                 : QStringLiteral("light"))};
        /* en: Item brushes use the semantic colors directly; the native view palette can resolve to system blue.
           zh_CN: 列表项画刷直接取语义色，原生视图的调色板可能解析成系统蓝色。 */
        lyricHighlightText_    = palette.highlight();
        lyricHighlightSurface_ = palette.alternateBase();
        mark_lyric(shownLine_, true);
    }

    void setup_stage_content(QGridLayout& body)
    {
        stageArtwork_.setObjectName(QStringLiteral("fullscreenArtwork"));
        stageArtwork_.setAlignment(Qt::AlignCenter);
        stageTrackTitle_.setObjectName(QStringLiteral("fullscreenTrackTitle"));
        stageTrackTitle_.setProperty("toneferryHeadingScale", 1.85);
        stageTrackTitle_.setTextFormat(Qt::PlainText);
        stageTrackTitle_.setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        stageTrackSource_.setObjectName(QStringLiteral("fullscreenTrackSource"));
        stageTrackSource_.setProperty("toneferryMuted", true);
        stageTrackSource_.hide();
        auto* details{new QVBoxLayout{&stageTrackDetails_}};
        details->setContentsMargins(0, 0, 0, 0);
        details->setSpacing(4);
        details->addWidget(&stageTrackTitle_);
        details->addWidget(&stageTrackSource_);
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
        stageBody_.installEventFilter(this);
        stageTrackTitle_.installEventFilter(this);
    }

    void arrange_stage()
    {
        constexpr int kSideBySideWidth{920};
        constexpr int kSideBySideHeight{420};
        const auto    area{stageBody_.size()};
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
        stageTrack_.setMaximumWidth(wide ? side : QWIDGETSIZE_MAX);
        if (stageArtwork_.width() != side || stageArtwork_.height() != side)
        {
            stageArtwork_.setFixedSize(side, side);
            static const QPixmap cover{QStringLiteral(":/toneferry/assets/branding/toneferry-icon-preview.png")};
            stageArtwork_.setPixmap(
                cover.scaled(side * 2 / 3, side * 2 / 3, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        }
    }

    void update_stage_title()
    {
        const auto title{title_.text()};
        const auto visible{QFontMetrics{stageTrackTitle_.font()}.elidedText(title, Qt::ElideRight,
                                                                            stageTrackTitle_.contentsRect().width())};
        stageTrackTitle_.setText(visible);
        stageTrackTitle_.setAccessibleName(title);
        stageTrackTitle_.setToolTip(visible != title ? QStringLiteral("<p>%1</p>").arg(title.toHtmlEscaped())
                                                     : QString{});
    }

    void update_title_entry_name()
    {
        titleEntry_.setAccessibleName(text("Open full-screen playback: %1").arg(title_.text()));
    }

    void set_playback_title(const QString& title = {})
    {
        title_.setText(title.isEmpty() ? text("No track playing") : title);
        update_title_entry_name();
        update_stage_title();
        stageTrackSource_.setVisible(!title.isEmpty());
    }

    void setup_fullscreen(QVBoxLayout& shell, QBoxLayout& player)
    {
        fullscreen_.setObjectName(QStringLiteral("fullscreenPlayback"));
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
        followLyrics_.setSingleShot(true);
        followLyrics_.setInterval(5000);
        connect(&followLyrics_, &QTimer::timeout, this, [this] { follow_current_lyric(); });
        connect(lyricsList_.verticalScrollBar(), &QScrollBar::sliderPressed, this, [this] { followLyrics_.start(); });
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
        auto* timing{new QVBoxLayout{&lyricsSettingsPanel_}};
        timing->setContentsMargins(0, 0, 0, 0);
        auto* sizeRow{new QHBoxLayout{}};
        auto* sizeLabel{
            new QLabel{text("Lyrics &font size"), &lyricsSettingsPanel_}
        };
        sizeLabel->setBuddy(&lyricsSize_);
        sizeRow->addWidget(sizeLabel);
        sizeRow->addWidget(&lyricsSize_);
        sizeRow->addStretch(1);
        timing->addLayout(sizeRow);
        auto* offsetLayout{new QVBoxLayout{&lyricsOffsetControls_}};
        offsetLayout->setContentsMargins(0, 0, 0, 0);
        offsetLayout->addWidget(&lyricsOffsetValue_);
        auto* offsetActions{new QHBoxLayout{}};
        offsetActions->addWidget(&lyricsLater_);
        offsetActions->addWidget(&resetLyricsOffset_);
        offsetActions->addWidget(&lyricsEarlier_);
        offsetLayout->addLayout(offsetActions);
        offsetLayout->addWidget(&lyricsOffsetStatus_);
        timing->addWidget(&lyricsOffsetControls_);
        stage->addWidget(&lyricsSettingsPanel_);
        lyricsSettingsPanel_.hide();
        auto* body{new QGridLayout{&stageBody_}};
        body->setContentsMargins(0, 0, 0, 0);
        auto* lyrics{new QVBoxLayout{&stageLyrics_}};
        lyrics->setContentsMargins(0, 0, 0, 0);
        lyrics->addWidget(&lyricsStatus_);
        lyrics->addWidget(&lyricsList_, 1);
        lyrics->addWidget(&retryLyrics_, 0, Qt::AlignLeft);
        setup_stage_content(*body);
        body->addWidget(&stageQueue_, 0, 0, Qt::AlignRight);
        setup_stage_queue();
        stage->addWidget(&stageBody_, 1);
        shell.addWidget(&fullscreen_, 1);
        fullscreen_.hide();
        player.addWidget(&openFullscreen_);
        connect(&openFullscreen_, &QPushButton::clicked, this, [this] { show_fullscreen(true, &openFullscreen_); });
        connect(&closeFullscreen_, &QPushButton::clicked, this, [this] { show_fullscreen(false); });
        connect(&fullscreenShortcut_, &QShortcut::activated, this,
                [this] { show_fullscreen(!fullscreen_.isVisible()); });
        connect(&leaveFullscreenShortcut_, &QShortcut::activated, this, [this] {
            if (stageQueue_.isVisible())
                show_stage_queue(false);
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
                lyricsSettingsPanel_.show();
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

    bool eventFilter(QObject* target, QEvent* event) override
    {
        if (event->type() == QEvent::Resize)
        {
            if (target == settingsViewport_)
                arrange_theme_tiles(settingsViewport_->width());
            else if (target == &stageBody_)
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
        if (target == lyricsList_.viewport() && event->type() == QEvent::Wheel)
            followLyrics_.start();
        if (target == &lyricsList_ && event->type() == QEvent::KeyPress)
        {
            const auto key{static_cast<QKeyEvent*>(event)->key()};
            if (key == Qt::Key_Up || key == Qt::Key_Down || key == Qt::Key_PageUp || key == Qt::Key_PageDown ||
                key == Qt::Key_Home || key == Qt::Key_End)
                followLyrics_.start();
        }
        return QWidget::eventFilter(target, event);
    }

    void show_fullscreen(bool visible, QWidget* opener = nullptr)
    {
        if (closing_ || fullscreen_.isVisible() == visible)
            return;
        /* en: The existing transport strip stays visible as the stage controls. No navigation or playback command
           is issued, and any slider gesture still belongs to the same widget and VM.
           zh_CN: 现有控制栏继续作为全屏控制栏显示。不提交导航或播放命令，滑块操作仍属于同一控件和 VM。 */
        if (visible)
            workspaceFocus_ = opener ? opener : focusWidget();
        workspace_.setVisible(!visible);
        shellHeader_.setVisible(!visible);
        openFullscreen_.setVisible(!visible);
        fullscreen_.setVisible(visible);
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

    void request_lyrics()
    {
        const auto token{playback_.begin_lyrics()};
        if (!token)
            return;
        auto complete{[window = QPointer<Impl>{this}, token = *token](auto&& result) noexcept {
            if (window && !window->closing_)
                window->playback_.complete_lyrics(token, std::move(result));
        }};
        if (auto accepted{session_.load_current_lyrics(complete)}; !accepted)
            complete(domain::Result<arch::LocalLyricsDocument>{std::unexpected(std::move(accepted.error()))});
        else if (!pump_.isActive())
            pump_.start(10);
    }

    void close_lyrics_settings()
    {
        lyricsSize_.hidePopup();
        offsetFocus_.clear();
        lyricsSettingsPanel_.hide();
        lyricsSettings_.setFocus();
    }

    void adjust_lyrics_offset(std::optional<std::int32_t> step)
    {
        const auto& lyrics{playback_.state().lyrics_};
        if (!lyrics.document_)
            return;
        using domain::kMaxLyricsOffsetMs;
        const auto offset{
            step ? std::clamp(lyrics.document_->offsetMs_ + *step, -kMaxLyricsOffsetMs, kMaxLyricsOffsetMs) : 0};
        const auto edit{playback_.begin_lyrics_offset(offset)};
        if (!edit)
            return;
        auto complete{[window = QPointer<Impl>{this}, token = edit->token_](app::Status result) noexcept {
            if (window && !window->closing_)
                window->playback_.complete_lyrics_offset(token, result);
        }};
        if (auto accepted{session_.set_current_lyrics_offset(edit->selection_, edit->offsetMs_, complete)}; !accepted)
            complete(std::move(accepted));
        else if (!pump_.isActive())
            pump_.start(10);
        refresh_lyrics_settings();
    }

    void refresh_lyrics_settings()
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
        const auto value{
            text("Lyrics offset: %1 ms")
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

    void refresh_fullscreen()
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

    void update_lyrics_font()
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

    void mark_lyric(std::optional<std::size_t> line, bool current)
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

    void follow_current_lyric()
    {
        if (fullscreen_.isVisible() && !followLyrics_.isActive() && shownLine_)
            if (auto* item{lyricsList_.item(static_cast<int>(*shownLine_))})
                lyricsList_.scrollToItem(item, QAbstractItemView::PositionAtCenter);
    }

    const arch::LocalPlaybackSnapshot& poll_snapshot(bool startup = false)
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
        render_home(
            homeVM_.action(session_.plugins().local_source_state(), playback_.state(), !queueVM_.rows_.empty()));
        if (!startup && pages_.currentWidget() == &homePage_ && snapshot.queue_.revision_ &&
            previousPhase != snapshot.state_ &&
            (snapshot.state_ == arch::LocalPlaybackState::Playing ||
             snapshot.state_ == arch::LocalPlaybackState::Finished))
            request_library([this](auto complete) { return session_.load_local_library(std::move(complete)); });
        return snapshot;
    }

    void render_home(HomeAction mode)
    {
        homeMode_ = mode;
        const auto id{playback_.state().snapshot_.queue_.playbackItem_};
        const auto item{std::ranges::find(queueVM_.rows_, id, &arch::LocalQueueRowView::id_)};
        heroKicker_.setText(item == queueVM_.rows_.end() ? text("YOUR LOCAL MUSIC") : text("CURRENT QUEUE"));
        heroTitle_.setText(item == queueVM_.rows_.end() ? text("Listen on your terms")
                                                        : QString::fromUtf8(item->title_));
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

    void load_page()
    {
        if (closing_)
            return;
        ++pageRequest_;
        homeVM_.recent_.clear();
        homeRecent_.clear();
        homeRecentLabel_.hide();
        homeRecent_.hide();
        favoritesVM_.snapshot_.reset();
        update_library();
        if (!playback_.state().snapshot_.queue_.revision_ || pages_.currentWidget() == &queueSection_ ||
            pages_.currentWidget() == &settingsPage_)
            return;
        request_library([this](auto complete) { return session_.load_local_library(std::move(complete)); });
    }

    void setup_stage_queue()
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
        connect(&stageQueueAdd_, &QPushButton::clicked, this,
                [this] { choose_queue_file(app::QueueInsertion::Append); });
        connect(&stageQueueNext_, &QPushButton::clicked, this,
                [this] { choose_queue_file(app::QueueInsertion::Next); });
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

    void open_queue_page()
    {
        if (closing_ || !queueVM_.revision_)
            return;
        pages_.setCurrentWidget(&queueSection_);
        focus_queue_list(queueList_);
    }

    void focus_queue_list(QListWidget& list)
    {
        if (const auto current{std::ranges::find(queueVM_.rows_, true, &arch::LocalQueueRowView::current_)};
            current != queueVM_.rows_.end())
            list.setCurrentRow(static_cast<int>(current - queueVM_.rows_.begin()));
        list.setFocus();
    }

    void focus_stage_queue()
    {
        if (stageQueueList_.count())
            focus_queue_list(stageQueueList_);
        else if (stageQueueAdd_.isEnabled())
            stageQueueAdd_.setFocus();
        else
            closeStageQueue_.setFocus();
    }

    void show_stage_queue(bool visible, bool restoreFocus = true)
    {
        if (closing_ || stageQueue_.isHidden() != visible ||
            (visible && (!fullscreen_.isVisible() || !openQueue_.isEnabled())))
            return;
        /* en: Only one auxiliary panel is open. Showing the drawer changes focus, never the queue or playback.
           zh_CN: 同时只打开一个辅助面板；显示队列浮层只改焦点，不改队列或播放。 */
        if (visible && lyricsSettingsPanel_.isVisible())
            close_lyrics_settings();
        stageQueue_.setVisible(visible);
        stageLyrics_.setEnabled(!visible);
        if (visible)
        {
            stageQueue_.raise();
            focus_stage_queue();
        }
        else if (restoreFocus)
            openQueue_.setFocus();
    }

    void choose_queue_file(app::QueueInsertion insertion)
    {
        queueInsertion_ = insertion;
        picker_.open();
    }

    void update_stage_queue_actions()
    {
        const auto selected{stageQueueList_.currentRow()};
        const bool valid{queueVM_.editable_ && queueVM_.selected(selected).has_value()};
        stageQueuePlay_.setEnabled(valid && !queueVM_.rows_[static_cast<std::size_t>(selected)].unavailable_);
        stageQueueRemove_.setEnabled(valid);
        stageQueueAdd_.setEnabled(queueVM_.editable_);
        stageQueueNext_.setEnabled(queueVM_.editable_);
    }

    void play_stage_queue_row()
    {
        if (stageQueue_.isVisible() && stageQueuePlay_.isEnabled())
            if (const auto id{queueVM_.selected(stageQueueList_.currentRow())})
                submit_queue(session_.play_queued(*id));
    }

    void remove_stage_queue_row()
    {
        if (stageQueue_.isVisible() && stageQueueRemove_.isEnabled())
            if (const auto id{queueVM_.selected(stageQueueList_.currentRow())})
                submit_queue(session_.remove_queued(*id));
    }

    void setup_queue()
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
            playQueued_.setEnabled(queueVM_.editable_ && row >= 0);
            removeQueued_.setEnabled(queueVM_.editable_ && row >= 0);
        });
        connect(&playQueued_, &QPushButton::clicked, this, [this] {
            if (const auto row = queueVM_.selected(queueList_.currentRow()))
                submit_queue(session_.play_queued(*row));
        });
        connect(&removeQueued_, &QPushButton::clicked, this, [this] {
            if (const auto row = queueVM_.selected(queueList_.currentRow()))
                submit_queue(session_.remove_queued(*row));
        });

        previous_.hide();
        next_.hide();
    }

    void submit_queue(app::Status result)
    {
        if (result)
        {
            queueStatus_.clear();
            pump_.start(10);
        }
        else
            show_queue_error(result.error());
    }

    void show_queue_error(const domain::ServiceError& error)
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

    void show_options()
    {
        const auto&          snapshot = playback_.state().snapshot_;
        const QSignalBlocker blocker{volume_};
        if (!volume_.isSliderDown())
            volume_.setValue(static_cast<int>(std::lround(snapshot.options_.volume_ * 100)));
        shuffle_.setChecked(snapshot.options_.shuffle_);
        muted_.setChecked(snapshot.options_.muted_);
        repeat_.setCurrentIndex(static_cast<int>(snapshot.options_.repeat_));
    }

    void change_options(domain::PlaybackOptionsPatch patch)
    {
        auto result = playback_.update_options(patch);
        /* en: Do not present a requested setting as saved before the database receipt, even on synchronous rejection.
         * zh_CN: 在数据库回执前不把请求值呈现为已保存，同步拒绝时亦然。 */
        show_options();
        if (result)
            optionsBar_.setEnabled(false);
        submit_queue(std::move(result));
    }

    void render_queue_rows(QListWidget& list, std::optional<domain::QueueItemId> selected)
    {
        const QSignalBlocker blocker{list};
        list.clear();
        int currentRow{-1};
        int selectedRow{-1};
        for (const auto& row : queueVM_.rows_)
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

    void refresh_queue(const arch::LocalQueueControls& controls, bool itemChanged)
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
        queueVM_.editable_ = controls.editable_;
        update_favorite_actions();
        addToQueue_.setEnabled(queueVM_.editable_);
        playNext_.setEnabled(queueVM_.editable_);
        previous_.setEnabled(controls.canPrevious_);
        next_.setEnabled(controls.canNext_);
        if (controls.revision_ != queueVM_.revision_)
        {
            const auto workspaceSelection{queueVM_.selected(queueList_.currentRow())};
            const auto stageSelection{queueVM_.selected(stageQueueList_.currentRow())};
            queueVM_.rows_     = session_.queue();
            queueVM_.revision_ = controls.revision_;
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
        playQueued_.setEnabled(queueVM_.editable_ && queueList_.currentRow() >= 0);
        removeQueued_.setEnabled(queueVM_.editable_ && queueList_.currentRow() >= 0);
        if (itemChanged)
        {
            const auto item{std::ranges::find(queueVM_.rows_, controls.playbackItem_, &arch::LocalQueueRowView::id_)};
            if (item != queueVM_.rows_.end())
            {
                set_playback_title(QString::fromUtf8(item->title_));
                resumeSaved_.hide();
                time_.clear();
            }
            else if (!controls.playbackItem_)
            {
                set_playback_title();
                time_.clear();
                show_status(text("No queue item selected."));
            }
        }
        if (controls.error_)
            show_queue_error(*controls.error_);
    }

    void show_primary()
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

    void setup_library()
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
        recentLabel_.setBuddy(&recentPlays_);
        recentPlays_.setAccessibleName(text("Recent plays"));
        recentPlays_.setObjectName(QStringLiteral("localRecentPlays"));
        controls->addWidget(&recentLabel_);
        controls->addWidget(&recentPlays_);
        recordHistory_.setObjectName(QStringLiteral("recordPlayHistory"));
        clearHistory_.setObjectName(QStringLiteral("clearPlayHistory"));
        controls->addWidget(&recordHistory_);
        controls->addWidget(&clearHistory_);
        layout->addWidget(&libraryControls_);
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
            request_library([this, enabled](auto complete) {
                return session_.set_play_history_enabled(enabled, favoritesVM_.snapshot_->settingsRevision_,
                                                         std::move(complete));
            });
        });
        connect(&clearHistory_, &QPushButton::clicked, this, [this] {
            auto* confirm{
                new QMessageBox{QMessageBox::Question, text("Clear playback history"),
                                text("Delete all playback history?"), QMessageBox::Yes | QMessageBox::No,
                                &libraryPage_}
            };
            confirm->setAttribute(Qt::WA_DeleteOnClose);
            confirm->setDefaultButton(QMessageBox::No);
            connect(confirm, &QMessageBox::finished, this, [this](int answer) {
                if (answer == QMessageBox::Yes)
                    request_library([this](auto complete) { return session_.clear_play_history(std::move(complete)); });
            });
            confirm->open();
        });
    }

    void update_library()
    {
        favorites_.clear();
        recentPlays_.clear();
        libraryControls_.setEnabled(favoritesVM_.snapshot_.has_value());
        if (!favoritesVM_.snapshot_)
            return;
        for (const auto& entry : favoritesVM_.snapshot_->favorites_)
            favorites_.addItem(QString::fromStdString(entry.title_));
        for (const auto& entry : favoritesVM_.snapshot_->recentPlays_)
            recentPlays_.addItem(QString::fromStdString(entry.title_));
        const QSignalBlocker blocker{&recordHistory_};
        recordHistory_.setChecked(favoritesVM_.snapshot_->recordPlayHistory_);
        const bool showRecent{favoritesVM_.snapshot_->recordPlayHistory_ &&
                              !favoritesVM_.snapshot_->recentPlays_.empty()};
        recentLabel_.setVisible(showRecent);
        recentPlays_.setVisible(showRecent);
        clearHistory_.setEnabled(!favoritesVM_.snapshot_->recentPlays_.empty());
        update_favorite_actions();
        const auto track{session_.saved_track()};
        addFavorite_.setEnabled(track && std::ranges::find(favoritesVM_.snapshot_->favorites_, *track,
                                                           &domain::LocalLibraryTrack::track_) ==
                                             favoritesVM_.snapshot_->favorites_.end());
    }

    void use_favorite(bool play)
    {
        if (auto track = favoritesVM_.selected(favorites_.currentRow()))
            submit_queue(session_.use_favorite(*track, play));
    }

    void update_favorite_actions()
    {
        const bool selected = favoritesVM_.selected(favorites_.currentRow()).has_value();
        removeFavorite_.setEnabled(selected);
        for (auto* action : {&playFavorite_, &enqueueFavorite_, &reselectFavorite_})
            action->setEnabled(selected && queueVM_.editable_);
    }

    void change_favorite(domain::TrackId track, bool favorite)
    {
        request_library([this, track, favorite](auto complete) {
            return session_.set_local_favorite(track, favorite, std::move(complete));
        });
    }

    void request_library(auto submit)
    {
        if (closing_)
            return;
        const auto token = ++pageRequest_;
        ++pendingReads_;
        const QPointer<QWidget> focus{pages_.currentWidget() == &libraryPage_ ? libraryPage_.focusWidget() : nullptr};
        if (focus && libraryControls_.isAncestorOf(focus))
            libraryStatus_.setFocus();
        libraryControls_.setEnabled(false);
        libraryStatus_.setText(text("Reading local library…"));
        libraryPump_.start(10);
        const auto complete{[window = QPointer<Impl>{this}, token,
                             focus](domain::Result<domain::LocalLibrarySnapshot>&& result) noexcept {
            if (!window || window->closing_)
                return;
            if (--window->pendingReads_ == 0)
                window->libraryPump_.stop();
            /* en: Old page receipts may settle writes but cannot update the new page, focus or playback.
             * zh_CN: 旧页面的回执可结清写入，但不能更新新页面、焦点或播放。 */
            if (token != window->pageRequest_)
                return;
            if (window->pages_.currentWidget() == &window->homePage_)
            {
                if (result)
                {
                    window->homeVM_.apply(std::move(*result));
                    window->homeRecent_.clear();
                    for (const auto& row : window->homeVM_.recent_)
                        window->homeRecent_.addItem(QString::fromStdString(row.title_));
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
        if (auto submitted{submit(complete)}; !submitted)
            complete(std::unexpected{std::move(submitted.error())});
    }

    void closeEvent(QCloseEvent* event) override
    {
        try
        {
            static_cast<void>(shutdown());
        }
        catch (...)
        {
            /* en: The entry point reports the recorded shutdown failure.
 * zh_CN: 由程序入口报告已记录的关停错误。
 */
        }
        QWidget::closeEvent(event);
    }

    void set_enabled(bool enabled)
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

    void apply_font_scale(int percent)
    {
        /* en: Always scale the original point or pixel size, not the previous selection.
         * zh_CN: 始终按初始点数或像素字号换算，不在上次选择的字号上叠加。
         */
        auto scaled{originalFont_};
        if (originalFont_.pixelSize() > 0)
        {
            scaled.setPixelSize(qRound(originalFont_.pixelSize() * (percent / 100.0)));
        }
        else
        {
            scaled.setPointSizeF(originalFont_.pointSizeF() * percent / 100.0);
        }
        setFont(scaled);
        status_.setFont(scaled);
        update_heading_fonts();
        fontScale_.setCurrentIndex(fontScale_.findData(percent));
        settingsFontScale_.setCurrentIndex(settingsFontScale_.findData(percent));
        arrange_theme_tiles(settingsViewport_->width());
        arrange_player_columns();
        update_lyrics_font();
    }

    void save_font_scale(int percent)
    {
        const auto saved{session_.font_scale()};
        if (fontPump_.isActive() && saved)
        {
            fontScale_.setCurrentIndex(fontScale_.findData(*saved));
            settingsFontScale_.setCurrentIndex(settingsFontScale_.findData(*saved));
            return;
        }
        if (closing_ || !saved || *saved == percent)
        {
            return;
        }
        /* en: Activation already moved the combo. Keep the committed value visible until storage confirms.
         * zh_CN: 激活动作已改变下拉框选项；存储确认前仍显示已提交值。
         */
        fontScale_.setCurrentIndex(fontScale_.findData(*saved));
        settingsFontScale_.setCurrentIndex(settingsFontScale_.findData(*saved));
        settingsFontStatus_.setText(text("Saving font size…"));
        settingsFontStatus_.show();
        if (settingsFontScale_.hasFocus())
            settingsFontStatus_.setFocus();
        settingsFontScale_.setEnabled(false);
        fontScaleStatus_.setText(text("Saving font size…"));
        fontScaleStatus_.show();
        if (fontScale_.hasFocus())
        {
            fontScaleStatus_.setFocus();
        }
        fontScale_.setEnabled(false);
        fontPump_.start(10);
        const auto complete = [window = QPointer<Impl>{this}](app::Status result) {
            if (!window || window->closing_)
            {
                return;
            }
            window->fontPump_.stop();
            /* en: External shutdown drains admitted saves after the session snapshot becomes unavailable.
             * zh_CN: 从外部关停会话时，快照会先失效，再交付已受理保存的回调。
             */
            const auto current{window->session_.font_scale()};
            if (!current)
            {
                window->fontScale_.setEnabled(false);
                window->fontScaleStatus_.hide();
                window->settingsFontScale_.setEnabled(false);
                window->settingsFontStatus_.hide();
                return;
            }
            const bool conflict{!result && result.error().code_ == domain::ErrorCode::Conflict};
            if (result || conflict)
            {
                window->apply_font_scale(*current);
                if (const auto appearance{window->session_.appearance()})
                    window->apply_appearance(*appearance);
            }
            const auto message{result     ? text("Font size saved.")
                               : conflict ? text("Font size changed elsewhere. Choose a size again to change it.")
                                          : text("Font size could not be saved. Try again.")};
            window->fontScaleStatus_.setText(message);
            window->fontScale_.setEnabled(true);
            window->settingsFontStatus_.setText(message);
            window->settingsFontScale_.setEnabled(true);
            if (window->settingsFontStatus_.hasFocus())
                window->settingsFontScale_.setFocus();
            if (window->fontScaleStatus_.hasFocus())
            {
                window->fontScale_.setFocus();
            }
            auto* feedback{window->pages_.currentWidget() == &window->settingsPage_ ? &window->settingsFontStatus_
                                                                                    : &window->fontScaleStatus_};
            QAccessibleAnnouncementEvent announcement{feedback, message};
            QAccessible::updateAccessibility(&announcement);
        };
        if (auto submitted{session_.set_font_scale(percent, complete)}; !submitted)
        {
            complete(std::move(submitted));
        }
    }

    void show_time(int positionMs)
    {
        time_.setText(text("%1 / %2").arg(playback_time(positionMs), playback_time(progress_.maximum())));
    }

    void park_focus()
    {
        /* en: Focus the non-interactive status before disabling a control so Space cannot click a fallback button.
         * The label stays out of the Tab order; restore focus only if the user leaves it here.
         * zh_CN: 禁用控件前将焦点放到不可操作的状态标签，避免空格触发其他按钮。标签不进入 Tab 顺序；用户未移走焦点时才恢复。
         */
        status_.setFocus();
    }

    void show_status(const QString& message)
    {
        status_.setText(message);
        QAccessibleAnnouncementEvent announcement{&status_, message};
        QAccessible::updateAccessibility(&announcement);
    }

    void show_restored(std::uint32_t positionMs)
    {
        const auto id{playback_.state().snapshot_.queue_.playbackItem_};
        const auto row{std::ranges::find(queueVM_.rows_, id, &arch::LocalQueueRowView::id_)};
        set_playback_title(row == queueVM_.rows_.end() ? text("Saved queue item") : QString::fromUtf8(row->title_));
        time_.setText(positionMs ? playback_time(positionMs) : QString{});
        show_primary();
        resumeSaved_.setVisible(positionMs != 0);
        show_status(text("Paused"));
    }

    void begin_restored(bool resumeSaved)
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

    void begin(const std::filesystem::path& path, const QString& title, QPushButton& trigger,
               std::optional<std::filesystem::path> lyrics = {})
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

    arch::LocalPlaybackSession&    session_;
    LocalPlaybackVM&               playback_;
    const std::filesystem::path    sample_;
    QFrame                         shellHeader_{this};
    QWidget                        workspace_{this};
    QFrame                         navigation_{&workspace_};
    QPushButton                    navHome_{text("Home"), &navigation_};
    QPushButton                    navQueue_{text("Queue"), &navigation_};
    QPushButton                    navFavorites_{text("Favorites"), &navigation_};
    QPushButton                    navSettings_{text("Settings"), &navigation_};
    QPushButton                    navSourceSettings_{text("Manage sources"), &navigation_};
    ShellComboBox                  theme_{&shellHeader_};
    QTabWidget                     pages_{&workspace_};
    QWidget                        homePage_{this};
    QWidget                        settingsPage_{&pages_};
    QStackedWidget                 settingsCategories_{&settingsPage_};
    QPushButton                    appearanceCategory_{text("Appearance"), &settingsPage_};
    QPushButton                    sourcesCategory_{text("Sources"), &settingsPage_};
    QPushButton                    devicesCategory_{text("Devices"), &settingsPage_};
    QLabel                         deviceName_{&settingsPage_};
    QLabel                         deviceDetails_{&settingsPage_};
    ShellButton                    openDevices_{text("Output"), this};
    bool                           deviceStartupFailed_{};
    bool                           startupSucceeded_{};
    QPushButton                    diagnosticsCategory_{text("Diagnostics"), &settingsPage_};
    QLabel                         diagnosticVersion_{&settingsPage_};
    QLabel                         diagnosticSource_{&settingsPage_};
    QLabel                         diagnosticOutput_{&settingsPage_};
    QLabel                         diagnosticStorage_{&settingsPage_};
    QLabel                         diagnosticFeedback_{&settingsPage_};
    ShellButton                    checkStorage_{text("Check local storage"), &settingsPage_};
    ShellButton                    copyDiagnostics_{text("Copy summary"), &settingsPage_};
    QTimer                         diagnosticsPump_;
    ShellComboBox                  settingsFontScale_{&settingsPage_};
    QLabel                         settingsFontStatus_{&settingsPage_};
    ShellComboBox                  settingsMotion_{&settingsPage_};
    QLabel                         appearanceStatus_{&settingsPage_};
    QButtonGroup*                  themeChoices_{};
    QWidget*                       settingsViewport_{};
    QGridLayout*                   themeTiles_{};
    int                            themeTileColumns_{2};
    domain::AppearancePreferences  appearance_{};
    QLabel                         settingsSourceState_{&settingsPage_};
    ShellButton                    settingsSourceAction_{text("Local source unavailable"), &settingsPage_};
    QShortcut                      settingsShortcut_{QKeySequence{Qt::CTRL | Qt::Key_Comma}, this};
    HomeViewModel                  homeVM_;
    QueueViewModel                 queueVM_;
    FavoritesViewModel             favoritesVM_;
    HomeAction                     homeMode_{HomeAction::OpenFile};
    ShellButton                    homeAction_{this};
    QLabel                         heroKicker_{this};
    QLabel                         heroTitle_{this};
    QLabel                         heroDetail_{this};
    QLabel                         sourceState_{this};
    QLabel                         homeRecentLabel_{text("Recent plays"), this};
    QListWidget                    homeRecent_{this};
    std::uint64_t                  pageRequest_{};
    std::size_t                    pendingReads_{};
    std::optional<domain::TrackId> reselectTrack_;
    QBoxLayout*                    playerColumns_{};
    QBoxLayout*                    playerOptions_{};
    QHBoxLayout*                   playerActions_{};
    StageEntryButton               artworkEntry_{this};
    StageEntryButton               titleEntry_{this};
    QLabel                         title_{text("No track playing"), this};
    QLabel                         status_{text("Choose a file or play the bundled sample."), this};
    ShellButton                    playSample_{text("Play sample"), this};
    ShellButton                    open_{text("Open file…"), this};
    ShellButton                    toggle_{text("Disable local source"), this};
    const QFont                    originalFont_{font()};
    QLabel                         fontScaleLabel_{text("&Font size"), this};
    QComboBox                      fontScale_{this};
    QLabel                         fontScaleStatus_{this};
    QTimer                         fontPump_;
    ShellButton                    libraryButton_{text("Favorites and recent plays…"), this};
    QWidget                        libraryPage_{this};
    QWidget                        libraryControls_{&libraryPage_};
    QListWidget                    favorites_{&libraryControls_};
    QListWidget                    recentPlays_{&libraryControls_};
    QLabel                         recentLabel_{text("&Recent plays"), &libraryControls_};
    ShellButton                    addFavorite_{text("Add current track to favorites"), &libraryControls_};
    ShellButton                    removeFavorite_{text("Remove selected favorite"), &libraryControls_};
    QCheckBox                      recordHistory_{text("Record playback history"), &libraryControls_};
    ShellButton                    clearHistory_{text("Clear playback history…"), &libraryControls_};
    ShellButton                    playFavorite_{text("Play selected favorite"), &libraryControls_};
    ShellButton                    enqueueFavorite_{text("Add favorite to queue"), &libraryControls_};
    ShellButton                    reselectFavorite_{text("Choose replacement file…"), &libraryControls_};
    QLabel                         libraryStatus_{&libraryPage_};
    QTimer                         libraryPump_;
    ShellButton                    resumeSaved_{text("Resume saved playback"), this};
    ShellButton                    pause_{text("Pause"), this};
    ShellButton                    stop_{text("Stop playback"), this};
    QPushButton*                   returnFocus_{};
    QLabel                         time_{this};
    SeekSlider                     progress_{Qt::Horizontal, this};
    QShortcut                      openShortcut_{QKeySequence::Open, this};
    QFileDialog                    picker_{this, text("Open local FLAC and optional lyrics")};
    QTimer                         pump_;
    QWidget                        fullscreen_{this};
    ShellButton                    openFullscreen_{text("Full-screen playback"), this};
    ShellButton                    closeFullscreen_{text("Back to workspace"), &fullscreen_};
    QWidget                        stageBody_{&fullscreen_};
    QWidget                        stageContent_{&stageBody_};
    QWidget                        stageTrack_{&stageContent_};
    QLabel                         stageArtwork_{&stageTrack_};
    QWidget                        stageTrackDetails_{&stageTrack_};
    QLabel                         stageTrackTitle_{&stageTrackDetails_};
    QLabel                         stageTrackSource_{text("Local source"), &stageTrackDetails_};
    QBoxLayout*                    stageTrackLayout_{};
    QBoxLayout*                    stageContentLayout_{};
    QWidget                        stageLyrics_{&stageContent_};
    QLabel                         lyricsStatus_{&stageLyrics_};
    QListWidget                    lyricsList_{&stageLyrics_};
    ShellButton                    retryLyrics_{text("Retry lyrics"), &stageLyrics_};
    QFrame                         stageQueue_{&stageBody_};
    QLabel                         stageQueueCount_{text("Queue (0)"), &stageQueue_};
    QLabel                         stageQueueEmpty_{text("Queue is empty."), &stageQueue_};
    ShellButton                    closeStageQueue_{text("Close queue"), &stageQueue_};
    QListWidget                    stageQueueList_{&stageQueue_};
    ShellButton                    stageQueueAdd_{text("Add to queue…"), &stageQueue_};
    ShellButton                    stageQueueNext_{text("Play next…"), &stageQueue_};
    ShellButton                    stageQueuePlay_{text("Play selected"), &stageQueue_};
    ShellButton                    stageQueueRemove_{text("Remove selected"), &stageQueue_};
    ShellButton                    openQueue_{text("Queue"), this};
    QShortcut                      queueShortcut_{QKeySequence{Qt::CTRL | Qt::Key_L}, this};
    ShellButton                    lyricsSettings_{text("Lyrics settings…"), &fullscreen_};
    QCheckBox                      reduceStageMotion_{text("Reduce motion"), &fullscreen_};
    QWidget                        lyricsSettingsPanel_{&fullscreen_};
    ShellComboBox                  lyricsSize_{&lyricsSettingsPanel_};
    QWidget                        lyricsOffsetControls_{&lyricsSettingsPanel_};
    QLabel                         lyricsOffsetValue_{&lyricsOffsetControls_};
    QLabel                         lyricsOffsetStatus_{&lyricsOffsetControls_};
    ShellButton                    lyricsEarlier_{text("Earlier +100 ms"), &lyricsOffsetControls_};
    ShellButton                    lyricsLater_{text("Later −100 ms"), &lyricsOffsetControls_};
    ShellButton                    resetLyricsOffset_{text("Reset"), &lyricsOffsetControls_};
    QShortcut                      fullscreenShortcut_{QKeySequence{Qt::CTRL | Qt::SHIFT | Qt::Key_F}, this};
    QShortcut                      leaveFullscreenShortcut_{QKeySequence{Qt::Key_Escape}, this};
    QShortcut                      windowFullscreenShortcut_{QKeySequence{Qt::Key_F11}, this};
    QPointer<QWidget>              workspaceFocus_;
    QPointer<QWidget>              offsetFocus_;
    QTimer                         followLyrics_;
    QBrush                         lyricHighlightText_;
    QBrush                         lyricHighlightSurface_;
    std::uint64_t                  shownLyricsRevision_{};
    std::optional<std::size_t>     shownLine_;
    bool                           previewMoved_{};
    std::optional<bool>            sourceRequest_;
    bool                           retryDisable_{};
    bool                           closing_{};

    QWidget   optionsBar_{this};
    QComboBox repeat_{&optionsBar_};
    QCheckBox shuffle_{text("Shuffle"), &optionsBar_};
    QSlider   volume_{Qt::Horizontal, &optionsBar_};
    QCheckBox muted_{text("Mute"), &optionsBar_};

    QWidget                            queueSection_{this};
    QListWidget                        queueList_{&queueSection_};
    ShellButton                        addToQueue_{text("Add to queue…"), &queueSection_};
    ShellButton                        playNext_{text("Play next…"), &queueSection_};
    ShellButton                        playQueued_{text("Play selected"), &queueSection_};
    ShellButton                        removeQueued_{text("Remove selected"), &queueSection_};
    QLabel                             queueStatus_{this};
    ShellButton                        previous_{text("Previous"), this};
    ShellButton                        next_{text("Next"), this};
    std::optional<domain::QueueItemId> dragItem_;
    std::optional<app::QueueInsertion> queueInsertion_;
    std::unique_ptr<StageControls>     stageControls_;
};

LocalPlayback::LocalPlayback(arch::LocalPlaybackSession& session, LocalPlaybackVM& playback,
                             std::filesystem::path sample)
    : impl_{std::make_unique<Impl>(session, playback, std::move(sample))}
{
}

LocalPlayback::~LocalPlayback()
{
    try
    {
        static_cast<void>(shutdown());
    }
    catch (...)
    {
        /* en: CompositionRoot releases resources before propagating a shutdown exception.
 * zh_CN: 组合根在传播关停异常前已释放资源。
 */
    }
}

app::Status LocalPlayback::start()
{
    return impl_->start();
}

app::Status LocalPlayback::shutdown()
{
    return impl_->shutdown();
}

} /* namespace tone_ferry::ui::desktop */
