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
import ToneFerry.Platform.Arch.LocalPlaybackSession;
import ToneFerry.UI.Desktop.LocalLibraryService;

#include "local_playback_view.hpp"

namespace tone_ferry::ui::desktop::view_detail
{
void accent_button(ShellButton& button, bool primary)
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
    /* en: Pair the disabled text and fill with ToneFerry tokens rather than mixing in Fluent defaults.
       zh_CN: 禁用态文字和底色成对使用 ToneFerry token，不混用 Fluent 默认配色。 */
    colors.textDisabled      = secondary;
    colors.controlDisabled   = elevated;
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
            "QWidget#fullscreenPlayback { border:2px solid transparent; }"
            "QWidget#fullscreenPlayback:focus { border-color:%5; }"
            "QListWidget#fullscreenLyrics { border:0; background:transparent; }"
            "QListWidget#fullscreenLyrics::item { padding:8px 12px; }"
            "QListWidget#fullscreenLyrics:focus { border:1px solid %5; }"
            "QFrame#playbackArtwork { background:%3; border:1px solid %2; border-radius:8px; }"
            "QFrame[toneferrySettingsFocus=\"true\"] { border:1px solid %6; padding:1px; border-radius:8px; }"
            "QFrame[toneferrySettingsFocus=\"true\"][toneferryFocused=\"true\"] { border:2px solid %5; padding:0; }"
            "QFrame[toneferryStageEntry=\"true\"] { border:2px solid transparent; border-radius:8px; }"
            "QFrame[toneferryStageEntry=\"true\"][toneferryFocused=\"true\"] { border-color:%5; }"
            "QLabel#fullscreenArtwork { background:%3; border:1px solid %2; border-radius:16px; }"
            "QFrame#fullscreenQueuePanel, QFrame#fullscreenSourcePanel { background:%3; border:1px solid %6; "
            "border-radius:12px; }"
            "QPushButton[toneferryRoute=\"true\"] { text-align:left; padding:8px 12px; border-radius:8px; border:1px "
            "solid transparent; }"
            "QFrame#workspaceNavigation QPushButton { padding:8px 5px; }"
            "QPushButton[toneferryRoute=\"true\"]:checked { background:%3; border-left:3px solid %4; }"
            "QPushButton[toneferryRoute=\"true\"]:hover { background:%3; }"
            "QPushButton[toneferryRoute=\"true\"]:focus { border:2px solid %5; }")
            .arg(surface.name(), border.name(), elevated.name(), accent.name(), focus.name(), secondary.name())};
#ifndef TONE_FERRY_USE_FLUENT_QT
    style += QStringLiteral("QPushButton[toneferryAccent=\"true\"]:enabled { background:%1; color:%2; border:1px solid "
                            "%1; border-radius:8px; padding:7px 14px; }"
                            "QPushButton[toneferryAccent=\"true\"]:focus { border:2px solid %3; }")
                 .arg(accent.name(), onAccent.name(), focus.name());
    /* en: A stylesheet-painted settings frame can make Fusion disregard the disabled palette on its button.
       zh_CN: 设置外框由样式表绘制时，Fusion 可能忽略内部按钮的禁用态调色板。 */
    style += QStringLiteral("QFrame[toneferrySettingsFocus=\"true\"] QPushButton:disabled { color:%1; background:%2; "
                            "border:1px solid %3; border-radius:6px; }")
                 .arg(secondary.name(), elevated.name(), border.name());
#endif
    /* en: Style sheets paint native Qt controls with their own palette roles, including after a theme switch.
       zh_CN: 样式表用明确的调色板角色绘制原生 Qt 控件，切换主题后也保持可读。 */
    style +=
        QStringLiteral(
            "QWidget#localPlaybackWindow, QWidget#workspaceCanvas, QWidget#homeContent, QWidget#lyricsSettingsContent, "
            "QWidget#libraryContent, "
            "QWidget#settingsContent { "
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

QString playback_error(domain::ErrorCode code, std::string_view messageKey, bool canRestartSaved)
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

bool ThemeChoice::hitButton(const QPoint& position) const
{
    return rect().contains(position);
}

QSize StageEntryButton::sizeHint() const
{
    return layout() ? layout()->totalSizeHint().expandedTo(QSize{40, 24}) : ShellButton::sizeHint();
}

QSize StageEntryButton::minimumSizeHint() const
{
    return layout() ? layout()->totalMinimumSize().expandedTo(QSize{40, 24}) : ShellButton::minimumSizeHint();
}

StageControls::StageControls(QWidget& owner, QWidget& slot, QWidget& frame, QWidget& stage,
                             std::array<QWidget*, 3> panels, QCheckBox& reduceMotion)
    : QObject{&owner}, owner_{owner}, slot_{slot}, frame_{frame}, stage_{stage}, panels_{panels},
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

StageControls::~StageControls()
{
    qApp->removeEventFilter(this);
    QAccessible::removeActivationObserver(this);
}

void StageControls::set_active(bool active)
{
    active_ = active;
    activity();
}

void StageControls::keep_for_status(bool keep)
{
    if (std::exchange(statusPinned_, keep) != keep)
        activity();
}

void StageControls::accessibilityActiveChanged(bool active)
{
    QMetaObject::invokeMethod(this, [this, active] {
        accessibilityActive_ = active;
        activity();
    });
}

bool StageControls::belongs(const QWidget* child) const
{
    for (auto* widget = child; widget; widget = widget->parentWidget())
        if (widget == &owner_)
            return true;
    return false;
}

bool StageControls::pinned() const
{
    const auto* focus{QApplication::focusWidget()};
    return statusPinned_ || reduceMotion_.isChecked() || accessibilityActive_ || QAccessible::isActive() ||
           frame_.style()->styleHint(QStyle::SH_Widget_Animation_Duration, nullptr, &frame_) == 0 || focus == &frame_ ||
           (focus && frame_.isAncestorOf(focus)) ||
           std::ranges::any_of(panels_, [](const QWidget* panel) { return panel->isVisible(); }) ||
           belongs(QApplication::activePopupWidget()) || belongs(QApplication::activeModalWidget());
}

bool StageControls::eventFilter(QObject* target, QEvent* event)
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
            if (widget == &owner_ || widget == &frame_ || std::ranges::contains(panels_, widget) || widget->isWindow())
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

void StageControls::reveal()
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

void StageControls::activity()
{
    idle_.stop();
    reveal();
    if (active_ && !pinned())
        idle_.start();
}

void StageControls::begin_fade()
{
    if (!active_ || pinned())
        return;
    effect_->setEnabled(true);
    fade_.setDuration(150);
    fade_.setStartValue(1.0);
    fade_.setEndValue(0.0);
    fade_.start();
}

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

} /* namespace tone_ferry::ui::desktop::view_detail */
