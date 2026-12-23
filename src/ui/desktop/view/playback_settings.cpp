module;

#include <QAccessible>
#include <QAction>
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonObject>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollArea>
#include <QShortcut>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <FluentQt/components/basicinput/Button.h>
#include <FluentQt/components/basicinput/CheckBox.h>
#include <FluentQt/components/basicinput/ComboBox.h>
#include <FluentQt/components/basicinput/RadioButton.h>
#include <FluentQt/components/basicinput/ToggleSwitch.h>
#include <FluentQt/components/layout/Divider.h>
#include <FluentQt/components/layout/SettingGroup.h>
#include <FluentQt/components/scrolling/ScrollBar.h>
#include <FluentQt/components/textfields/Label.h>

module ToneFerry.UI.Desktop.SettingsPage;

import :AppMenu;
import :DevicePicker;
import :ThemeTile;
import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.UI.Desktop.LocalRoutes;
import ToneFerry.UI.Desktop.ViewSupport;
import ToneFerry.UI.Desktop.RouteNavigation;
import ToneFerry.Platform.Arch.LocalPlaybackSession;

namespace tone_ferry::ui::desktop::view_detail
{
namespace
{
namespace app    = core::application;
namespace domain = core::domain;

class SettingsView final : public QWidget, public SettingsPage
{
public:
    explicit SettingsView(SettingsHost host) : QWidget{&host.window_}, host_{std::move(host)}
    {
    }

    ~SettingsView() override
    {
        /* en: A child can lose focus when its owner is destroyed. Detach before the member
           widgets start to disappear, including when setup stopped partway through.
           zh_CN: 销毁宿主可能令子控件失焦。成员控件开始销毁前移除过滤器，含初始化中断的情况。 */
        deviceGuidance_.removeEventFilter(this);
        if (settingsViewport_)
            settingsViewport_->removeEventFilter(this);
        if (themeChoices_)
            for (auto* button : themeChoices_->buttons())
                button->removeEventFilter(this);
    }

    QWidget& widget() override
    {
        return *this;
    }

    void setup_settings() override;
    void set_startup(bool started, bool canEditScale) override;
    void stop() override;
    void open_settings(int category) override;
    void refresh_device_settings() override;
    void refresh_diagnostics() override;

    void set_bus_availability(bool forwarding, bool media) override
    {
        if (closing_)
            return;
        busWarning_.setText(
            !forwarding && !media
                ? text("File forwarding and media controls are unavailable. Check the desktop session bus.")
            : !media
                ? text("Media controls are unavailable. Check for another MPRIS player using this application name.")
            : !forwarding ? text("File forwarding is unavailable. Check for another ToneFerry instance.")
                          : QString{});
        busWarning_.setVisible(!forwarding || !media);
    }

    void refresh_settings_source() override;
    void apply_appearance(domain::AppearancePreferences committed) override;
    void choose_theme(int index) override;
    void sync_motion(bool disabled) override;
    void apply_caption_color(const QColor& foreground) override;
    void update_settings_fonts() override;
    void apply_font_scale(int percent) override;
    void save_font_scale(int percent) override;

private:
    bool eventFilter(QObject* target, QEvent* event) override;
    static QFrame* settings_focus_frame(QWidget& control, QWidget* parent);
    void arrange_theme_tiles(int viewportWidth);
    void show_settings_category(int index);
    void setup_device_settings();
    void setup_diagnostics();
    void show_diagnostic_feedback(const QString& message);
    void check_storage();
    void set_appearance_busy(bool busy);
    void save_appearance(domain::AppearancePreferences requested);

