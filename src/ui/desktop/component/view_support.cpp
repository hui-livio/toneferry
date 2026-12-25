module;

#include <QAccessible>
#include <QApplication>
#include <QFile>
#include <QFrame>
#include <QGraphicsOpacityEffect>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPointer>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QStringListModel>
#include <QStyleOptionButton>
#include <QTimer>
#include <QVariantAnimation>
#include <FluentQt/components/basicinput/Button.h>
#include <FluentQt/components/collections/ListView.h>
#include <FluentQt/components/dialogs_flyouts/TeachingTip.h>
#include <FluentQt/components/foundation/MotionPolicy.h>
#include <FluentQt/components/foundation/ThemeRegistry.h>
#include <FluentQt/components/foundation/overlay/OverlayGeometry.h>
#include <FluentQt/components/layout/Card.h>
#include <FluentQt/components/menus_toolbars/Menu.h>
#include <FluentQt/components/status_info/ToolTip.h>
#include <FluentQt/components/textfields/Label.h>

module ToneFerry.UI.Desktop.ViewSupport;

import std;
import ToneFerry.Core.Domain;

namespace tone_ferry::ui::desktop::view_detail
{
namespace domain  = core::domain;
using ShellButton = fluent::basicinput::Button;

class AnchoredMenu final : public fluent::menus_toolbars::FluentMenu
{
public:
    AnchoredMenu(const QString& title, fluent::dialogs_flyouts::TeachingTip& popup)
        : FluentMenu{title, popup.contentHost()}, popup_{popup}
    {
        setWindowFlags(Qt::Widget);
        setFocusPolicy(Qt::StrongFocus);
    }

private:
    fluent::dialogs_flyouts::Popup& popup_;

    void keyPressEvent(QKeyEvent* event) override
    {
        /* en: Embedded FluentMenu only clears selection on Escape. Dismiss its host and restore focus.
           zh_CN: 嵌入式 FluentMenu 按 Esc 仅清除选中项，需关闭宿主弹层并恢复焦点。 */
        if (event->key() == Qt::Key_Escape)
        {
            popup_.closeWithReason(fluent::dialogs_flyouts::Popup::Escape);
            event->accept();
            return;
        }
        FluentMenu::keyPressEvent(event);
    }

    void update_card_mask()
    {
        /* en: TeachingTip owns the outline and tail. Clip the menu inside that outline so
           its own shadow cannot leak through the rounded corners or cross the tail base.
           zh_CN: 外框和箭头由 TeachingTip 绘制。菜单裁到外框内侧，避免自身阴影透出圆角或横穿箭头底部。 */
        const auto card{fluent::overlay::visibleCardRect(rect(), contentsMargins().left())};
        setMask(fluent::overlay::roundedRectRegion(card.adjusted(2, 2, -2, -2), themeRadius().overlay));
    }

    void resizeEvent(QResizeEvent* event) override
    {
        FluentMenu::resizeEvent(event);
        update_card_mask();
    }

