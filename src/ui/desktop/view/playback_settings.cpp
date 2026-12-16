#include <QAccessible>
#include <QAction>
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
#include <FluentQt/components/dialogs_flyouts/ContentDialog.h>
#include <FluentQt/components/layout/Divider.h>
#include <FluentQt/components/layout/SettingGroup.h>
#include <FluentQt/components/menus_toolbars/Menu.h>
#include <FluentQt/components/scrolling/ScrollBar.h>
#include <FluentQt/components/textfields/Label.h>

#include <FluentQt/components/basicinput/Button.h>
#include <FluentQt/components/basicinput/CheckBox.h>
#include <FluentQt/components/basicinput/ComboBox.h>
#include <FluentQt/components/basicinput/RadioButton.h>
#include <FluentQt/components/basicinput/ToggleSwitch.h>
#include <FluentQt/components/foundation/ThemeRegistry.h>
#include <FluentQt/components/textfields/LineEdit.h>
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
QFrame* LocalPlaybackView::settings_focus_frame(QWidget& control, QWidget* parent)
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

void LocalPlaybackView::setup_settings()
{
    settingsPage_.setObjectName(QStringLiteral("localSettingsPage"));
    auto* outer{new QVBoxLayout{&settingsPage_}};
    outer->setContentsMargins(0, 0, 0, 0);
    auto* scroll{new QScrollArea{&settingsPage_}};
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
    const auto revealFocus{[scroll, content] {
        if (auto* focus{QApplication::focusWidget()}; focus && content->isAncestorOf(focus))
        {
            auto* parent{focus->parentWidget()};
            /* en: Keep the outer two-pixel ring inside the viewport as the card settles.
               zh_CN: 卡片重排时为外侧两像素焦点环保留视口余量。 */
            const bool framed{parent->property("toneferrySettingsFocus").toBool()};
            scroll->ensureWidgetVisible(framed ? parent : focus, 0, framed ? 2 : 0);
        }
    }};
    connect(qApp, &QApplication::focusChanged, scroll, revealFocus);
    connect(qApp, &QApplication::focusChanged, scroll, revealFocus, Qt::QueuedConnection);
    connect(scroll->verticalScrollBar(), &QScrollBar::rangeChanged, scroll, revealFocus, Qt::QueuedConnection);
    settingsViewport_ = scroll->viewport();
    auto* layout{new QVBoxLayout{content}};
    layout->setContentsMargins(28, 22, 28, 22);
    layout->setSpacing(16);
    auto* heading{new QHBoxLayout{}};
    heading->addWidget(section_title(text("Settings"), content, Typography::FontRole::Title));
    heading->addStretch();
    auto* more{
        new ShellButton{QStringLiteral("…"), content}
    };
    more->setObjectName(QStringLiteral("settingsAppMenu"));
    more->setAccessibleName(text("Application menu"));
    more->setToolTip(more->accessibleName());
    auto* menu{
        new fluent::menus_toolbars::FluentMenu{more->accessibleName(), more}
    };
    menu->addAction(open_.text(), &open_, &QPushButton::click);
    menu->addAction(text("About ToneFerry"), this, [this] {
        auto* about{new fluent::dialogs_flyouts::ContentDialog{this}};
        about->setAttribute(Qt::WA_DeleteOnClose);
        about->setTitle(text("About ToneFerry"));
        about->setContent(new fluent::textfields::Label{
            text("ToneFerry %1").arg(QString::fromUtf8(domain::project_version())), about});
        about->setCloseButtonText(text("Close"));
        about->setDefaultButton(fluent::dialogs_flyouts::ContentDialog::Close);
        about->open();
    });
    menu->addSeparator();
    menu->addAction(text("Quit"), this, &QWidget::close);
    connect(more, &QPushButton::clicked, this, [more, menu, this] {
        menu->actions().first()->setEnabled(open_.isEnabled());
        menu->popup(more->mapToGlobal(more->rect().bottomLeft()));
    });
    heading->addWidget(more);
    layout->addLayout(heading);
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
        /* en: Keep categories contiguous even when playback controls are constructed between them.
           zh_CN: 即使播放控件穿插构造，也让分类在焦点链中保持连续。 */
        if (index > 0)
            QWidget::setTabOrder(buttons[index - 1], button);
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
    for (int index{}; index < static_cast<int>(themeActions_.size()); ++index)
    {
        auto* tile{new QFrame{themeCard}};
        tile->setProperty("toneferryThemeTile", true);
        auto* tileLayout{new QHBoxLayout{tile}};
        tileLayout->setContentsMargins(2, 2, 2, 2);
        auto* choice{
            new ThemeChoice{themeActions_[index]->text(), tile}
        };
        choice->setMinimumHeight(48);
        tileLayout->addWidget(choice);
        themeChoices_->addButton(choice, index);
        themeTiles_->addWidget(tile, index / 2, index % 2);
        choice->installEventFilter(this);
        connect(choice, &QRadioButton::toggled, tile,
                [tile](bool checked) { set_frame_state(*tile, "toneferrySelected", checked); });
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
    for (int index{}; index < fontScale_.count(); ++index)
        settingsFontScale_.addItem(fontScale_.itemText(index), fontScale_.itemData(index));
    settingsFontScale_.setEnabled(false);
    scaleRow->addWidget(settings_focus_frame(settingsFontScale_, textCard));
    textLayout->addLayout(scaleRow);
    textLayout->addWidget(new fluent::layout::Divider{Qt::Horizontal, textCard});
    settingsFontStatus_.setObjectName(QStringLiteral("settingsFontStatus"));
    settingsFontStatus_.setWordWrap(true);
    settingsFontStatus_.setFocusPolicy(Qt::ClickFocus);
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
    animations->setToolTip(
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
    connect(&reduceStageMotion_, &QCheckBox::clicked, this, [this](bool checked) {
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
    toggle->setToolTip(text("Show navigation focus outlines and keep full-screen playback controls visible."));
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
    appearanceStatus_.setFocusPolicy(Qt::ClickFocus);
    appearanceStatus_.setWordWrap(true);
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
    settingsSourceState_.setWordWrap(true);
    settingsSourceState_.setFocusPolicy(Qt::ClickFocus);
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
    connect(&settingsSourceAction_, &QPushButton::clicked, &toggle_, &QPushButton::click);
    connect(&settingsShortcut_, &QShortcut::activated, this,
            [this] { open_settings(settingsCategories_.currentIndex()); });
    show_settings_category(0);
    settingsViewport_->installEventFilter(this);
}

void LocalPlaybackView::set_frame_state(QWidget& frame, const char* property, bool value)
{
    frame.setProperty(property, value);
    frame.style()->unpolish(&frame);
    frame.style()->polish(&frame);
    frame.update();
}

void LocalPlaybackView::arrange_theme_tiles(int viewportWidth)
{
    /* en: The scroll viewport can shrink even when the four-column card still has a wider size hint.
       zh_CN: 即使四列卡片的建议宽度较大，滚动视口也可以缩窄。 */
    int tileWidth{};
    for (auto* choice : themeChoices_->buttons())
        tileWidth = std::max(tileWidth, choice->parentWidget()->minimumSizeHint().width());
    /* en: At minimum width the compact rail leaves at most 896 px. Keep two columns
       there regardless of the platform scrollbar thickness or visibility.
       zh_CN: 最小窗口扣除紧凑侧栏后最多剩 896 像素，滚动条粗细与显隐不应让此处切回四列。 */
    const int columns{viewportWidth > minimumWidth() - 64 && viewportWidth >= 300 + 4 * tileWidth ? 4 : 2};
    if (columns == themeTileColumns_)
        return;
    themeTileColumns_ = columns;
    for (int index{}; index < static_cast<int>(themeActions_.size()); ++index)
    {
        auto* tile{themeChoices_->button(index)->parentWidget()};
        themeTiles_->removeWidget(tile);
        themeTiles_->addWidget(tile, index / columns, index % columns);
    }
}

void LocalPlaybackView::show_settings_category(int index)
{
    settingsCategories_.setCurrentIndex(index);
    appearanceCategory_.setChecked(index == 0);
    sourcesCategory_.setChecked(index == 1);
    devicesCategory_.setChecked(index == 2);
    diagnosticsCategory_.setChecked(index == 3);
    if (index == 3)
        refresh_diagnostics();
}

void LocalPlaybackView::open_settings(int category)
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

void LocalPlaybackView::setup_device_settings()
{
    auto* devices{new QWidget{&settingsCategories_}};
    auto* layout{new QVBoxLayout{devices}};
    layout->setContentsMargins(0, 0, 0, 0);
    auto* output{card(devices)};
    auto* details{new QVBoxLayout{output}};
    details->setContentsMargins(16, 14, 16, 14);
    details->addWidget(section_title(text("Audio output"), output));
    auto* route{
        new fluent::textfields::Label{text("Output policy: Follow system default"), output}
    };
    route->setTextColorRole(fluent::textfields::Label::TextColorRole::Primary);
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
        new fluent::textfields::Label{text("To use another device, change the default in your system sound settings, "
                                           "then restart ToneFerry."),
                                      output}
    };
    guidance->setTextColorRole(fluent::textfields::Label::TextColorRole::Primary);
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

void LocalPlaybackView::setup_diagnostics()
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
    diagnosticsCategory_.setObjectName(QStringLiteral("diagnosticsCategory"));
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
        if (!pump_.isActive() && !fontPump_.isActive() && !libraryPump_.isActive())
            static_cast<void>(poll_snapshot());
    });
    refresh_diagnostics();
}

void LocalPlaybackView::show_diagnostic_feedback(const QString& message)
{
    diagnosticFeedback_.setText(message);
    diagnosticFeedback_.show();
    if (diagnosticFeedback_.isVisible())
    {
        QAccessibleAnnouncementEvent announcement{&diagnosticFeedback_, message};
        QAccessible::updateAccessibility(&announcement);
    }
}

void LocalPlaybackView::check_storage()
{
    if (closing_ || diagnosticsPump_.isActive())
        return;
    diagnosticStorage_.setText(text("Local storage: Checking…"));
    diagnosticFeedback_.hide();
    if (checkStorage_.hasFocus())
        diagnosticStorage_.setFocus();
    checkStorage_.setEnabled(false);
    diagnosticsPump_.start(10);
    auto complete{[window = QPointer<LocalPlaybackView>{this}](app::Status result) noexcept {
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

bool LocalPlaybackView::output_unavailable() const
{
    const auto& snapshot{playback_.state().snapshot_};
    return deviceStartupFailed_ || snapshot.state_ == arch::LocalPlaybackState::OutputClosed ||
           snapshot.error_ == domain::ErrorCode::AudioDeviceUnavailable ||
           snapshot.messageKey_.starts_with("audio.output_");
}

void LocalPlaybackView::refresh_diagnostics()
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

void LocalPlaybackView::refresh_device_settings()
{
    const auto* output{session_.opened_audio_output()};
    const bool  error{output_unavailable()};
    /* en: The bound output is the route opened by Audio, never a fresh system-default lookup from UI.
       zh_CN: 使用 Audio 已打开的路由，而不是由 UI 重新查询系统默认设备。 */
    const auto name{output && !output->deviceName_.empty() ? QString::fromUtf8(output->deviceName_) : QString{}};
    const auto title{error     ? (name.isEmpty() ? text("Audio output unavailable") : text("Unavailable: %1").arg(name))
                     : !output ? text("No output has been opened")
                     : name.isEmpty() ? text("System default device (name not reported)")
                                      : name};
    const auto details{
        error    ? text("Check the default output and restart ToneFerry.")
        : output ? text("Negotiated format: %1 Hz · %2")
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

void LocalPlaybackView::refresh_settings_source()
{
    const auto state{session_.plugins().local_source_state()};
    using enum app::PluginViewState;
    const auto summary{state == Enabled                          ? text("Available · Offline playback")
                       : state == Disabled                       ? text("Disabled")
                       : state == Enabling || state == Disabling ? text("Changing source state…")
                                                                 : text("Unavailable · Check the local provider")};
    sourceState_.setText(summary);
    stageSourceState_.setText(summary);
    settingsSourceState_.setText(summary);
    settingsSourceAction_.setText(toggle_.isHidden() ? text("Local source unavailable") : toggle_.text());
    const bool enabled{!closing_ && toggle_.isEnabled() && !toggle_.isHidden() && !sourceRequest_};
    if (!enabled && settingsSourceAction_.hasFocus())
        settingsSourceState_.setFocus();
    settingsSourceAction_.setEnabled(enabled);
    if (enabled && settingsSourceState_.hasFocus() && state != app::PluginViewState::Unavailable)
        settingsSourceAction_.setFocus();
}

void LocalPlaybackView::apply_appearance(domain::AppearancePreferences committed)
{
    const bool themeChanged{committed.theme_ != appearance_.theme_};
    const bool accessibilityChanged{committed.accessibilityMode_ != appearance_.accessibilityMode_};
    appearance_ = committed;
    update_motion();
    /* en: The Fluent switch emits toggled on programmatic changes too. Restore the committed value
       while saving, and refresh navigation styles only after a successful receipt or reload.
       zh_CN: Fluent 开关在程序设置时也发出 toggled。保存期间还原已提交值，回执成功或重新加载后才刷新导航样式。 */
    {
        const QSignalBlocker blocker{accessibilitySwitch_};
        static_cast<fluent::basicinput::ToggleSwitch*>(accessibilitySwitch_)->setIsOn(committed.accessibilityMode_);
    }
    if (accessibilityChanged)
    {
        setProperty("accessibilityMode", committed.accessibilityMode_);
        stageControls_->set_accessibility_mode(committed.accessibilityMode_);
    }
    const auto index{static_cast<int>(committed.theme_)};
    themeActions_[index]->setChecked(true);
    if (auto* choice{themeChoices_->button(index)})
        choice->setChecked(true);
    followMotion_.setChecked(committed.motion_ == domain::ReducedMotion::System);
    if (themeChanged || accessibilityChanged)
        update_theme();
}

void LocalPlaybackView::choose_theme(int index)
{
    auto requested{appearance_};
    requested.theme_ = static_cast<domain::AppearanceTheme>(index);
    save_appearance(requested);
}

void LocalPlaybackView::set_appearance_busy(bool busy)
{
    /* en: All editors share a single revision. Park focus before disabling the origin, and
       never reclaim it if the user moved to another page or control while waiting.
       zh_CN: 所有编辑入口共享同一修订号。禁用前暂存焦点，等待期间若用户切页或移走焦点则不抢回。 */
    auto*      focus{focusWidget()};
    const auto buttons{themeChoices_->buttons()};
    if (busy &&
        (focus == &skin_ || focus == animationSwitch_ || focus == &followMotion_ || focus == accessibilitySwitch_ ||
         focus == &reduceStageMotion_ || buttons.contains(qobject_cast<QAbstractButton*>(focus))))
    {
        appearanceFocus_ = focus;
        if (appearanceStatus_.isVisible())
            appearanceStatus_.setFocus();
        else
            park_focus();
    }
    const bool enabled{!busy && !closing_ && session_.appearance().has_value()};
    for (auto* action : themeActions_)
        action->setEnabled(enabled);
    for (auto* button : buttons)
        button->setEnabled(enabled);
    skin_.setEnabled(enabled);
    animationSwitch_->setEnabled(enabled);
    followMotion_.setEnabled(enabled);
    reduceStageMotion_.setEnabled(enabled);
    const bool writable{enabled && startupSucceeded_ && session_.font_scale().has_value()};
    accessibilitySwitch_->setEnabled(writable);
    settingsFontScale_.setEnabled(writable);
    fontScale_.setEnabled(writable);
    if (!busy)
    {
        if (appearanceFocus_ && appearanceFocus_->isVisible() && appearanceFocus_->isEnabled() &&
            (appearanceStatus_.hasFocus() || status_.hasFocus()))
            appearanceFocus_->setFocus();
        appearanceFocus_.clear();
    }
}

void LocalPlaybackView::save_appearance(domain::AppearancePreferences requested)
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
    if (requested == appearance_ || !settingsVM_.begin_appearance())
        return;
    appearanceStatus_.setText(text("Saving appearance…"));
    appearanceStatus_.show();
    set_appearance_busy(true);
    fontPump_.start(10);
    const auto complete{[window = QPointer<LocalPlaybackView>{this}](app::Status result) {
        if (!window || window->closing_)
            return;
        window->fontPump_.stop();
        const auto outcome{window->settingsVM_.finish(result)};
        if (const auto committed{window->session_.appearance()})
            window->apply_appearance(*committed);
        if (const auto scale{window->session_.font_scale()}; scale && outcome == SettingsViewModel::Outcome::Conflict)
            window->apply_font_scale(*scale);
        const auto message{result ? text("Appearance saved.") : text("Appearance could not be saved. Try again.")};
        window->appearanceStatus_.setText(message);
        window->set_appearance_busy(false);
        if (!result && !window->appearanceStatus_.isVisible())
            window->show_status(message);
    }};
    if (auto submitted{session_.set_appearance(requested, complete)}; !submitted)
        complete(std::move(submitted));
}

void LocalPlaybackView::update_theme()
{
    using enum domain::AppearanceTheme;
    const bool        stage{fullscreen_.isVisible()};
    const bool        dark{stage || appearance_.theme_ == Dark ||
                           (appearance_.theme_ == System && systemScheme_ == Qt::ColorScheme::Dark)};
    const auto        palette{apply_desktop_theme(*this,
                                                  appearance_.theme_ == HighContrast ? QStringLiteral("highContrast")
                                                  : dark                             ? QStringLiteral("dark")
                                                                                     : QStringLiteral("light"),
                                                  stage)};
    const QJsonObject field{
        {"controlDefault", palette.alternateBase().color().name()  },
        {"textTertiary",   palette.placeholderText().color().name()}
    };
    static_cast<fluent::textfields::LineEdit*>(searchField_)
        ->setThemeOverrides({
            {"light",    field},
            {"dark",     field},
            {"contrast", field}
    });
    /* en: Keep short switch captions legible while an appearance write disables both switches.
       zh_CN: 外观写入期间两个开关都会禁用，保持短状态文字清晰可读。 */
    const QJsonObject caption{
        {"textDisabled", palette.text().color().name()}
    };
    for (auto* control : {animationSwitch_, accessibilitySwitch_})
        static_cast<fluent::basicinput::ToggleSwitch*>(control)->setThemeOverrides({
            {"light",    caption},
            {"dark",     caption},
            {"contrast", caption}
        });
    update_shell_icons(palette);
    /* en: Item brushes use the semantic colors directly; the native view palette can resolve to system blue.
       zh_CN: 列表项画刷直接取语义色，原生视图的调色板可能解析成系统蓝色。 */
    lyricHighlightText_    = palette.highlight();
    lyricHighlightSurface_ = palette.alternateBase();
    mark_lyric(shownLine_, true);
}

void LocalPlaybackView::apply_font_scale(int percent)
{
    /* en: Always scale the original point or pixel size, not the previous selection.
     * zh_CN: 始终按初始点数或像素字号换算，不在上次选择的字号上叠加。
     */
    const auto ratio{percent / 100.0};
    auto       scaled{originalFont_};
    if (originalFont_.pixelSize() > 0)
    {
        scaled.setPixelSize(qRound(originalFont_.pixelSize() * ratio));
    }
    else
    {
        scaled.setPointSizeF(originalFont_.pointSizeF() * ratio);
    }
    setFont(scaled);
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
    status_.setFont(scaled);
    followMotion_.setFont(followMotion_.themeFont().toQFont());
    update_heading_fonts();
    if (recentRows_.rowCount() > 0)
        recentPlays_.setMinimumHeight(recentPlays_.sizeHintForRow(0) + 2 * recentPlays_.frameWidth());
    fontScale_.setCurrentIndex(fontScale_.findData(percent));
    settingsFontScale_.setCurrentIndex(settingsFontScale_.findData(percent));
    arrange_theme_tiles(settingsViewport_->width());
    /* en: Measure the new font after nested layouts discard their cached button widths.
       zh_CN: 等内层布局丢弃按钮的旧宽度后再按新字号测量。 */
    QMetaObject::invokeMethod(this, [this] { arrange_player_columns(); }, Qt::QueuedConnection);
    update_lyrics_font();
}

void LocalPlaybackView::save_font_scale(int percent)
{
    const auto saved{session_.font_scale()};
    if (closing_ || !saved)
        return;
    /* en: Activation already moved the combo. Keep the committed value visible until storage confirms.
     * zh_CN: 激活动作已改变下拉框选项；存储确认前仍显示已提交值。
     */
    fontScale_.setCurrentIndex(fontScale_.findData(*saved));
    settingsFontScale_.setCurrentIndex(settingsFontScale_.findData(*saved));
    if (!settingsVM_.begin_font_scale(saved, percent))
        return;
    settingsFontStatus_.setText(text("Saving font size…"));
    settingsFontStatus_.show();
    if (settingsFontScale_.hasFocus())
        settingsFontStatus_.setFocus();
    fontScaleStatus_.setText(text("Saving font size…"));
    fontScaleStatus_.show();
    if (fontScale_.hasFocus())
    {
        fontScaleStatus_.setFocus();
    }
    set_appearance_busy(true);
    fontPump_.start(10);
    const auto complete = [window = QPointer<LocalPlaybackView>{this}](app::Status result) {
        if (!window || window->closing_)
        {
            return;
        }
        window->fontPump_.stop();
        const auto outcome{window->settingsVM_.finish(result)};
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
        using enum SettingsViewModel::Outcome;
        if (outcome != Failed)
        {
            window->apply_font_scale(*current);
            if (const auto appearance{window->session_.appearance()})
                window->apply_appearance(*appearance);
        }
        const auto message{outcome == Saved ? text("Font size saved.")
                           : outcome == Conflict
                               ? text("Font size changed elsewhere. Choose a size again to change it.")
                               : text("Font size could not be saved. Try again.")};
        window->fontScaleStatus_.setText(message);
        window->settingsFontStatus_.setText(message);
        window->set_appearance_busy(false);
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

} /* namespace tone_ferry::ui::desktop::view_detail */