    SettingsHost                     host_;
    SettingsViewModel                settingsVM_;
    domain::AppearancePreferences    appearance_{};
    bool                             startupSucceeded_{};
    bool                             closing_{};
    std::unique_ptr<RouteNavigation> categoryNavigation_;
    QStackedWidget                   settingsCategories_{this};
    std::array<QPushButton*, 4>      categories_{
        make_route_button(text("Appearance"), this), make_route_button(text("Sources"), this),
        make_route_button(text("Devices"), this), make_route_button(text("Diagnostics"), this)};
    DevicePicker                      devicePicker_{this, host_.pollIfIdle_, [this] { refresh_device_settings(); }};
    fluent::textfields::Label         deviceName_{this};
    fluent::textfields::Label         deviceDetails_{this};
    fluent::textfields::Label         deviceGuidance_{this};
    QLabel                            diagnosticVersion_{this};
    QLabel                            diagnosticSource_{this};
    QLabel                            diagnosticOutput_{this};
    QLabel                            diagnosticStorage_{this};
    fluent::textfields::Label         busWarning_{this};
    QLabel                            diagnosticFeedback_{this};
    fluent::basicinput::Button        checkStorage_{text("Check local storage"), this};
    fluent::basicinput::Button        copyDiagnostics_{text("Copy summary"), this};
    QTimer                            revealDevice_;
    QTimer                            diagnosticsPump_;
    QTimer                            fontPump_;
    fluent::basicinput::ComboBox      settingsFontScale_{this};
    fluent::textfields::Label         settingsFontStatus_{this};
    fluent::basicinput::ToggleSwitch* animationSwitch_{};
    fluent::basicinput::CheckBox      followMotion_{text("Follow system"), this};
    fluent::basicinput::ToggleSwitch* accessibilitySwitch_{};
    QPointer<QWidget>                 appearanceFocus_;
    fluent::textfields::Label         appearanceStatus_{this};
    QButtonGroup*                     themeChoices_{};
    QWidget*                          settingsViewport_{};
    QGridLayout*                      themeTiles_{};
    int                               themeTileColumns_{2};
    fluent::textfields::Label         settingsSourceState_{this};
    fluent::basicinput::Button        settingsSourceAction_{text("Local source unavailable"), this};
    QShortcut                         settingsShortcut_{QKeySequence{Qt::CTRL | Qt::Key_Comma}, &host_.window_};
};

void SettingsView::set_startup(bool started, bool canEditScale)
{
    startupSucceeded_ = started;
    /* en: An unsuccessful start leaves the settings page in local preview mode.
       Keep the home selector and persistent commands under the host's normal gates.
       zh_CN: 启动失败时设置页仅提供本次预览。首页字号和持久化命令仍由宿主按原条件控制。 */
    settingsFontScale_.setEnabled(!started || canEditScale);
    accessibilitySwitch_->setEnabled(!started || canEditScale);
    if (!started || !host_.session_.appearance())
    {
        appearanceStatus_.setText(text("Preview only. Appearance changes will not be saved."));
        appearanceStatus_.show();
    }
    if (!started)
        diagnosticStorage_.setText(text("Local storage: Check unavailable in this session"));
}

void SettingsView::stop()
{
    if (closing_)
        return;
    /* en: Close admission before the host drains accepted settings and health-check callbacks.
       zh_CN: 宿主排空已受理的设置和健康检查回执之前，先关闭页面的操作入口。 */
    closing_ = true;
    devicePicker_.stop();
    settingsShortcut_.setEnabled(false);
    appearanceFocus_.clear();
    fontPump_.stop();
    diagnosticsPump_.stop();
    checkStorage_.setEnabled(false);
    copyDiagnostics_.setEnabled(false);
    settingsSourceAction_.setEnabled(false);
    set_appearance_busy(false);
}

bool SettingsView::eventFilter(QObject* target, QEvent* event)
{
    if (target == &deviceGuidance_ && (event->type() == QEvent::Move || event->type() == QEvent::Resize))
        revealDevice_.start();
    if (target == settingsViewport_ && event->type() == QEvent::Resize)
        arrange_theme_tiles(settingsViewport_->width());
    if (event->type() == QEvent::FocusIn || event->type() == QEvent::FocusOut)
        if (auto* radio{qobject_cast<QRadioButton*>(target)}; radio && radio->group() == themeChoices_)
            set_frame_state(*radio->parentWidget(), "toneferryFocused", event->type() == QEvent::FocusIn);
    return QWidget::eventFilter(target, event);
}

QFrame* SettingsView::settings_focus_frame(QWidget& control, QWidget* parent)
{
    /* en: Reserve the ring outside native and Fluent painting so focus never resizes the control.
       zh_CN: 在原生和 Fluent 绘制区域外预留焦点环，避免聚焦时控件尺寸变化。 */
    auto* frame{new QFrame{parent}};
    frame->setProperty("toneferrySettingsFocus", true);
    frame->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Maximum);
    auto* layout{new QHBoxLayout{frame}};
    layout->setContentsMargins(1, 1, 1, 1);
    layout->addWidget(&control);
    connect(qApp, &QApplication::focusChanged, frame, [frame, &control](QWidget* from, QWidget* to) {
        if (from == &control || to == &control)
            set_frame_state(*frame, "toneferryFocused", to == &control);
    });
    return frame;
}

void SettingsView::setup_settings()
{
    setObjectName(QStringLiteral("localSettingsPage"));
    auto* outer{new QVBoxLayout{this}};
    outer->setContentsMargins(0, 0, 0, 0);
    auto* scroll{new QScrollArea{this}};
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setVerticalScrollBar(new fluent::scrolling::ScrollBar{Qt::Vertical, scroll});
    scroll->setWidgetResizable(true);
    outer->addWidget(scroll);
    auto* content{new QWidget{scroll}};
    content->setObjectName(QStringLiteral("settingsContent"));
    scroll->setWidget(content);
    /* en: Font changes can reflow the player and shrink the viewport after focus has moved.
       Resolve the current target again when the scroll range changes, not on manual scrolling.
       zh_CN: 字号变化可能在焦点移动后才重排播放栏、压缩视口。滚动范围变化时重新定位当前焦点，
       不干预手动滚动。 */
    const auto revealFocus{[scroll, content, devices = categories_[2], details = QPointer<QLabel>{&deviceDetails_},
                            guidance = QPointer<QLabel>{&deviceGuidance_}] {
        if (auto* focus{QApplication::focusWidget()}; focus && content->isAncestorOf(focus))
        {
            /* en: On a short viewport show the recovery instructions with the selected category.
               Reveal focus last so it remains visible even when the entire card cannot fit.
               zh_CN: 矮窗口中同时露出选中的设备分类与恢复提示。卡片无法完整显示时优先保留键盘焦点。 */
            if (focus == devices && details && details->isVisible())
                scroll->ensureWidgetVisible(guidance && guidance->isVisible() ? guidance.data() : details.data(), 0, 8);
            auto* parent{focus->parentWidget()};
            /* en: Allow a gap beyond the two-pixel ring while the card settles.
               zh_CN: 卡片重排时在两像素焦点环之外留出空隙。 */
            const bool framed{parent->property("toneferrySettingsFocus").toBool()};
            scroll->ensureWidgetVisible(framed ? parent : focus, 0, framed ? 8 : 0);
        }
    }};
    revealDevice_.setSingleShot(true);
    connect(&revealDevice_, &QTimer::timeout, scroll, revealFocus);
    deviceGuidance_.installEventFilter(this);
    connect(&settingsCategories_, &QStackedWidget::currentChanged, scroll, revealFocus, Qt::QueuedConnection);
    connect(qApp, &QApplication::focusChanged, scroll, revealFocus);
    connect(qApp, &QApplication::focusChanged, scroll, revealFocus, Qt::QueuedConnection);
    /* en: A second layout pass can shrink the viewport after Tab focus has already settled.
       Reveal the complete ring in the same pass as the new range, before the next paint.
       zh_CN: Tab 聚焦后第二轮布局仍可能压缩视口。滚动范围变化时立即露出完整焦点环，
       避免下一次绘制时边框被遮挡。 */
    connect(scroll->verticalScrollBar(), &QScrollBar::rangeChanged, scroll, revealFocus);
    connect(scroll->verticalScrollBar(), &QScrollBar::rangeChanged, scroll, revealFocus, Qt::QueuedConnection);
    settingsViewport_ = scroll->viewport();
    auto* layout{new QVBoxLayout{content}};
    layout->setContentsMargins(28, 22, 28, 22);
    layout->setSpacing(16);
    auto* heading{new QHBoxLayout{}};
    heading->addWidget(section_title(text("Settings"), content, true));
    heading->addStretch();
    heading->addWidget(make_settings_menu(content, host_.window_, host_.open_));
    layout->addLayout(heading);
    auto* columns{new QHBoxLayout{}};
    columns->setSpacing(14);
    layout->addLayout(columns);
    auto* categories{card(content)};
    auto* categoryList{new QVBoxLayout{categories}};
    categoryList->setContentsMargins(8, 8, 8, 8);
    categoryList->setSpacing(6);
    const auto& buttons{categories_};
    for (std::size_t index{}; index < buttons.size(); ++index)
    {
        auto* button{buttons[index]};
        categoryList->addWidget(button);
        /* en: Keep categories contiguous even when playback controls are constructed between them.
           zh_CN: 即使播放控件穿插构造，也让分类在焦点链中保持连续。 */
        if (index > 0)
            QWidget::setTabOrder(buttons[index - 1], button);
        connect(button, &QPushButton::clicked, this,
                [this, index] { show_settings_category(static_cast<int>(index)); });
    }
    categoryNavigation_ = make_route_navigation(*categories, buttons);
    columns->addWidget(categories, 0, Qt::AlignTop);
    columns->addWidget(&settingsCategories_, 1);
    layout->addStretch(1);

    auto* appearance{new QWidget{&settingsCategories_}};
    auto* appearanceLayout{new QVBoxLayout{appearance}};
    appearanceLayout->setContentsMargins(0, 0, 0, 0);
    appearanceLayout->setSpacing(14);
    auto* group{new fluent::layout::SettingGroup{appearance}};
    group->setCardSpacing(14);
    appearanceLayout->addWidget(group);
    auto* themeCard{card(group)};
    auto* themeCardLayout{new QVBoxLayout{themeCard}};
    themeCardLayout->setContentsMargins(16, 14, 16, 14);
    themeCardLayout->addWidget(section_title(text("Theme"), themeCard));
    themeTiles_ = new QGridLayout{};
    themeTiles_->setSpacing(8);
    themeChoices_ = new QButtonGroup{themeCard};
    themeChoices_->setObjectName(QStringLiteral("settingsThemeChoices"));
    for (int index{}; index < static_cast<int>(host_.themeActions_.size()); ++index)
    {
        auto* choice{make_theme_choice(host_.themeActions_[index]->text(), themeCard)};
        themeChoices_->addButton(choice, index);
        themeTiles_->addWidget(choice->parentWidget(), index / 2, index % 2);
        choice->installEventFilter(this);
        if (index == static_cast<int>(appearance_.theme_))
            choice->setChecked(true);
    }
    connect(themeChoices_, &QButtonGroup::idClicked, this, [this](int index) { choose_theme(index); });
    themeCardLayout->addLayout(themeTiles_);
    group->addCard(themeCard, fluent::WidgetOwnership::Owned);

    auto* textCard{card(group)};
    auto* textLayout{new QVBoxLayout{textCard}};
    textLayout->setContentsMargins(16, 14, 16, 14);
    textLayout->addWidget(section_title(text("Text and motion"), textCard));
    /* en: A Field would associate its caption with the focus frame. Keep the mnemonic
       attached to the editor itself so Alt+F transfers focus directly to the combo.
       zh_CN: Field 会将标签关联到外层焦点框。将助记键直接关联到编辑器，
       让 Alt+F 能直接聚焦下拉框。 */
    auto* scaleRow{new QHBoxLayout{}};
    auto* scaleLabel{
        new fluent::textfields::Label{text("&Font size"), textCard}
    };
    scaleLabel->setTextColorRole(fluent::textfields::Label::TextColorRole::Primary);
    scaleLabel->setBuddy(&settingsFontScale_);
    scaleRow->addWidget(scaleLabel, 1);
    settingsFontScale_.setAccessibleName(text("Font size"));
    settingsFontScale_.setObjectName(QStringLiteral("settingsFontScale"));
    for (int index{}; index < host_.fontScale_.count(); ++index)
        settingsFontScale_.addItem(host_.fontScale_.itemText(index), host_.fontScale_.itemData(index));
    settingsFontScale_.setEnabled(false);
    scaleRow->addWidget(settings_focus_frame(settingsFontScale_, textCard));
    textLayout->addLayout(scaleRow);
    textLayout->addWidget(new fluent::layout::Divider{Qt::Horizontal, textCard});
    for (auto* status : {&settingsFontStatus_, &appearanceStatus_, &settingsSourceState_})
    {
        status->setTextFormat(Qt::PlainText);
        status->setTextColorRole(fluent::textfields::Label::TextColorRole::Primary);
        status->setWordWrap(true);
        status->setFocusPolicy(Qt::ClickFocus);
    }
    settingsFontStatus_.setObjectName(QStringLiteral("settingsFontStatus"));
    settingsFontStatus_.hide();
    textLayout->addWidget(&settingsFontStatus_);
    connect(&settingsFontScale_, &QComboBox::activated, this,
            [this](int index) { save_font_scale(settingsFontScale_.itemData(index).toInt()); });
    auto* motionRow{new QHBoxLayout{}};
    auto* motionLabel{
        new fluent::textfields::Label{text("&Animation effects"), textCard}
    };
    motionLabel->setTextColorRole(fluent::textfields::Label::TextColorRole::Primary);
    motionLabel->setWordWrap(true);
    auto* animations{new fluent::basicinput::ToggleSwitch{textCard}};
    animationSwitch_ = animations;
    animations->setObjectName(QStringLiteral("settingsAnimations"));
    animations->setAccessibleName(text("Animation effects"));
    animations->setFocusPolicy(Qt::StrongFocus);
    animations->setOnContent(text("On"));
    animations->setOffContent(text("Off"));
    set_tooltip(*animations,
                text("Turn interface animations on or off. Changing this switch stops following the system."));
    animations->setAccessibleDescription(animations->toolTip());
    motionLabel->setBuddy(animations);
    motionRow->addWidget(motionLabel, 1);
    motionRow->addWidget(settings_focus_frame(*animations, textCard));
    textLayout->addLayout(motionRow);
    followMotion_.setObjectName(QStringLiteral("settingsFollowSystemMotion"));
    followMotion_.setAccessibleName(text("Follow system animation preferences"));
    textLayout->addWidget(&followMotion_, 0, Qt::AlignLeft);
    connect(animations, &fluent::basicinput::ToggleSwitch::toggled, this, [this](bool enabled) {
        auto requested{appearance_};
        /* en: The existing setting stores reduced motion, the inverse of the animation switch.
           zh_CN: 既有设置保存的是减少动效，与动画效果开关的语义相反。 */
        requested.motion_ = enabled ? domain::ReducedMotion::Off : domain::ReducedMotion::On;
        save_appearance(requested);
    });
    connect(&followMotion_, &QCheckBox::clicked, this, [this, animations](bool follow) {
        auto requested{appearance_};
        requested.motion_ = follow               ? domain::ReducedMotion::System
                            : animations->isOn() ? domain::ReducedMotion::Off
                                                 : domain::ReducedMotion::On;
        save_appearance(requested);
    });
    connect(&host_.reduceStageMotion_, &QPushButton::clicked, this, [this](bool checked) {
        auto requested{appearance_};
        requested.motion_ = checked ? domain::ReducedMotion::On : domain::ReducedMotion::Off;
        save_appearance(requested);
    });
    auto* accessibilityRow{new QHBoxLayout{}};
    auto* label{
        new fluent::textfields::Label{text("Accessibility mode"), textCard}
    };
    label->setTextColorRole(fluent::textfields::Label::TextColorRole::Primary);
    label->setWordWrap(true);
    auto* toggle{new fluent::basicinput::ToggleSwitch{textCard}};
    accessibilitySwitch_ = toggle;
    toggle->setObjectName(QStringLiteral("settingsAccessibilityMode"));
    toggle->setAccessibleName(label->text());
    toggle->setFocusPolicy(Qt::StrongFocus);
    toggle->setOnContent(text("On"));
    toggle->setOffContent(text("Off"));
    set_tooltip(*toggle, text("Show navigation focus outlines and keep full-screen playback controls visible."));
    toggle->setAccessibleDescription(toggle->toolTip());
    label->setBuddy(toggle);
    accessibilityRow->addWidget(label, 1);
    accessibilityRow->addWidget(toggle);
    textLayout->addLayout(accessibilityRow);
    connect(toggle, &fluent::basicinput::ToggleSwitch::toggled, this, [this](bool enabled) {
        auto requested{appearance_};
        requested.accessibilityMode_ = enabled;
        save_appearance(requested);
    });
    appearanceStatus_.setObjectName(QStringLiteral("settingsAppearanceStatus"));
    appearanceStatus_.hide();
    textLayout->addWidget(&appearanceStatus_);
    group->addCard(textCard, fluent::WidgetOwnership::Owned);
    appearanceLayout->addStretch(1);
    settingsCategories_.addWidget(appearance);

    auto* sources{new QWidget{&settingsCategories_}};
    auto* sourcesLayout{new QVBoxLayout{sources}};
    sourcesLayout->setContentsMargins(0, 0, 0, 0);
    /* en: Unlike a SettingCard description, the source state must take focus while its action
       is disabled and restore it on completion. Keep it as a separate control inside a Card.
       zh_CN: 音源状态在操作禁用时需接收焦点，完成后再归还。SettingCard 的描述不提供此接口，
       因而在 Card 中保留独立状态控件。 */
    auto* localSource{card(sources)};
    auto* sourceLayout{new QVBoxLayout{localSource}};
    sourceLayout->setContentsMargins(16, 14, 16, 14);
    sourceLayout->addWidget(section_title(text("Local files"), localSource));
    settingsSourceState_.setObjectName(QStringLiteral("settingsSourceState"));
    sourceLayout->addWidget(&settingsSourceState_);
    settingsSourceAction_.setObjectName(QStringLiteral("settingsLocalProvider"));
    sourceLayout->addWidget(settings_focus_frame(settingsSourceAction_, localSource), 0, Qt::AlignLeft);
    sourcesLayout->addWidget(localSource);
    sourcesLayout->addStretch(1);
    settingsCategories_.addWidget(sources);
    setup_device_settings();
    setup_diagnostics();
    /* en: Both surfaces use the original Provider command and its completion; never start a second transition.
       zh_CN: 两处使用原有音源命令和回执，不另起一条状态切换路径。 */
    connect(&settingsSourceAction_, &QPushButton::clicked, &host_.toggle_, &QPushButton::click);
    connect(&settingsShortcut_, &QShortcut::activated, this,
            [this] { open_settings(settingsCategories_.currentIndex()); });
    show_settings_category(0);
    settingsViewport_->installEventFilter(this);
    /* en: Let the host drain the session when the transport timer is idle. Neither page timer
       owns playback transitions; the diagnostics timer also yields to an active font save.
       zh_CN: 播放计时器空闲时由宿主消费会话回执。页面计时器均不接管播放状态转换，
       诊断计时器还需让正在执行的字号写入优先。 */
    connect(&fontPump_, &QTimer::timeout, this, [this] { host_.pollIfIdle_(); });
}

void SettingsView::arrange_theme_tiles(int viewportWidth)
{
    /* en: The scroll viewport can shrink even when the four-column card still has a wider size hint.
       zh_CN: 即使四列卡片的建议宽度较大，滚动视口也可以缩窄。 */
    int tileWidth{};
    for (auto* choice : themeChoices_->buttons())
        tileWidth = std::max(tileWidth, choice->parentWidget()->minimumSizeHint().width());
    /* en: At minimum width the compact rail leaves at most 896 px. Keep two columns
       there regardless of the platform scrollbar thickness or visibility.
       zh_CN: 最小窗口扣除紧凑侧栏后最多剩 896 像素，滚动条粗细与显隐不应让此处切回四列。 */
    const int columns{viewportWidth > host_.window_.minimumWidth() - 64 && viewportWidth >= 300 + 4 * tileWidth ? 4
                                                                                                                : 2};
    if (columns == themeTileColumns_)
        return;
    themeTileColumns_ = columns;
    for (int index{}; index < static_cast<int>(host_.themeActions_.size()); ++index)
    {
        auto* tile{themeChoices_->button(index)->parentWidget()};
        themeTiles_->removeWidget(tile);
        themeTiles_->addWidget(tile, index / columns, index % columns);
    }
}

void SettingsView::show_settings_category(int index)
{
    settingsCategories_.setCurrentIndex(index);
    categoryNavigation_->select(*categories_[index]);
    if (index == 2)
        devicePicker_.refresh(host_.session_);
    if (index == 3)
        refresh_diagnostics();
}

void SettingsView::open_settings(int category)
{
    if (closing_ || category < 0 || category >= static_cast<int>(categories_.size()))
        return;
    host_.showSettings_();
    show_settings_category(category);
    categories_[category]->setFocus();
}

void SettingsView::setup_device_settings()
{
    auto* devices{new QWidget{&settingsCategories_}};
    auto* layout{new QVBoxLayout{devices}};
    layout->setContentsMargins(0, 0, 0, 0);
    auto* output{card(devices)};
    auto* details{new QVBoxLayout{output}};
    details->setContentsMargins(16, 14, 16, 14);
    details->addWidget(section_title(text("Audio output"), output));
    for (auto* label : {&deviceName_, &deviceDetails_, &deviceGuidance_})
    {
        label->setTextColorRole(fluent::textfields::Label::TextColorRole::Primary);
        label->setTextFormat(Qt::PlainText);
        label->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
        label->setWordWrap(true);
        details->addWidget(label);
    }
    deviceName_.setObjectName(QStringLiteral("settingsOpenedOutput"));
    deviceDetails_.setObjectName(QStringLiteral("settingsOutputDetails"));
    deviceGuidance_.setObjectName(QStringLiteral("settingsOutputGuidance"));
    details->addWidget(&devicePicker_);
    layout->addWidget(output);
    layout->addStretch(1);
    settingsCategories_.addWidget(devices);
    host_.openDevices_.setObjectName(QStringLiteral("openOutputSettings"));
    host_.openDevices_.setAccessibleName(text("Open audio device settings"));
    connect(&host_.openDevices_, &QPushButton::clicked, this, [this] { open_settings(2); });
    refresh_device_settings();
}

void SettingsView::setup_diagnostics()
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
    busWarning_.setObjectName(QStringLiteral("desktopBusWarning"));
    busWarning_.setTextColorRole(fluent::textfields::Label::TextColorRole::Primary);
    busWarning_.setWordWrap(true);
    busWarning_.hide();
    content->addWidget(&busWarning_);
    diagnosticOutput_.setObjectName(QStringLiteral("diagnosticsOutputStatus"));
    diagnosticVersion_.setText(text("ToneFerry %1").arg(QString::fromUtf8(domain::project_version())));
    categories_[3]->setObjectName(QStringLiteral("diagnosticsCategory"));
    diagnosticStorage_.setObjectName(QStringLiteral("diagnosticsStorageStatus"));
    diagnosticStorage_.setFocusPolicy(Qt::ClickFocus);
    checkStorage_.setObjectName(QStringLiteral("diagnosticsCheckStorage"));
    copyDiagnostics_.setObjectName(QStringLiteral("diagnosticsCopy"));
    auto* actions{new QHBoxLayout{}};
    actions->addWidget(settings_focus_frame(checkStorage_, summary));
    actions->addWidget(settings_focus_frame(copyDiagnostics_, summary));
    actions->addStretch(1);
    content->addLayout(actions);
    auto* note{
        new fluent::textfields::Label{text("The summary excludes file paths, track titles, device names and raw logs."),
                                      summary}
    };
    note->setWordWrap(true);
    note->setTextColorRole(fluent::textfields::Label::TextColorRole::Secondary);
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
        if (!fontPump_.isActive())
            host_.pollDiagnosticsIfIdle_();
    });
    refresh_diagnostics();
}