    void showEvent(QShowEvent* event) override
    {
        FluentMenu::showEvent(event);
        /* en: Align the visible menu with the tip content host, excluding the menu shadow.
           zh_CN: 将可见菜单与提示卡内容区对齐，排除菜单阴影边距。 */
        const int offset{-contentsMargins().left()};
        move(offset, offset);
        /* en: Fluent-Qt 1.13.5 reveals the labels beyond the partially painted card.
           Finish only this menu's entrance before the first frame, leaving global motion intact.
           zh_CN: Fluent-Qt 1.13.5 在卡片展开完成前就绘制下方文字。
           仅让本菜单的入场在首帧前完成，不修改全局动效。 */
        if (auto* reveal{findChild<QVariantAnimation*>(QStringLiteral("fluentMenuEntranceAnimation"),
                                                       Qt::FindDirectChildrenOnly)};
            reveal && reveal->state() == QAbstractAnimation::Running)
            reveal->setCurrentTime(reveal->duration());
        update_card_mask();
    }
};

QMenu* make_anchored_menu(QWidget& window, QPushButton& anchor, std::function<QAction*(QMenu&)> prepare)
{
    /* en: Keep the menu on the window's backing store. A separate translucent Wayland
       popup can expose stale content when switching to the output's fractional scale.
       zh_CN: 菜单与主窗口共用绘制缓冲，避免独立透明弹窗在 Wayland 分数缩放时露出旧画面。 */
    using Popup = fluent::dialogs_flyouts::Popup;
    using Tip   = fluent::dialogs_flyouts::TeachingTip;
    auto* popup{new Tip{&window}};
    popup->setPreferredPlacement(Tip::Bottom);
    popup->setTailVisible(true);
    popup->setLightDismissEnabled(true);
    popup->setAnimationEnabled(false);
    popup->setLightDismissConsumesPress(true);
    /* en: The title search is a safe focus destination. Keep consuming outside presses on
       commands such as playback and removal, but let a single press enter the query.
       zh_CN: 标题栏搜索可安全接收焦点。点击播放、删除等命令仍只关闭菜单，点击搜索则直接进入输入框。 */
    popup->addLightDismissPassthrough(window.findChild<QWidget*>(QStringLiteral("desktopSearch")));
    popup->setDim(false);
    auto* menu{
        new AnchoredMenu{anchor.accessibleName(), *popup}
    };
    popup->setFocusProxy(menu);
    /* en: Keyboard navigation can move focus without an outside press. Close after the
       new target takes focus so Popup does not restore the previous anchor.
       zh_CN: 键盘导航不触发外部点击。等新目标获得焦点后再关闭，避免弹层将焦点还给原入口。 */
    QObject::connect(qApp, &QApplication::focusChanged, popup, [popup](QWidget* from, QWidget* to) {
        if (popup->isOpen() && from && popup->isAncestorOf(from) && to && to != popup && !popup->isAncestorOf(to))
            popup->close();
    });
    QObject::connect(menu, &QMenu::triggered, popup, &Popup::close);
    QObject::connect(&anchor, &QPushButton::clicked, menu, [&anchor, menu, popup, prepare = std::move(prepare)] {
        auto* initial{prepare(*menu)};
        menu->ensurePolished();
        menu->resize(menu->sizeHint());
        const auto card{fluent::overlay::visibleCardSize(menu->size(), menu->contentsMargins().left())};
        popup->setCardSize(card);
        popup->setPlacementMargin(menu->themeSpacing().gap.tight);
        popup->showAt(&anchor);
        menu->setActiveAction(initial);
    });
    return menu;
}

class RouteButton final : public QPushButton
{
public:
    using QPushButton::QPushButton;

private:
    void keyPressEvent(QKeyEvent* event) override
    {
        if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) &&
            (event->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier)
        {
            if (!event->isAutoRepeat())
                click();
            return;
        }
        QPushButton::keyPressEvent(event);
    }

    void initStyleOption(QStyleOptionButton* option) const override;
};

void RouteButton::initStyleOption(QStyleOptionButton* option) const
{
    QPushButton::initStyleOption(option);
    /* en: Fusion draws its own inner focus rectangle after Tab, independently of the stylesheet border.
       Change only the paint state: keep real focus and use the hover fill for keyboard traversal.
       zh_CN: Tab 后 Fusion 会在样式表边框内另画焦点矩形。只修改绘制状态，保留真实焦点，
       键盘经过未选中条目时沿用悬停底色。 */
    const bool keyboard{option->state.testFlag(QStyle::State_KeyboardFocusChange)};
    option->state.setFlag(QStyle::State_KeyboardFocusChange, false);
    if (!window()->property("accessibilityMode").toBool())
    {
        if (keyboard && hasFocus() && !isChecked())
            option->state |= QStyle::State_MouseOver;
        option->state.setFlag(QStyle::State_HasFocus, false);
    }
}

const QJsonObject& desktop_tokens()
{
    static const auto kTokens{[] {
        QFile file{QStringLiteral(":/toneferry/design/tokens/toneferry-tokens.json")};
        if (!file.open(QIODevice::ReadOnly))
            return QJsonObject{};
        return QJsonDocument::fromJson(file.readAll()).object();
    }()};
    return kTokens;
}

void bind_track_list(fluent::collections::ListView& view, QStringListModel& model, const QString& name)
{
    view.setModel(&model);
    view.setEditTriggers(QAbstractItemView::NoEditTriggers);
    view.setSelectionMode(fluent::collections::SelectionMode::Single);
    view.setAccessibleName(name);
    const auto syncIndicator{
        [&view] { view.setSelectedIndicatorAnimationEnabled(fluent::MotionPolicy::instance().shouldAnimate()); }};
    QObject::connect(&fluent::MotionPolicy::instance(), &fluent::MotionPolicy::modeChanged, &view, syncIndicator);
    syncIndicator();

    /* en: The SDK keeps the selection indicator when focus leaves. Change only the list
       stroke so keyboard focus stays distinct from the reading position across themes.
       zh_CN: SDK 在移焦后保留选中标记。仅切换列表边框颜色，让各主题下的键盘焦点与阅读位置可区分。 */
    static const auto kFocusColors{[] {
        const auto themes{desktop_tokens().value("themes").toObject()};
        const auto stroke{[&](const char* mode) {
            return QJsonObject{
                {"strokeDefault", themes.value(QLatin1StringView{mode}).toObject().value("focusRing")}
            };
        }};
        return QJsonObject{
            {"light",    stroke("light")       },
            {"dark",     stroke("dark")        },
            {"contrast", stroke("highContrast")}
        };
    }()};
    const auto        syncFocus{[widget = static_cast<QWidget*>(&view)](QWidget* from, QWidget* to) {
        if (widget != from && widget != to)
            return;
        /* en: QWidget clears focus after the Fluent base is destroyed, while the QObject
           connection still exists. Touch theme state only on a live ListView.
           zh_CN: QWidget 析构时才清除焦点，此时 Fluent 基类已销毁，QObject 连接却仍有效。
           仅在列表仍是完整的 ListView 时访问主题状态。 */
        if (auto* list{qobject_cast<fluent::collections::ListView*>(widget)})
        {
            if (widget == to)
                list->setThemeOverrides(kFocusColors);
            else
                list->clearThemeOverrides();
        }
    }};
    QObject::connect(qApp, &QApplication::focusChanged, &view, syncFocus);
}

QStringListModel& bind_track_lists(fluent::collections::ListView& first, const QString& name,
                                   fluent::collections::ListView* second)
{
    class TrackModel final : public QStringListModel
    {
    public:
        using QStringListModel::QStringListModel;

        Qt::ItemFlags flags(const QModelIndex& index) const override
        {
            /* en: NoEditTriggers alone leaves the input method active on editable items,
               which suppresses transport shortcuts reserved for non-editors.
               zh_CN: 仅关闭编辑触发器仍会为可编辑项启用输入法，导致只在非编辑区生效的播放快捷键被禁用。 */
            return QStringListModel::flags(index) & ~Qt::ItemIsEditable;
        }
    };

    auto* model{new TrackModel{&first}};
    bind_track_list(first, *model, name);
    if (second)
        bind_track_list(*second, *model, name);
    return *model;
}

RecentPlayRows::RecentPlayRows(fluent::collections::ListView& view)
    : view_{view}, model_{&bind_track_lists(view, text("Recent plays"))}
{
    /* en: Tab can leave a row unselected, or no current row at all after a route change.
       Expose a reading position on focus, without selecting anything during the reload.
       zh_CN: Tab 可能只定位当前行而未选中，切页回来后甚至没有当前行。
       等列表获焦后再向辅助技术标明阅读位置，重新加载期间不选中任何行。 */
    QObject::connect(qApp, &QApplication::focusChanged, &view, [&view](QWidget*, QWidget* focus) {
        if (focus == &view && !view.selectionModel()->hasSelection() && view.model()->rowCount() > 0)
            view.setSelectedIndex(std::max(0, view.currentIndex().row()));
    });
}

void RecentPlayRows::update(std::span<const domain::LocalLibraryTrack> tracks)
{
    /* en: Remember the selected identity before updating titles. Identical titles can hide a
       reorder, and removing a current row would otherwise select its neighbor.
       zh_CN: 更新标题前记住所选曲目标识。同名曲目可能换序，删除当前行还可能误选相邻行。 */
    const auto         current{view_.currentIndex()};
    std::optional<int> restore;
    /* en: Only a departed page has rows without track IDs. Restore their visibility while
       the list is still hidden, before resizing it for the incoming snapshot.
       zh_CN: 仅已离开的页面保留无曲目标识的行。趁列表仍隐藏时恢复各行可见性，再按新快照调整行数。 */
    if (ids_.empty() && model_->rowCount() > 0)
    {
        view_.selectionModel()->clear();
        for (int row{}; row < model_->rowCount(); ++row)
            view_.setRowHidden(row, false);
    }
    else if (current.isValid() && view_.selectionModel()->isSelected(current))
    {
        const auto id{ids_.at(static_cast<std::size_t>(current.row()))};
        const auto found{std::ranges::find(tracks, id, &domain::LocalLibraryTrack::track_)};
        if (found != tracks.end())
            restore = static_cast<int>(found - tracks.begin());
        if (restore != current.row())
            view_.selectionModel()->clear();
    }

    /* en: Keep existing model indexes valid for assistive technology. A full reset can leave
       cached accessible children pointing to invalid indexes after repeated reorders.
       zh_CN: 为辅助技术保留现有模型索引。反复换序时重置整个模型可能导致缓存的无障碍子项指向失效索引。 */
    const int count{static_cast<int>(tracks.size())};
    const int previous{model_->rowCount()};
    if (count < previous)
        model_->removeRows(count, previous - count);
    else if (count > previous)
        model_->insertRows(previous, count - previous);
    ids_.clear();
    ids_.reserve(tracks.size());
    for (const auto& track : tracks)
    {
        const auto index{model_->index(static_cast<int>(ids_.size()), 0)};
        const auto title{QString::fromStdString(track.title_)};
        ids_.push_back(track.track_);
        if (index.data().toString() != title)
            model_->setData(index, title);
    }
    if (restore && view_.currentIndex().row() != *restore)
        view_.setSelectedIndex(*restore);
}