void SettingsView::show_diagnostic_feedback(const QString& message)
{
    diagnosticFeedback_.setText(message);
    diagnosticFeedback_.show();
    if (diagnosticFeedback_.isVisible())
    {
        QAccessibleAnnouncementEvent announcement{&diagnosticFeedback_, message};
        QAccessible::updateAccessibility(&announcement);
    }
}

void SettingsView::check_storage()
{
    if (closing_ || diagnosticsPump_.isActive())
        return;
    diagnosticStorage_.setText(text("Local storage: Checking…"));
    diagnosticFeedback_.hide();
    if (checkStorage_.hasFocus())
        diagnosticStorage_.setFocus();
    checkStorage_.setEnabled(false);
    diagnosticsPump_.start(10);
    auto complete{[page = QPointer<SettingsView>{this}](app::Status result) noexcept {
        if (!page || page->closing_)
            return;
        page->diagnosticsPump_.stop();
        using enum domain::ErrorCode;
        page->diagnosticStorage_.setText(
            result                                     ? text("Local storage: Checks passed")
            : result.error().code_ == IntegrityFailure ? text("Local storage: Integrity check failed")
            : result.error().code_ == DeadlineExceeded ? text("Local storage: Check timed out")
            : result.error().code_ == Cancelled        ? text("Local storage: Check cancelled")
                                                       : text("Local storage: Check unavailable or failed"));
        page->refresh_diagnostics();
        if (page->diagnosticStorage_.hasFocus() && page->checkStorage_.isEnabled())
            page->checkStorage_.setFocus();
        page->show_diagnostic_feedback(
            result ? text("Read-only checks completed.")
            : result.error().code_ == IntegrityFailure
                ? text("No repairs were attempted. Keep your data and review the database recovery instructions.")
                : text("No repairs were attempted. You can retry the check."));
    }};
    if (auto posted{host_.session_.check_local_storage(complete)}; !posted)
        complete(std::move(posted));
}