void RecentPlayRows::leave_page()
{
    /* en: A stacked page remembers its last focused child even while hidden. Forget that
       child so showing the list on a later receipt cannot take focus from another control.
       zh_CN: 页面隐藏后仍记得上次聚焦的子控件。清除此记忆，避免回执重新显示列表时抢走其他控件的焦点。 */
    view_.clearFocus();
    view_.hide();
    view_.selectionModel()->clear();
    if (ids_.empty())
        return;

    /* en: Orca can query the previous focus after Qt has hidden its page. Removing rows
       invalidates their accessible objects. Qt derives each item's visibility from its
       own rectangle, so hiding only the parent leaves items marked as showing.
       zh_CN: Qt 隐藏页面后，Orca 仍可能查询原焦点，删除行会让对应的无障碍对象失效。
       Qt 根据每行自身的矩形判断可见性，仅隐藏父控件仍会将行标为可见。 */
    ids_.clear();
    for (int row{}; row < model_->rowCount(); ++row)
    {
        view_.setRowHidden(row, true);
        model_->setData(model_->index(row, 0), QString{});
    }
}

void set_tooltip(QWidget& target, const QString& message)
{
    /* en: Avoid restarting hover feedback on every clock update. The SDK reuses the attachment
       and synchronizes the widget's accessible help with the displayed text.
       zh_CN: 避免每次时钟更新都重启悬停反馈。SDK 复用已有提示，并同步控件帮助文本与显示内容。 */
    if (target.toolTip() != message)
        fluent::status_info::ToolTip::attach(&target, message);
}

void playback_icon(QPushButton& button, const char* name, bool active)
{
    auto&      control{dynamic_cast<ShellButton&>(button)};
    const bool primary{control.fluentStyle() == ShellButton::Accent};
    const auto palette{control.window()->property("playbackPalette").value<QPalette>()};
    const auto ink{!control.isEnabled() ? palette.placeholderText()
                   : primary            ? palette.highlightedText()
                   : active             ? palette.highlight()
                                        : palette.text()};
    const auto key{QString::fromLatin1(name) + ink.color().name()};
    if (control.property("playbackIcon").toString() == key)
        return;
    QFile   file{QStringLiteral(":/toneferry/assets/playback/%1.svg").arg(QString::fromLatin1(name))};
    QPixmap image;
    if (!file.open(QIODevice::ReadOnly) ||
        !image.loadFromData(file.readAll().replace("#000000", ink.color().name().toLatin1()), "SVG"))
        return;
    control.setProperty("playbackIcon", key);
    control.setIcon(QIcon{image});
    control.setFluentLayout(ShellButton::IconOnly);
    control.setIconSize(QSize{20, 20});
    if (primary)
        control.setCornerRadii(QMargins{20, 20, 20, 20});
    else
        control.setFluentStyle(ShellButton::Subtle);
    control.setFluentSize(ShellButton::Small);
    control.setMinimumSize(primary ? QSize{40, 40} : QSize{36, 36});
    control.setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    if (control.toolTip().isEmpty())
        set_tooltip(control, control.text());
}

void accent_button(ShellButton& button, bool primary)
{
    button.setFluentStyle(primary ? ShellButton::Accent : ShellButton::Standard);
    button.setProperty("toneferryAccent", primary);
}