void SettingsView::refresh_diagnostics()
{
    using enum app::PluginViewState;
    const auto source{host_.session_.plugins().local_source_state()};
    diagnosticSource_.setText(source == Enabled                           ? text("Local source: Available")
                              : source == Disabled                        ? text("Local source: Disabled")
                              : source == Enabling || source == Disabling ? text("Local source: Changing state")
                                                                          : text("Local source: Unavailable"));
    const bool canCheck{startupSucceeded_ && host_.session_.appearance() && !closing_};
    checkStorage_.setEnabled(canCheck && !diagnosticsPump_.isActive());
    if (diagnosticStorage_.text().isEmpty())
        diagnosticStorage_.setText(text("Local storage: Not checked"));
}

void SettingsView::refresh_device_settings()
{
    if (!isHidden() && settingsCategories_.currentIndex() == 3)
        refresh_diagnostics();
    const auto* output{host_.session_.opened_audio_output()};
    const bool  fixed{host_.session_.fixed_output()};
    const bool  error{host_.outputUnavailable_()};
    const auto  name{opened_output_name(output ? QString::fromUtf8(output->deviceName_) : QString{}, fixed)};
    QString     title;
    QString     details;
    QString     summary;
    using enum SettingsViewModel::OutputState;
    switch (SettingsViewModel::output_state(startupSucceeded_, error, output))
    {
    case NotOpened:
        title   = name;
        details = text("The device is selected when the audio session starts.");
        summary = text("Audio output: Not opened");
        break;
    case Opened:
        title   = devicePicker_.output_title(host_.session_, name);
        details = text("Negotiated format: %1 Hz · %2")
                      .arg(output->format_.sampleRate_)
                      .arg(output->format_.layout_ == core::audio::ChannelLayout::Mono ? text("Mono") : text("Stereo"));
        summary = text("Audio output: Opened");
        break;
    case StartupFailed:
        title   = name;
        details = fixed ? text("Fixed device unavailable. Reconnect or select another output and restart ToneFerry.")
                        : text("Could not open the default output") + QLatin1Char('\n') +
                              text("Check the system default output and restart ToneFerry.");
        summary = text("Audio output: Unavailable at startup");
        break;
    case Interrupted:
        title   = text("Opened output: %1").arg(name);
        details = fixed ? text("Audio interrupted. Check the fixed device.")
                        : text("Audio interrupted. Check the default output.");
        summary = text("Audio output: Interrupted");
        break;
    case Closed:
        title   = text("Audio output closed");
        details = fixed ? text("Fixed device unavailable. Reconnect or select another output and restart ToneFerry.")
                        : text("Check the system default output and restart ToneFerry.");
        summary = text("Audio output: Closed");
        break;
    }
    if (deviceName_.text() != title)
        deviceName_.setText(title);
    if (deviceDetails_.text() != details)
        deviceDetails_.setText(details);
    if (diagnosticOutput_.text() != summary)
    {
        diagnosticOutput_.setText(summary);
        host_.openDevices_.setAccessibleDescription(summary);
        set_tooltip(host_.openDevices_, summary);
        deviceGuidance_.setVisible(output != nullptr);
        deviceGuidance_.setText(fixed   ? error ? text("Reconnect the fixed device and press Play.")
                                                : text("Output policy: Fixed device")
                                : error ? text("Restart ToneFerry to reopen the device.")
                                        : text("Output policy: Follow system default"));
        /* en: A long error caption would squeeze the adjacent volume and full-screen controls at 200%.
           zh_CN: 200% 字号下，过长的错误文案会挤压相邻的音量和全屏控件。 */
        playback_icon(host_.openDevices_, error ? "warning" : "output");
        host_.arrangePlayer_();
    }
}