void scale_window_font(QWidget& window, const QFont& baseline, int percent)
{
    /* en: Always scale the original point or pixel size, not the previous selection.
     * zh_CN: 始终按初始点数或像素字号换算，不在上次选择的字号上叠加。
     */
    const auto ratio{percent / 100.0};
    auto       scaled{baseline};
    if (baseline.pixelSize() > 0)
    {
        scaled.setPixelSize(qRound(baseline.pixelSize() * ratio));
    }
    else
    {
        scaled.setPointSizeF(baseline.pointSizeF() * ratio);
    }
    window.setFont(scaled);
    /* en: Fluent text roles use pixel tokens, not the inherited Qt point size. Apply the same
       absolute scale to each baseline once, then refresh the current theme without switching modes.
       zh_CN: Fluent 文字角色按像素 Token 而非继承的 Qt 点数计算。两个基准分别只缩放一次，
       刷新当前主题时不切换明暗模式。 */
    auto& registry{fluent::ThemeRegistry::instance()};
    if (!qFuzzyCompare(registry.fontScale(), ratio))
    {
        registry.setFontScale(ratio);
        fluent::FluentElement::refreshTheme();
    }
}

void refresh_control_fonts(QWidget& window, QWidget& stage)
{
    /* en: Apply the user's scale explicitly to controls that resolve their own fonts from the active style.
       zh_CN: 对由当前样式自行解析字体的控件显式应用用户字号。 */
    for (auto* button : window.findChildren<ShellButton*>())
        button->setFont(window.font());
    for (auto* label : stage.findChildren<QLabel*>())
        if (label->metaObject() == &QLabel::staticMetaObject && !label->property("toneferryHeadingScale").isValid())
            label->setFont(window.font());
    for (auto* label : window.findChildren<QLabel*>())
    {
        const auto scale{label->property("toneferryHeadingScale").toDouble()};
        if (scale <= 0)
            continue;
        auto heading{window.font()};
        heading.setBold(true);
        if (window.font().pixelSize() > 0)
            heading.setPixelSize(qRound(window.font().pixelSize() * scale));
        else if (window.font().pointSizeF() > 0)
            heading.setPointSizeF(window.font().pointSizeF() * scale);
        label->setFont(heading);
    }
    /* en: Hidden menus can receive Fluent's batched refresh too late for popup positioning.
       Resolve their roles before the very first sizeHint() and action layout at this scale.
       zh_CN: 隐藏菜单可能在弹出定位后才收到 Fluent 的批量刷新；在首次测量和排布菜单项前更新字体角色。 */
    for (auto* menu : window.findChildren<fluent::menus_toolbars::FluentMenu*>())
        menu->onThemeUpdated();
}