void SettingsView::refresh_settings_source()
{
    const auto state{host_.session_.plugins().local_source_state()};
    using enum app::PluginViewState;
    const auto summary{state == Enabled                          ? text("Available · Offline playback")
                       : state == Disabled                       ? text("Disabled")
                       : state == Enabling || state == Disabling ? text("Changing source state…")
                                                                 : text("Unavailable · Check the local provider")};
    host_.setSourceSummary_(summary);
    settingsSourceState_.setText(!startupSucceeded_ && state == Unavailable
                                     ? text("Repair the installed signed local provider package and restart ToneFerry.")
                                     : summary);
    settingsSourceAction_.setText(host_.toggle_.isHidden() ? text("Local source unavailable") : host_.toggle_.text());
    const bool enabled{!closing_ && host_.toggle_.isEnabled() && !host_.toggle_.isHidden() && !host_.sourcePending_()};
    if (!enabled && settingsSourceAction_.hasFocus())
        settingsSourceState_.setFocus();
    settingsSourceAction_.setEnabled(enabled);
    if (enabled && settingsSourceState_.hasFocus() && state != app::PluginViewState::Unavailable)
        settingsSourceAction_.setFocus();
}

void SettingsView::apply_appearance(domain::AppearancePreferences committed)
{
    appearance_ = committed;
    host_.applyAppearance_(committed);
    /* en: The Fluent switch emits toggled on programmatic changes too. Restore the committed value
       while saving, and refresh navigation styles only after a successful receipt or reload.
       zh_CN: Fluent 开关在程序设置时也发出 toggled。保存期间还原已提交值，回执成功或重新加载后才刷新导航样式。 */
    {
        const QSignalBlocker blocker{accessibilitySwitch_};
        accessibilitySwitch_->setIsOn(committed.accessibilityMode_);
    }
    const auto index{static_cast<int>(committed.theme_)};
    host_.themeActions_[index]->setChecked(true);
    if (auto* choice{themeChoices_->button(index)})
        choice->setChecked(true);
    followMotion_.setChecked(committed.motion_ == domain::ReducedMotion::System);
}

void SettingsView::choose_theme(int index)
{
    auto requested{appearance_};
    if (index < 0 || index >= static_cast<int>(host_.themeActions_.size()))
        return;
    requested.theme_ = static_cast<domain::AppearanceTheme>(index);
    save_appearance(requested);
}

void SettingsView::set_appearance_busy(bool busy)
{
    /* en: All editors share a single revision. Park focus before disabling the origin, and
       never reclaim it if the user moved to another page or control while waiting.
       zh_CN: 所有编辑入口共享同一修订号。禁用前暂存焦点，等待期间若用户切页或移走焦点则不抢回。 */
    auto*      focus{host_.window_.focusWidget()};
    const auto buttons{themeChoices_->buttons()};
    if (busy && (focus == &host_.skin_ || focus == animationSwitch_ || focus == &followMotion_ ||
                 focus == accessibilitySwitch_ || focus == &host_.reduceStageMotion_ ||
                 buttons.contains(qobject_cast<QAbstractButton*>(focus))))
    {
        appearanceFocus_ = focus;
        if (appearanceStatus_.isVisible())
            appearanceStatus_.setFocus();
        else
            host_.parkFocus_();
    }
    const bool enabled{!busy && !closing_ && host_.session_.appearance().has_value()};
    for (auto* action : host_.themeActions_)
        action->setEnabled(enabled);
    for (auto* button : buttons)
        button->setEnabled(enabled);
    host_.skin_.setEnabled(enabled);
    animationSwitch_->setEnabled(enabled);
    followMotion_.setEnabled(enabled);
    host_.reduceStageMotion_.setEnabled(enabled);
    const bool writable{enabled && startupSucceeded_ && host_.session_.font_scale().has_value()};
    accessibilitySwitch_->setEnabled(writable);
    settingsFontScale_.setEnabled(writable);
    host_.fontScale_.setEnabled(writable);
    if (!busy)
    {
        if (appearanceFocus_ && appearanceFocus_->isVisible() && appearanceFocus_->isEnabled() &&
            (appearanceStatus_.hasFocus() || host_.status_.hasFocus()))
            appearanceFocus_->setFocus();
        appearanceFocus_.clear();
    }
}