QPalette apply_desktop_theme(QWidget& window, const QString& name, bool stageVisible)
{
    const auto& tokens{desktop_tokens()};
    const auto  theme{tokens.value(QStringLiteral("themes")).toObject().value(name).toObject()};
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
    const auto brand{color("accent")};
    const auto onAccent{color("onAccent")};
    palette.setColor(QPalette::Window, background);
    palette.setColor(QPalette::Base, surface);
    palette.setColor(QPalette::AlternateBase, elevated);
    palette.setColor(QPalette::Button, surface);
    palette.setColor(QPalette::WindowText, foreground);
    palette.setColor(QPalette::Text, foreground);
    palette.setColor(QPalette::PlaceholderText, secondary);
    palette.setColor(QPalette::ButtonText, foreground);
    palette.setColor(QPalette::Highlight, accent);
    palette.setColor(QPalette::HighlightedText, onAccent);
    palette.setColor(QPalette::Link, accent);
    palette.setColor(QPalette::Disabled, QPalette::Text, secondary);
    palette.setColor(QPalette::Disabled, QPalette::WindowText, secondary);
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, secondary);
    window.setPalette(palette);
    const auto mode{name == QStringLiteral("highContrast") ? fluent::FluentElement::HighContrast
                    : name == QStringLiteral("dark")       ? fluent::FluentElement::Dark
                                                           : fluent::FluentElement::Light};
    auto&      registry{fluent::ThemeRegistry::instance()};
    auto       colors{registry.colors(mode)};
    /* en: Fluent paints the caption strip and the outer frame with bgCanvas. The workspace
       owns its separate background via the scoped rule below.
       zh_CN: Fluent 以 bgCanvas 绘制窗口控制区和外框，工作区通过下方限定选择器单独设置背景。 */
    colors.bgCanvas = surface;
    colors.bgLayer = colors.bgSolid = surface;
    colors.controlDefault           = surface;
    colors.controlSecondary = colors.controlTertiary = elevated;
    colors.strokeDefault = colors.strokeCard = colors.strokeDivider = border;
    colors.strokeStrong                                             = secondary;
    colors.strokeFocusOuter                                         = focus;
    colors.textPrimary                                              = foreground;
    colors.textSecondary = colors.textTertiary = secondary;
    /* en: Pair the disabled text and fill with ToneFerry tokens rather than mixing in Fluent defaults.
       zh_CN: 禁用态文字和底色成对使用 ToneFerry token，不混用 Fluent 默认配色。 */
    colors.textDisabled      = secondary;
    colors.controlDisabled   = elevated;
    colors.textAccentPrimary = colors.accentDefault = colors.accentSecondary = colors.accentTertiary = accent;
    colors.textOnAccent                                                                              = onAccent;
    colors.subtleSecondary                                                                           = elevated;
    registry.setColors(mode, colors);
    fluent::FluentElement::setTheme(mode);
    /* en: The selected rail uses a 10% brand tint, not the neutral hover surface. Keep
       the darker accentText role for labels and the solid indicator independent of the tint.
       zh_CN: 选中导航使用 10% 品牌色而非中性悬停底色；文字沿用较深的强调文字色，标记条保持实色。 */
    const auto overSurface{[&](QColor ink, float opacity) {
        return QColor::fromRgbF(std::lerp(surface.redF(), ink.redF(), opacity),
                                std::lerp(surface.greenF(), ink.greenF(), opacity),
                                std::lerp(surface.blueF(), ink.blueF(), opacity));
    }};
    const auto tint{overSurface(brand, 0.1f)};
    const auto track{mode == fluent::FluentElement::HighContrast ? border : overSurface(secondary, 0.32f)};
    auto       style{
        QStringLiteral(
            "QFrame#shellHeader { background:%1; border:0; }"
            "QFrame#workspaceNavigation { background:%1; border:0; border-right:1px solid %2; }"
            "QFrame#playbackControls { background:%1; border:0; border-top:1px solid %2; }"
            "QTabWidget#localRoutes::pane { border:0; }"
            "QListWidget[toneferryFallback=\"true\"] { background:%1; border:1px solid %2; border-radius:8px; }"
            "QListWidget[toneferryFallback=\"true\"]::item { padding:5px 8px; }"
            "QLabel[toneferryHeroArtwork=\"true\"] { background:%3; border-radius:16px; }"
            "QFrame[toneferryThemeTile=\"true\"] { background:%3; border:2px solid %6; border-radius:10px; }"
            "QFrame[toneferryThemeTile=\"true\"]:hover { background:%1; }"
            "QFrame[toneferryThemeTile=\"true\"][toneferrySelected=\"true\"] { border-color:%4; }"
            "QFrame[toneferryThemeTile=\"true\"][toneferryFocused=\"true\"] { border-color:%5; }"
            "QWidget#fullscreenPlayback { border:2px solid transparent; }"
            "QWidget#fullscreenPlayback[toneferryFocused=\"true\"]:focus { border-color:%5; }"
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
            "QPushButton[toneferryRoute=\"true\"] { text-align:left; min-height:20px; padding:8px 12px; "
            "border-radius:8px; border:1px solid transparent; }"
            "QFrame#workspaceNavigation QPushButton[toneferryRoute=\"true\"] { padding-right:5px; }"
            "QFrame#workspaceNavigation QPushButton[compactRoute=\"true\"] { text-align:center; padding:8px 0; }"
            "QPushButton[toneferryRoute=\"true\"]:hover { background:%3; }")
            .arg(surface.name(), border.name(), elevated.name(), accent.name(), focus.name(), secondary.name())};
    /* en: Style sheets paint native Qt controls with their own palette roles, including after a theme switch.
       zh_CN: 样式表用明确的调色板角色绘制原生 Qt 控件，切换主题后也保持可读。 */
    style +=
        QStringLiteral(
            "QWidget#localPlaybackWindow, QWidget#workspaceCanvas, QWidget#homeContent, QWidget#lyricsSettingsContent, "
            "QWidget#libraryContent, "
            "QWidget#settingsContent { "
            "background:%1; }"
            "QLabel[toneferryFallback=\"true\"], "
            "QListWidget[toneferryFallback=\"true\"] { color:%2; }"
            "QLabel[toneferryMuted=\"true\"] { color:%3; }"
            "QComboBox[toneferryFallback=\"true\"] { color:%2; background:%5; border:1px solid %6; border-radius:6px; "
            "padding:4px 22px 4px 8px; }"
            "QComboBox[toneferryFallback=\"true\"] QAbstractItemView { color:%2; background:%5; "
            "selection-background-color:%4; selection-color:%7; "
            "}"
            "QComboBox[toneferryFallback=\"true\"]:focus { border:1px solid %8; }"
            "QComboBox[toneferryFallback=\"true\"]:disabled { "
            "color:%3; }")
            .arg(background.name(), foreground.name(), secondary.name(), accent.name(), surface.name(), border.name(),
                 onAccent.name(), focus.name());
    style +=
        QStringLiteral(
            "QPushButton[toneferryRoute=\"true\"] { color:%1; }"
            "QPushButton[toneferryRoute=\"true\"]:checked { background:transparent; color:%4; }"
            "QListView#homeRecentPlays, QListView#localRecentPlays { selection-background-color:%2; "
            "selection-color:%4; }"
            "QFrame#routeSelectionFill { background:%2; border:0; border-radius:8px; }"
            "QFrame#routeSelectionIndicator { background:%3; border:0; border-radius:1px; }"
            "QWidget#localPlaybackWindow[accessibilityMode=\"true\"] QPushButton[toneferryRoute=\"true\"]:focus { "
            "border:2px solid %5; }"
            "QSlider[toneferryFallback=\"true\"]::groove:horizontal { height:4px; background:%6; border-radius:2px; }"
            "QSlider[toneferryFallback=\"true\"]::sub-page:horizontal { background:%3; border-radius:2px; }"
            "QSlider[toneferryFallback=\"true\"]::handle:horizontal { width:12px; margin:-5px 0; border-radius:7px; "
            "background:%4; border:1px "
            "solid %4; }"
            "QSlider[toneferryFallback=\"true\"]::handle:horizontal:focus { border:1px solid %5; }"
            "QSlider[toneferryFallback=\"true\"]::handle:horizontal:disabled { background:%1; border-color:%1; }")
            .arg(secondary.name(), tint.name(), brand.name(), accent.name(), focus.name(), track.name());
    if (stageVisible)
    {
        /* en: The dedicated stage tokens describe the dark artwork. Light and contrast modes
           retain their own readable text, surface and marker colors.
           zh_CN: 独立舞台令牌对应深色稿，浅色和高对比模式沿用各自的文字、表面及标记颜色。 */
        const bool dark{mode == fluent::FluentElement::Dark};
        const auto stage{tokens.value(QStringLiteral("stage")).toObject()};
        const auto stageColor{[&](const char* role, const QColor& fallback) {
            return dark ? stage.value(QLatin1StringView{role}).toString(fallback.name()) : fallback.name();
        }};
        const auto base{stageColor("background", background)};
        style += QStringLiteral("QWidget#fullscreenPlayback { background:%1; }"
                                "QLabel#fullscreenTrackTitle { color:%2; }"
                                "QListWidget#fullscreenLyrics { color:%3; }"
                                "QFrame#playbackControls { background:%4; }")
                     .arg(base, stageColor("lyricsPrimary", foreground), stageColor("lyricsSecondary", secondary),
                          dark ? base : surface.name());
        palette.setColor(QPalette::Highlight, QColor{stageColor("lyricsHighlight", accent)});
    }
    /* en: Fluent and QSS can repolish the window palette. Keep the resolved token colors for SVG updates.
       zh_CN: Fluent 和 QSS 可能重新设置窗口调色板，保留解析后的令牌颜色供 SVG 更新使用。 */
    window.setProperty("playbackPalette", palette);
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