void SettingsView::save_appearance(domain::AppearancePreferences requested)
{
    if (closing_)
        return;
    apply_appearance(appearance_);
    if (!startupSucceeded_ || !host_.session_.appearance())
    {
        /* en: A failed startup can expose a saved snapshot without accepting writes.
           Preview locally and keep the startup error visible in the player.
           zh_CN: 启动失败时可能已读到设置快照，但无法受理写入。
           仅在本次会话预览，保留播放栏中的启动错误。 */
        apply_appearance(requested);
        return;
    }
    if (requested == appearance_ || !settingsVM_.begin_appearance())
        return;
    appearanceStatus_.setText(text("Saving appearance…"));
    appearanceStatus_.show();
    set_appearance_busy(true);
    fontPump_.start(10);
    const auto complete{[page = QPointer<SettingsView>{this}](app::Status result) {
        if (!page || page->closing_)
            return;
        page->fontPump_.stop();
        const auto outcome{page->settingsVM_.finish(result)};
        if (const auto committed{page->host_.session_.appearance()})
            page->apply_appearance(*committed);
        if (const auto scale{page->host_.session_.font_scale()};
            scale && outcome == SettingsViewModel::Outcome::Conflict)
            page->apply_font_scale(*scale);
        const auto message{result ? text("Appearance saved.") : text("Appearance could not be saved. Try again.")};
        page->appearanceStatus_.setText(message);
        page->set_appearance_busy(false);
        if (!result && !page->appearanceStatus_.isVisible())
            page->host_.showStatus_(message);
    }};
    if (auto submitted{host_.session_.set_appearance(requested, complete)}; !submitted)
        complete(std::move(submitted));
}