void announce_status(QLabel& label, const QString& message)
{
    label.setText(message);
    QAccessibleAnnouncementEvent announcement{&label, message};
    QAccessible::updateAccessibility(&announcement);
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
    if (messageKey == "audio.flac_pcm_format_unsupported")
        return text("Unsupported audio format. Choose a 16-bit mono or stereo FLAC file.");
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

QPushButton* make_route_button(const QString& title, QWidget* parent)
{
    return new RouteButton{title, parent};
}

QFrame* card(QWidget* parent)
{
    return new fluent::layout::Card{parent};
}

QLabel* section_title(const QString& title, QWidget* parent, bool large)
{
    auto* label{
        new fluent::textfields::Label{title, parent}
    };
    label->setFluentTypography(large ? Typography::FontRole::Title : Typography::FontRole::Subtitle);
    label->setTextColorRole(fluent::textfields::Label::TextColorRole::Primary);
    return label;
}

void set_frame_state(QWidget& frame, const char* property, bool value)
{
    frame.setProperty(property, value);
    frame.style()->unpolish(&frame);
    frame.style()->polish(&frame);
    frame.update();
}

class StageFade final : public QObject, public StageControls, private QAccessible::ActivationObserver
{
public:
    /** en: On the UI thread, borrow the window and its widgets until destruction; any visible panel blocks fading.
         * zh_CN: 在界面线程借用窗口及其控件直至析构；任一面板可见时阻止淡出。 */
    StageFade(QWidget& owner, QWidget& slot, QWidget& frame, QWidget& stage, std::array<QWidget*, 3> panels,
              QPushButton& reduceMotion);

    ~StageFade() override;

    void set_active(bool active) override;

    void keep_for_status(bool keep) override;

    /** en: Apply the committed app preference on the UI thread, without changing system accessibility.
         * zh_CN: 在界面线程应用已提交的应用偏好，不修改系统无障碍状态。 */
    void set_accessibility_mode(bool enabled) override;

private:
    void accessibilityActiveChanged(bool active) override;

    bool belongs(const QWidget* child) const;

    bool pinned() const;

    bool eventFilter(QObject* target, QEvent* event) override;

    void reveal();

    void activity();

    void begin_fade();

    QWidget&                owner_;
    QWidget&                slot_;
    QWidget&                frame_;
    QWidget&                stage_;
    std::array<QWidget*, 3> panels_;
    const QPushButton&      reduceMotion_;
    QGraphicsOpacityEffect* effect_{new QGraphicsOpacityEffect{&frame_}};
    QPropertyAnimation      fade_{effect_, "opacity"};
    QTimer                  idle_{this};
    bool                    active_{};
    bool                    statusPinned_{};
    bool                    accessibilityActive_{};
    bool                    accessibilityMode_{};
};

StageFade::StageFade(QWidget& owner, QWidget& slot, QWidget& frame, QWidget& stage, std::array<QWidget*, 3> panels,
                     QPushButton& reduceMotion)
    : QObject{&owner}, owner_{owner}, slot_{slot}, frame_{frame}, stage_{stage}, panels_{panels},
      reduceMotion_{reduceMotion}
{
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
    connect(&reduceMotion_, &QPushButton::toggled, this, [this] { activity(); });
    connect(&fluent::MotionPolicy::instance(), &fluent::MotionPolicy::modeChanged, this, [this] { activity(); });
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget* from, QWidget* to) {
        if (belongs(from) || belongs(to))
            activity();
    });
    QAccessible::installActivationObserver(this);
    qApp->installEventFilter(this);
}