void SettingsView::sync_motion(bool disabled)
{
    const QSignalBlocker blocker{animationSwitch_};
    animationSwitch_->setIsOn(!disabled);
}

void SettingsView::apply_caption_color(const QColor& foreground)
{
    playback_icon(host_.openDevices_, host_.outputUnavailable_() ? "warning" : "output");
    /* en: Keep short switch captions legible while an appearance write disables both switches.
       zh_CN: 外观写入期间两个开关都会禁用，保持短状态文字清晰可读。 */
    const QJsonObject caption{
        {"textDisabled", foreground.name()}
    };
    for (auto* control : {animationSwitch_, accessibilitySwitch_})
        control->setThemeOverrides({
            {"light",    caption},
            {"dark",     caption},
            {"contrast", caption}
        });
}

void SettingsView::update_settings_fonts()
{
    const auto current{host_.window_.font()};
    for (auto* button : categories_)
        button->setFont(current);
    for (auto* label : findChildren<QLabel*>())
        if (label->metaObject() == &QLabel::staticMetaObject)
            label->setFont(current);
    /* en: Hidden feedback may miss the theme refresh until shown. Resolve its Fluent role now.
       zh_CN: 隐藏的反馈可能到显示时才刷新主题，此处同步解析其 Fluent 字体角色。 */
    for (auto* status : {&settingsFontStatus_, &appearanceStatus_, &settingsSourceState_})
        status->setFont(status->themeFont(status->fluentTypography()).toQFont());
    settingsFontScale_.setChevronGlyph(QStringLiteral("▾"));
    settingsFontScale_.setFont(current);
    devicePicker_.update_font(current);
    for (auto* button : themeChoices_->buttons())
        static_cast<ThemeChoice*>(button)->setTextFont(current);
}

void SettingsView::apply_font_scale(int percent)
{
    host_.applyScale_(percent);
    followMotion_.setFont(followMotion_.themeFont().toQFont());
    host_.fontScale_.setCurrentIndex(host_.fontScale_.findData(percent));
    settingsFontScale_.setCurrentIndex(settingsFontScale_.findData(percent));
    arrange_theme_tiles(settingsViewport_->width());
}

void SettingsView::save_font_scale(int percent)
{
    if (closing_)
        return;
    if (!startupSucceeded_)
    {
        apply_font_scale(percent);
        return;
    }
    const auto saved{host_.session_.font_scale()};
    if (!saved)
        return;
    /* en: Activation already moved the combo. Keep the committed value visible until storage confirms.
     * zh_CN: 激活动作已改变下拉框选项；存储确认前仍显示已提交值。
     */
    host_.fontScale_.setCurrentIndex(host_.fontScale_.findData(*saved));
    settingsFontScale_.setCurrentIndex(settingsFontScale_.findData(*saved));
    if (!settingsVM_.begin_font_scale(saved, percent))
        return;
    settingsFontStatus_.setText(text("Saving font size…"));
    settingsFontStatus_.show();
    if (settingsFontScale_.hasFocus())
        settingsFontStatus_.setFocus();
    host_.fontScaleStatus_.setText(text("Saving font size…"));
    host_.fontScaleStatus_.show();
    if (host_.fontScale_.hasFocus())
    {
        host_.fontScaleStatus_.setFocus();
    }
    set_appearance_busy(true);
    fontPump_.start(10);
    const auto complete = [page = QPointer<SettingsView>{this}](app::Status result) {
        if (!page || page->closing_)
        {
            return;
        }
        page->fontPump_.stop();
        const auto outcome{page->settingsVM_.finish(result)};
        /* en: External shutdown drains admitted saves after the session snapshot becomes unavailable.
         * zh_CN: 从外部关停会话时，快照会先失效，再交付已受理保存的回调。
         */
        const auto current{page->host_.session_.font_scale()};
        if (!current)
        {
            page->host_.fontScale_.setEnabled(false);
            page->host_.fontScaleStatus_.hide();
            page->settingsFontScale_.setEnabled(false);
            page->settingsFontStatus_.hide();
            return;
        }
        using enum SettingsViewModel::Outcome;
        if (outcome != Failed)
        {
            page->apply_font_scale(*current);
            if (const auto appearance{page->host_.session_.appearance()})
                page->apply_appearance(*appearance);
        }
        const auto message{outcome == Saved ? text("Font size saved.")
                           : outcome == Conflict
                               ? text("Font size changed elsewhere. Choose a size again to change it.")
                               : text("Font size could not be saved. Try again.")};
        page->host_.fontScaleStatus_.setText(message);
        page->settingsFontStatus_.setText(message);
        page->set_appearance_busy(false);
        if (page->settingsFontStatus_.hasFocus())
            page->settingsFontScale_.setFocus();
        if (page->host_.fontScaleStatus_.hasFocus())
        {
            page->host_.fontScale_.setFocus();
        }
        auto* feedback{page->isHidden() ? &page->host_.fontScaleStatus_ : &page->settingsFontStatus_};
        QAccessibleAnnouncementEvent announcement{feedback, message};
        QAccessible::updateAccessibility(&announcement);
    };
    if (auto submitted{host_.session_.set_font_scale(percent, complete)}; !submitted)
    {
        complete(std::move(submitted));
    }
}

} /* namespace */

std::unique_ptr<SettingsPage> make_settings_page(SettingsHost host)
{
    return std::make_unique<SettingsView>(std::move(host));
}

} /* namespace tone_ferry::ui::desktop::view_detail */