StageFade::~StageFade()
{
    qApp->removeEventFilter(this);
    QAccessible::removeActivationObserver(this);
}

void StageFade::set_active(bool active)
{
    active_ = active;
    activity();
}

void StageFade::keep_for_status(bool keep)
{
    if (std::exchange(statusPinned_, keep) != keep)
        activity();
}

void StageFade::set_accessibility_mode(bool enabled)
{
    if (std::exchange(accessibilityMode_, enabled) != enabled)
        activity();
}

void StageFade::accessibilityActiveChanged(bool active)
{
    QMetaObject::invokeMethod(this, [this, active] {
        accessibilityActive_ = active;
        activity();
    });
}

bool StageFade::belongs(const QWidget* child) const
{
    for (auto* widget = child; widget; widget = widget->parentWidget())
        if (widget == &owner_)
            return true;
    return false;
}

bool StageFade::pinned() const
{
    const auto* focus{QApplication::focusWidget()};
    return statusPinned_ || reduceMotion_.isChecked() || !fluent::MotionPolicy::instance().shouldAnimate() ||
           accessibilityMode_ || accessibilityActive_ || QAccessible::isActive() ||
           frame_.style()->styleHint(QStyle::SH_Widget_Animation_Duration, nullptr, &frame_) == 0 || focus == &frame_ ||
           (focus && frame_.isAncestorOf(focus)) ||
           std::ranges::any_of(panels_, [](const QWidget* panel) { return panel->isVisible(); }) ||
           belongs(QApplication::activePopupWidget()) || belongs(QApplication::activeModalWidget());
}

bool StageFade::eventFilter(QObject* target, QEvent* event)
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

void StageFade::reveal()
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

void StageFade::activity()
{
    idle_.stop();
    reveal();
    if (active_ && !pinned())
        idle_.start();
}

void StageFade::begin_fade()
{
    if (!active_ || pinned())
        return;
    effect_->setEnabled(true);
    fade_.setDuration(fluent::MotionPolicy::instance().resolvedDuration(150));
    fade_.setStartValue(1.0);
    fade_.setEndValue(0.0);
    fade_.start();
}

std::unique_ptr<StageControls> make_stage_controls(QWidget& owner, QWidget& slot, QWidget& frame, QWidget& stage,
                                                   std::array<QWidget*, 3> panels, QPushButton& reduceMotion)
{
    return std::make_unique<StageFade>(owner, slot, frame, stage, panels, reduceMotion);
}

} /* namespace tone_ferry::ui::desktop::view_detail */
