module;

#include <QApplication>
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
#include <QAccessibilityHints>
#endif
#include <QCloseEvent>
#include <QComboBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QLabel>
#include <QScreen>
#include <QShortcut>
#include <QSlider>
#include <QStyle>
#include <QStyleHints>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <FluentQt/FluentQt.h>
#include <FluentQt/components/basicinput/Button.h>
#include <FluentQt/components/foundation/MotionPolicy.h>
#include <FluentQt/components/foundation/ThemeRegistry.h>
#include <FluentQt/components/windowing/TitleBar.h>
#include <FluentQt/components/windowing/Window.h>

module ToneFerry.UI.Desktop.LocalPlayback;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.UI.Desktop.PlaybackViewModel;
import ToneFerry.UI.Desktop.LocalRoutes;
import ToneFerry.Platform.Arch.LocalPlaybackSession;
import ToneFerry.UI.Desktop.ViewSupport;
import ToneFerry.UI.Desktop.PlaybackStage;
import ToneFerry.UI.Desktop.PlaybackBar;
import ToneFerry.UI.Desktop.LibraryPage;
import ToneFerry.UI.Desktop.QueuePage;
import ToneFerry.UI.Desktop.SettingsPage;
import ToneFerry.UI.Desktop.Workspace;
import ToneFerry.UI.Desktop.HomePage;
import ToneFerry.UI.Desktop.Transport;
import ToneFerry.UI.Desktop.OpenRequests;

namespace tone_ferry::ui::desktop::view_detail
{
namespace app         = core::application;
namespace domain      = core::domain;
namespace arch        = platform::arch;
using LocalPlaybackVM = PlaybackViewModel<arch::LocalPlaybackSession>;

using ShellButton = fluent::basicinput::Button;

class LocalPlaybackView final : public fluent::windowing::Window
{
public:
    LocalPlaybackView(arch::LocalPlaybackSession& session, LocalPlaybackVM& playback, std::filesystem::path sample);
    app::Status start();
    app::Status open_files(std::vector<std::filesystem::path> files);
    app::Status shutdown();

    void set_media_refresh(std::function<void()> refresh)
    {
        if (!closing_)
            mediaRefresh_ = std::move(refresh);
    }

    void set_bus_availability(bool forwarding, bool media)
    {
        if (!closing_)
            settings_->set_bus_availability(forwarding, media);
    }

    void media_command_accepted(bool stopped)
    {
        if (closing_)
            return;
        if (stopped)
            batches_.clear();
        /* en: A remote command shares the UI clock. Restarting an active timer on every key repeat
         * could starve delivery. No simulated clicks or focus transfer are needed.
         * zh_CN: 外部命令共用 UI 时钟。按键连发时重复启动计时器会延误交付，
         * 唤醒已有轮询即可，无需模拟点击或转移焦点。 */
        if (!pump_.isActive())
            pump_.start(10);
    }

    void close_window()
    {
        QTimer::singleShot(0, &bindings_, [this] {
            if (!closing_)
                close();
        });
    }

private:
    void mount_components(QWidget& content, QVBoxLayout& shell);
    void bind_picker();

    void apply_appearance(domain::AppearancePreferences committed);
    void apply_font_scale(int percent);
    void update_heading_fonts();
    void update_theme();
    void update_motion();
    void changeEvent(QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    const arch::LocalPlaybackSnapshot& poll_snapshot(bool startup = false);
    void render_home();
    void set_playback_title(const QString& title = {});
    void closeEvent(QCloseEvent* event) override;

    void set_enabled(bool enabled);
    void show_time(int positionMs);
    void park_focus();
    void show_restored(std::uint32_t positionMs);

    arch::LocalPlaybackSession&                session_;
    LocalPlaybackVM&                           playback_;
    const std::filesystem::path                sample_;
    QWidget                                    workspace_{this};
    QTabWidget                                 pages_{&workspace_};
    QWidget                                    homePage_{this};
    ShellButton                                openDevices_{text("Output"), this};
    bool                                       deviceStartupFailed_{};
    bool                                       hasPlaybackTitle_{};
    domain::AppearancePreferences              appearance_{};
    HomeViewModel                              homeVM_;
    SearchViewModel                            searchVM_;
    QueueViewModel<arch::LocalPlaybackSession> queueVM_{session_};
    std::optional<domain::TrackId>             reselectTrack_;
    QLabel                                     status_{text("Choose a file or play the bundled sample."), this};
    ShellButton                                playSample_{text("Play sample"), this};
    ShellButton                                open_{text("Open file…"), this};
    ShellButton                                toggle_{text("Disable local source"), this};
    const QFont                                originalFont_{font()};
    QLabel                                     fontScaleLabel_{text("&Font size"), this};
    QComboBox                                  fontScale_{this};
    QLabel                                     fontScaleStatus_{this};
    ShellButton                                favoriteCurrent_{text("Add current track to favorites"), this};
    ShellButton                                libraryButton_{text("Favorites and recent plays…"), this};
    ShellButton                                resumeSaved_{text("Resume saved playback"), this};
    ShellButton                                pause_{text("Play"), this};
    ShellButton                                stop_{text("Stop playback"), this};
    QPushButton*                               returnFocus_{};
    QLabel                                     time_{this};
    QLabel                                     duration_{this};
    QShortcut                                  openShortcut_{QKeySequence::Open, this};
    QFileDialog                                picker_{this, text("Open local FLAC and optional lyrics")};
    QTimer                                     pump_;
    OpenRequests                               batches_;
    std::function<void()>                      mediaRefresh_;
    std::optional<bool>                        sourceRequest_;
    bool                                       retryDisable_{};
    bool                                       closing_{};
    QWidget                                    optionsBar_{this};
    ShellButton                                repeat_{text("Repeat off"), this};
    ShellButton                                shuffle_{text("Shuffle"), this};
    QSlider                                    volume_{Qt::Horizontal, &optionsBar_};
    ShellButton                                muted_{text("Mute"), &optionsBar_};
    ShellButton                                openQueue_{text("Queue"), this};
    ShellButton                                previous_{text("Previous"), this};
    ShellButton                                next_{text("Next"), this};
    std::optional<app::QueueInsertion>         queueInsertion_;
    /* en: Components die before their borrowed controls. Detach the stage observer first,
       then release the queue drawer before its stage and the stage before the shared slider.
       zh_CN: 组件先于借用的控件销毁。先撤销舞台观察器，队列抽屉先于舞台释放，舞台先于共享滑块释放。 */
    std::unique_ptr<Workspace>     routes_;
    std::unique_ptr<HomePage>      home_;
    std::unique_ptr<PlaybackBar>   bar_;
    std::unique_ptr<PlaybackStage> stage_;
    std::unique_ptr<QueuePage>     queue_;
    std::unique_ptr<LibraryPage>   library_;
    std::unique_ptr<SettingsPage>  settings_;
    std::unique_ptr<StageControls> stageControls_;
    std::optional<Transport>       transport_;
    /* en: Disconnect all shell bindings before their borrowed components, even if construction fails.
       zh_CN: 比借用组件更早断开窗口绑定，即使构造中断也能清理。 */
    QObject bindings_;
};

LocalPlaybackView::LocalPlaybackView(arch::LocalPlaybackSession& session, LocalPlaybackVM& playback,
                                     std::filesystem::path sample)
    : session_{session}, playback_{playback}, sample_{std::move(sample)}
{
    setObjectName(QStringLiteral("localPlaybackWindow"));
    setWindowTitle(QCoreApplication::applicationName());
    setMinimumSize(960, 600);
    QSize initial{1280, 800};
    if (const auto* screen{QApplication::primaryScreen()})
        initial = initial.boundedTo(screen->availableGeometry().size() - QSize{24, 48});
    resize(initial);
    /* en: Painted Mica tints the caption area independently of the app's solid surfaces.
           zh_CN: 模拟云母材质会单独染色窗口按钮区，与应用的纯色表面不一致。 */
    setBackdropEffect(fluent::windowing::BackdropEffect::Solid);
    setCustomWindowChromeEnabled(true);
    setCaptionButtonAccessibleNames(text("Minimize"), text("Maximize"), text("Close"), text("Restore"));
    setCaptionButtonToolTips(text("Minimize"), text("Maximize"), text("Close"), text("Restore"));
    auto* body{new QWidget{contentHost()}};
    setContentWidget(body);
    auto* shell{new QVBoxLayout{body}};
    shell->setContentsMargins(0, 0, 0, 0);
    shell->setSpacing(0);
    mount_components(*body, *shell);
    bind_picker();
    connect(&resumeSaved_, &QPushButton::clicked, &bindings_, [this] { transport_->begin_restored(true); });
    connect(&stop_, &QPushButton::clicked, &bindings_, [this] { batches_.clear(); });
    connect(&toggle_, &QPushButton::clicked, &bindings_, [this] {
        batches_.clear();
        routes_->clear_search();
    });
    connect(&pump_, &QTimer::timeout, &bindings_, [this] {
        transport_->on_tick();
        if (!closing_ && routes_->search_pending() && !pump_.isActive())
            pump_.start(10);
        if (!batches_.waiting() || closing_)
            return;
        auto batch{batches_.take(playback_.state().snapshot_,
                                 session_.plugins().local_source_state() == app::PluginViewState::Enabled)};
        if (batches_.waiting() && !pump_.isActive())
            pump_.start(10);
        if (batch.empty())
            return;
        auto first{std::move(batch.front())};
        batch.erase(batch.begin());
        transport_->begin(first, QString::fromStdString(first.filename().string()), open_, {}, std::move(batch));
    });
    connect(&pages_, &QTabWidget::currentChanged, &bindings_, [this] {
        routes_->refresh_navigation();
        library_->load_page();
    });
    /* en: Fluent controls inherit the same Qt classes. Opt only our native fallbacks
           into the shell's QSS before the first theme polish, leaving Fluent scroll bars untouched.
           zh_CN: Fluent 控件继承相同的 Qt 基类，首次应用主题前仅让自有原生回退控件
           显式启用窗口样式，保留 Fluent 滚动条自身配色。 */
    /* en: Styled parents can leave native status labels with system text on dark surfaces.
           Mark plain labels in the composed player only, excluding Fluent Label and later popups.
           zh_CN: 带样式的父控件可能让深色背景的原生状态标签沿用系统文字色。
           仅标记播放器内容中已有的普通标签，排除 Fluent Label 与后续弹层。 */
    for (auto* label : body->findChildren<QLabel*>())
        if (label->metaObject() == &QLabel::staticMetaObject)
            label->setProperty("toneferryFallback", true);
    fontScale_.setProperty("toneferryFallback", true);
    volume_.setProperty("toneferryFallback", true);
    routes_->refresh_navigation();
    update_theme();
    update_heading_fonts();
    bar_->arrange_player_columns();
    stageControls_ = make_stage_controls(*this, bar_->slot(), bar_->frame(), stage_->widget(),
                                         {&queue_->stage_queue(), &stage_->source_panel(), &stage_->lyrics_panel()},
                                         stage_->reduce_motion());
    /* en: The single player owns the global motion and type scales for its lifetime. Restore
           the host defaults before another session creates a window in this process.
           zh_CN: 单一播放器在存活期间管理全局动效和字体比例；同进程的下一会话创建窗口前恢复宿主原值。 */
    connect(this, &QObject::destroyed, qApp,
            [motion = fluent::MotionPolicy::instance().mode(), scale = fluent::ThemeRegistry::instance().fontScale()] {
                fluent::MotionPolicy::instance().setMode(motion);
                auto& registry{fluent::ThemeRegistry::instance()};
                if (!qFuzzyCompare(registry.fontScale(), scale))
                {
                    registry.setFontScale(scale);
                    fluent::FluentElement::refreshTheme();
                }
            });
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
    if (const auto* hints{QApplication::styleHints()->accessibility()})
        connect(hints, &QAccessibilityHints::motionPreferenceChanged, &bindings_, [this] { update_motion(); });
#endif
    update_motion();
}

void LocalPlaybackView::changeEvent(QEvent* event)
{
    fluent::windowing::Window::changeEvent(event);
    if (event->type() == QEvent::StyleChange && stageControls_ && !closing_)
        update_motion();
}

void LocalPlaybackView::update_motion()
{
    using Mode = fluent::MotionPolicy::Mode;
    using enum domain::ReducedMotion;
    bool disable{appearance_.motion_ == On};
    if (appearance_.motion_ == System)
    {
        /* en: Qt 6.11 exposes only the style duration. On 6.12+ the platform can also signal
               reduced motion without changing styles. Neither input rewrites the stored preference.
               zh_CN: Qt 6.11 使用样式时长；6.12 起平台也可在样式不变时通知减少动效。两者都不回写偏好。 */
        disable = style()->styleHint(QStyle::SH_Widget_Animation_Duration, nullptr, this) == 0;
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
        if (const auto* hints{QApplication::styleHints()->accessibility()})
            disable = disable || hints->motionPreference() == Qt::MotionPreference::ReducedMotion;
#endif
    }
    /* en: Fluent Reduced still animates short transitions; the desktop contract requires zero duration.
           zh_CN: Fluent 的 Reduced 仍有短过渡，桌面契约要求时长为零。 */
    fluent::MotionPolicy::instance().setMode(disable ? Mode::Disabled : Mode::Full);
    /* en: System changes and failed saves must refresh both controls without submitting a new preference.
           zh_CN: 系统变化和保存失败都要同步两个控件，不能触发新的偏好写入。 */
    settings_->sync_motion(disable);
    stage_->reduce_motion().setChecked(disable);
}

void LocalPlaybackView::resizeEvent(QResizeEvent* event)
{
    fluent::windowing::Window::resizeEvent(event);
    titleBar()->setVisible(!stage_ || stage_->widget().isHidden());
    if (routes_)
        routes_->resize_navigation(width());
    if (bar_)
        bar_->arrange_player_columns();
}

void LocalPlaybackView::mount_components(QWidget& content, QVBoxLayout& shell)
{
    /* en: Allocate all endpoints before activating routes or signals. No callback can observe
       a missing peer when the first tab becomes current.
       zh_CN: 激活路由和信号前先创建全部端点，确保首个页签成为当前页时回调能找到关联组件。 */
    auto submit{[this](app::Status result) { queue_->submit_queue(std::move(result)); }};
    auto status{[this](const QString& message) { announce_status(status_, message); }};
    auto arrange{[this] { bar_->arrange_player_columns(); }};
    auto poll{[this] { static_cast<void>(poll_snapshot()); }};
    auto refreshSearch{[this] { routes_->refresh_search(); }};
    routes_   = make_workspace({
        .window_       = *this,
        .workspace_    = workspace_,
        .pages_        = pages_,
        .homePage_     = homePage_,
        .appearance_   = appearance_,
        .session_      = session_,
        .wakeSearch_   = [this] { media_command_accepted(false); },
        .searchVM_     = searchVM_,
        .queueVM_      = queueVM_,
        .submitQueue_  = submit,
        .showStatus_   = status,
        .chooseTheme_  = [this](int index) { settings_->choose_theme(index); },
        .openSettings_ = [this](int index) { settings_->open_settings(index); },
        .updateTheme_  = [this] { update_theme(); },
    });
    bar_      = make_playback_bar({
        .window_            = *this,
        .content_           = content,
        .playback_          = playback_,
        .closing_           = closing_,
        .time_              = time_,
        .duration_          = duration_,
        .favoriteCurrent_   = favoriteCurrent_,
        .status_            = status_,
        .resumeSaved_       = resumeSaved_,
        .previous_          = previous_,
        .pause_             = pause_,
        .next_              = next_,
        .stop_              = stop_,
        .openDevices_       = openDevices_,
        .openQueue_         = openQueue_,
        .optionsBar_        = optionsBar_,
        .repeat_            = repeat_,
        .shuffle_           = shuffle_,
        .muted_             = muted_,
        .volume_            = volume_,
        .changeOptions_     = [this](domain::PlaybackOptionsPatch patch) { queue_->change_options(patch); },
        .submitQueue_       = submit,
        .showStatus_        = status,
        .showTime_          = [this](int value) { show_time(value); },
        .compactNavigation_ = [this](bool stacked) { routes_->compact_navigation(stacked); },
        .openStage_         = [this](QWidget* opener) { stage_->show_fullscreen(true, opener); },
    });
    stage_    = make_playback_stage({
        .window_         = *this,
        .playback_       = playback_,
        .progress_       = bar_->progress(),
        .pause_          = pause_,
        .pump_           = pump_,
        .closing_        = closing_,
        .queuePanel_     = [this]() -> QWidget& { return queue_->stage_queue(); },
        .showStageQueue_ = [this](bool show, bool restore) { queue_->show_stage_queue(show, restore); },
        .setStageActive_ =
            [this](bool active) {
                workspace_.setVisible(!active);
                titleBar()->setVisible(!active);
                update_theme();
                stageControls_->set_active(active);
                bar_->set_stage_active(active);
            },
        .pollSnapshot_ = poll,
        .showStatus_   = status,
    });
    queue_    = make_queue_page({
        .owner_                 = *this,
        .pages_                 = pages_,
        .stage_                 = stage_->widget(),
        .setSource_             = [this](bool saved, const QString& title) { stage_->set_queue_source(saved, title); },
        .queueOverlay_          = [this](bool visible) { stage_->set_queue_overlay(visible); },
        .pump_                  = pump_,
        .closing_               = closing_,
        .playback_              = playback_,
        .queueVM_               = queueVM_,
        .optionsBar_            = optionsBar_,
        .shuffle_               = shuffle_,
        .muted_                 = muted_,
        .repeat_                = repeat_,
        .volume_                = volume_,
        .previous_              = previous_,
        .next_                  = next_,
        .openQueue_             = openQueue_,
        .openFile_              = open_,
        .resumeSaved_           = resumeSaved_,
        .time_                  = time_,
        .duration_              = duration_,
        .refreshNavigation_     = [this] { routes_->refresh_navigation(); },
        .updateFavoriteActions_ = [this] { library_->update_favorite_actions(); },
        .refreshSearch_         = refreshSearch,
        .focusSearch_           = [this] { routes_->focus_search(); },
        .chooseFile_ =
            [this](app::QueueInsertion insertion) {
                queueInsertion_ = insertion;
                picker_.open();
            },
        .setPlaybackTitle_ = [this](const QString& title) { set_playback_title(title); },
        .showStatus_       = status,
    });
    home_     = make_home_page({
        .page_            = homePage_,
        .open_            = open_,
        .playSample_      = playSample_,
        .toggle_          = toggle_,
        .libraryButton_   = libraryButton_,
        .fontScaleLabel_  = fontScaleLabel_,
        .fontScale_       = fontScale_,
        .fontScaleStatus_ = fontScaleStatus_,
        .activate_ =
            [this](HomeAction mode) {
                if (mode == HomeAction::ContinueSaved)
                    transport_->begin_restored(playback_.state().snapshot_.positionMs_ != 0);
                else if (mode == HomeAction::OpenQueue)
                    queue_->open_queue_page();
                else if (mode == HomeAction::ViewSources)
                    settings_->open_settings(1);
                else if (mode == HomeAction::ViewDevices)
                    settings_->open_settings(2);
                else if (mode == HomeAction::ViewDiagnostics)
                    settings_->open_settings(3);
                else
                    toggle_.click();
            },
    });
    library_  = make_library_page({
        .owner_           = *this,
        .pages_           = pages_,
        .homePage_        = homePage_,
        .refreshHomeRows_ = [this] { home_->show_recent(homeVM_); },
        .libraryButton_   = libraryButton_,
        .favoriteCurrent_ = favoriteCurrent_,
        .showStatus_      = status,
        .pump_            = pump_,
        .closing_         = closing_,
        .session_         = session_,
        .playback_        = playback_,
        .queueVM_         = queueVM_,
        .homeVM_          = homeVM_,
        .searchVM_        = searchVM_,
        .pollSnapshot_    = poll,
        .clearSearch_     = [this] { routes_->clear_search(); },
        .refreshSearch_   = refreshSearch,
        .chooseReplacement_ =
            [this](domain::TrackId track) {
                reselectTrack_ = track;
                queueInsertion_.reset();
                picker_.open();
            },
        .submitQueue_ = submit,
    });
    settings_ = make_settings_page({
        .session_           = session_,
        .window_            = *this,
        .open_              = open_,
        .toggle_            = toggle_,
        .openDevices_       = openDevices_,
        .skin_              = routes_->skin(),
        .fontScale_         = fontScale_,
        .fontScaleStatus_   = fontScaleStatus_,
        .status_            = status_,
        .reduceStageMotion_ = stage_->reduce_motion(),
        .themeActions_      = routes_->actions(),
        .showSettings_ =
            [this] {
                if (stage_->widget().isVisible())
                    stage_->show_fullscreen(false);
                pages_.setCurrentWidget(&settings_->widget());
            },
        .pollIfIdle_ =
            [this, poll] {
                if (!pump_.isActive())
                    poll();
            },
        .pollDiagnosticsIfIdle_ =
            [this, poll] {
                if (!pump_.isActive() && !library_->pump_active())
                    poll();
            },
        .arrangePlayer_ = arrange,
        .parkFocus_     = [this] { park_focus(); },
        .showStatus_    = status,
        .setSourceSummary_ =
            [this](const QString& summary) {
                home_->set_source(summary);
                stage_->set_source_state(summary);
            },
        .applyAppearance_ = [this](domain::AppearancePreferences value) { apply_appearance(value); },
        .applyScale_      = [this](int percent) { apply_font_scale(percent); },
        .outputUnavailable_ =
            [this] {
                const auto& snapshot{playback_.state().snapshot_};
                return deviceStartupFailed_ || snapshot.state_ == arch::LocalPlaybackState::OutputClosed ||
                       snapshot.error_ == domain::ErrorCode::AudioDeviceUnavailable ||
                       snapshot.messageKey_.starts_with("audio.output_");
            },
        .sourcePending_ = [this] { return sourceRequest_.has_value(); },
    });
    transport_.emplace(Transport{
        .window_        = *this,
        .session_       = session_,
        .playback_      = playback_,
        .closing_       = closing_,
        .resumeSaved_   = resumeSaved_,
        .pump_          = pump_,
        .progress_      = bar_->progress(),
        .open_          = open_,
        .playSample_    = playSample_,
        .toggle_        = toggle_,
        .pause_         = pause_,
        .stop_          = stop_,
        .status_        = status_,
        .time_          = time_,
        .duration_      = duration_,
        .picker_        = picker_,
        .returnFocus_   = returnFocus_,
        .sourceRequest_ = sourceRequest_,
        .retryDisable_  = retryDisable_,
        .sample_        = sample_,
        .pollSnapshot_  = [this]() -> const arch::LocalPlaybackSnapshot& { return poll_snapshot(); },
        .setEnabled_    = [this](bool enabled) { set_enabled(enabled); },
        .refreshSource_ = [this] { render_home(); },
        .setTitle_      = [this](const QString& title) { set_playback_title(title); },
        .arrangePlayer_ = arrange,
        .parkFocus_     = [this] { park_focus(); },
        .showRestored_  = [this](std::uint32_t pos) { show_restored(pos); },
        .showStatus_    = status,
        .showTime_      = [this](int pos) { show_time(pos); },
        .submitQueue_   = submit,
    });
    transport_->bind(bindings_);
    pages_.setObjectName(QStringLiteral("localRoutes"));
    pages_.addTab(&homePage_, text("Home"));
    pages_.addTab(&queue_->widget(), text("Queue"));
    pages_.addTab(&library_->widget(), text("Favorites"));
    pages_.addTab(&settings_->widget(), text("Settings"));
    pages_.setTabVisible(pages_.indexOf(&queue_->widget()), false);
    pages_.setTabVisible(pages_.indexOf(&library_->widget()), false);
    pages_.tabBar()->hide();
    routes_->setup_workspace(shell, queue_->widget(), library_->widget(), settings_->widget());
    accent_button(pause_);
    settings_->setup_settings();
    library_->setup_library();
    queue_->setup_queue();
    stage_->setup_fullscreen(shell, bar_->setup(), favoriteCurrent_);
    shell.addWidget(&bar_->slot());
    shell.addWidget(&queue_->status_widget());
    connect(&fontScale_, &QComboBox::activated, &bindings_,
            [this](int index) { settings_->save_font_scale(fontScale_.itemData(index).toInt()); });
}

void LocalPlaybackView::bind_picker()
{
    open_.setObjectName(QStringLiteral("openLocalFile"));
    open_.setIconGlyph(Typography::Icons::Folder);
    playSample_.setIconGlyph(Typography::Icons::Play);
    playSample_.setObjectName(QStringLiteral("playSample"));
    picker_.setWindowModality(Qt::WindowModal);
    picker_.setFileMode(QFileDialog::ExistingFiles);
    picker_.setNameFilter(text("FLAC with optional LRC lyrics (*.flac *.FLAC *.lrc)"));
    connect(&open_, &QPushButton::clicked, &bindings_, [this] {
        queueInsertion_.reset();
        picker_.open();
    });
    connect(&picker_, &QFileDialog::rejected, &bindings_, [this] {
        reselectTrack_.reset();
        queueInsertion_.reset();
    });
    connect(&openShortcut_, &QShortcut::activated, &open_, &QPushButton::click);
    connect(&picker_, &QFileDialog::filesSelected, &bindings_, [this](const QStringList& paths) {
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
                announce_status(status_, text("Select one FLAC file and, optionally, its matching .lrc file."));
                return;
            }
        }
        if (audio.isEmpty())
        {
            announce_status(status_, text("Select one FLAC file and, optionally, its matching .lrc file."));
            return;
        }
        const auto file{std::filesystem::path{QFile::encodeName(audio).constData()}};
        if (lyrics)
        {
            auto expected{file};
            expected.replace_extension(".lrc");
            if (*lyrics != expected)
            {
                announce_status(status_, text("The .lrc file must share the FLAC file's name and folder."));
                return;
            }
        }
        const auto name{QFileInfo{audio}.fileName()};
        if (favorite)
            queue_->submit_queue(queueVM_.reselect_favorite(*favorite, file, std::move(lyrics)));
        else if (insertion)
            queue_->submit_queue(queueVM_.queue_file(file, name.toUtf8().toStdString(), *insertion, std::move(lyrics)));
        else
            transport_->begin(file, name, open_, std::move(lyrics));
    });
    connect(&playSample_, &QPushButton::clicked, &bindings_,
            [this] { transport_->begin(sample_, text("Bundled sample"), playSample_); });
}

void LocalPlaybackView::set_playback_title(const QString& title)
{
    hasPlaybackTitle_ = !title.isEmpty();
    const auto display{hasPlaybackTitle_         ? title
                       : queueVM_.rows().empty() ? text("No track playing")
                                                 : text("No track selected")};
    bar_->set_title(display, hasPlaybackTitle_);
    stage_->set_title(display, hasPlaybackTitle_);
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
    const bool wasEmpty{queueVM_.rows().empty()};
    queue_->refresh_queue(snapshot.queue_, previousItem != snapshot.queue_.playbackItem_);
    /* en: A queue edit can change the placeholder without changing the current ID. Preserve
       sample and pending file titles even when neither has a committed queue ID.
       zh_CN: 队列编辑可能只改变占位文案。样例和待确认文件即使没有已提交的队列 ID 也要保留曲名。 */
    if (!hasPlaybackTitle_ && wasEmpty != queueVM_.rows().empty() && previousItem == snapshot.queue_.playbackItem_)
        set_playback_title();
    settings_->refresh_device_settings();

    if (stage_->widget().isVisible())
        stage_->refresh_fullscreen();
    render_home();
    if (!startup && pages_.currentWidget() == &homePage_ && snapshot.queue_.revision_ &&
        previousPhase != snapshot.state_ &&
        (snapshot.state_ == arch::LocalPlaybackState::Playing || snapshot.state_ == arch::LocalPlaybackState::Finished))
        library_->refresh_home();
    if (mediaRefresh_)
        mediaRefresh_();
    return snapshot;
}

void LocalPlaybackView::render_home()
{
    const auto source{session_.plugins().local_source_state()};
    const auto mode{homeVM_.action(source, playback_.state(), !queueVM_.rows().empty(), retryDisable_)};
    const auto id{playback_.state().snapshot_.queue_.playbackItem_};
    const auto item{std::ranges::find(queueVM_.rows(), id, &arch::LocalQueueRowView::id_)};
    home_->render(mode, item == queueVM_.rows().end() ? QString{} : QString::fromUtf8(item->title_),
                  playback_.state().snapshot_.positionMs_, sourceRequest_.has_value());
    settings_->refresh_settings_source();
}

void LocalPlaybackView::set_enabled(bool enabled)
{
    open_.setEnabled(enabled);
    openShortcut_.setEnabled(enabled);
    playSample_.setEnabled(enabled && !sample_.empty());
    resumeSaved_.setEnabled(enabled);
    if (!enabled)
    {
        queue_->widget().setEnabled(false);
        optionsBar_.setEnabled(false);
    }
}

void LocalPlaybackView::show_time(int positionMs)
{
    time_.setText(playback_time(positionMs));
    duration_.setText(playback_time(bar_->progress().maximum()));
}

void LocalPlaybackView::park_focus()
{
    /* en: Focus the non-interactive status before disabling a control so Space cannot click a fallback button.
     * The label stays out of the Tab order; restore focus only if the user leaves it here.
     * zh_CN: 禁用控件前将焦点放到不可操作的状态标签，避免空格触发其他按钮。标签不进入 Tab 顺序；用户未移走焦点时才恢复。
     */
    status_.setFocus();
}

void LocalPlaybackView::show_restored(std::uint32_t positionMs)
{
    const auto id{playback_.state().snapshot_.queue_.playbackItem_};
    const auto row{std::ranges::find(queueVM_.rows(), id, &arch::LocalQueueRowView::id_)};
    set_playback_title(row == queueVM_.rows().end() ? text("Saved queue item") : QString::fromUtf8(row->title_));
    duration_.clear();
    time_.setText(positionMs ? playback_time(positionMs) : QString{});
    transport_->show_primary();
    resumeSaved_.setVisible(positionMs != 0);
    announce_status(status_, text("Paused"));
}

app::Status LocalPlaybackView::open_files(std::vector<std::filesystem::path> files)
{
    auto result{
        batches_.accept(std::move(files), playback_.state().snapshot_, closing_,
                        !sourceRequest_ && session_.plugins().local_source_state() == app::PluginViewState::Enabled)};
    if (!result)
        return result;
    if (isMinimized())
        setWindowState(windowState() & ~Qt::WindowMinimized);
    raise();
    activateWindow();
    if (batches_.waiting() && !pump_.isActive())
        pump_.start(10);
    return {};
}

app::Status LocalPlaybackView::start()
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
    /* en: Restoring a disabled source still starts the shell. Only explicit enable may unlock playback.
     * zh_CN: 恢复停用状态时窗口仍正常启动，只有用户明确启用后才开放播放操作。 */
    const bool disabled{started && session_.plugins().local_source_state() == app::PluginViewState::Disabled};
    set_enabled(started && !disabled);
    if (disabled)
        toggle_.setText(text("Enable local source"));
    toggle_.setEnabled(started.has_value());
    toggle_.setVisible(started.has_value());
    const auto percent{session_.font_scale()};
    const bool canEditScale{started && percent};
    fontScaleLabel_.setVisible(canEditScale);
    fontScale_.setVisible(canEditScale);
    fontScale_.setEnabled(canEditScale);
    settings_->set_startup(started.has_value(), canEditScale);
    if (const auto appearance{session_.appearance()})
        settings_->apply_appearance(*appearance);
    libraryButton_.setVisible(canEditScale);
    pages_.setTabVisible(pages_.indexOf(&library_->widget()), canEditScale);
    routes_->refresh_navigation();
    if (percent)
    {
        settings_->apply_font_scale(*percent);
    }
    if (!started)
    {
        /* en: A failed session cannot accept source commands. Link to the matching settings page instead.
           zh_CN: 启动失败的会话无法受理音源命令，首页改为进入对应的设置分类。 */
        const auto& error{started.error()};
        const bool  storage{error.messageKey_.starts_with("database.") || error.messageKey_.starts_with("settings.")};
        const auto  mode{deviceStartupFailed_                                    ? HomeAction::ViewDevices
                         : storage || error.code_ == domain::ErrorCode::Internal ? HomeAction::ViewDiagnostics
                                                                                 : HomeAction::ViewSources};
        home_->render(mode, {}, 0, false);
        status_.setText(
            deviceStartupFailed_ ? playback_error(domain::ErrorCode::AudioDeviceUnavailable)
            : storage ? text("Local settings could not be opened. Check the data directory and restart ToneFerry.")
            : error.code_ == domain::ErrorCode::Internal
                ? text("Local playback could not start. Restart ToneFerry.")
                : text("The signed local source is unavailable. Check the installed provider package."));
    }
    else
    {
        const auto& snapshot{poll_snapshot(true)};
        if (disabled)
        {
            transport_->show_primary();
            status_.setText(text("Local source disabled. Enable it to play files or the bundled sample."));
        }
        else if (snapshot.state_ == arch::LocalPlaybackState::Paused)
        {
            show_restored(snapshot.positionMs_);
            stop_.setEnabled(snapshot.queue_.canStop_);
        }
        else
        {
            transport_->show_primary();
            if (sample_.empty())
                status_.setText(text("The bundled sample is unavailable. You can still open a FLAC file."));
        }
    }
    if (started && canEditScale)
        library_->load_page();
    settings_->refresh_settings_source();
    settings_->refresh_device_settings();
    settings_->refresh_diagnostics();
    show();
    return started;
}

app::Status LocalPlaybackView::shutdown()
{
    closing_      = true;
    mediaRefresh_ = {};
    batches_.clear();
    stageControls_->set_active(false);
    settings_->stop();
    routes_->clear_search();
    library_->shutdown();
    stage_->shutdown();
    fontScale_.setEnabled(false);
    toggle_.setEnabled(false);
    settings_->refresh_settings_source();
    bar_->progress().setEnabled(false);
    pump_.stop();
    pause_.setEnabled(false);
    stop_.setEnabled(false);
    set_enabled(false);
    picker_.reject();
    return session_.shutdown();
}

void LocalPlaybackView::closeEvent(QCloseEvent* event)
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

void LocalPlaybackView::apply_appearance(domain::AppearancePreferences committed)
{
    const bool themeChanged{committed.theme_ != appearance_.theme_};
    const bool accessibilityChanged{committed.accessibilityMode_ != appearance_.accessibilityMode_};
    appearance_ = committed;
    update_motion();
    if (accessibilityChanged)
    {
        setProperty("accessibilityMode", committed.accessibilityMode_);
        stageControls_->set_accessibility_mode(committed.accessibilityMode_);
    }
    if (themeChanged || accessibilityChanged)
        update_theme();
}

void LocalPlaybackView::update_theme()
{
    using enum domain::AppearanceTheme;
    const bool stage{stage_->widget().isVisible()};
    const bool dark{appearance_.theme_ == Dark || (appearance_.theme_ == System && routes_->dark_system())};
    const auto palette{apply_desktop_theme(*this,
                                           appearance_.theme_ == HighContrast ? QStringLiteral("highContrast")
                                           : dark                             ? QStringLiteral("dark")
                                                                              : QStringLiteral("light"),
                                           stage)};
    routes_->apply_palette(palette);
    bar_->refresh_icons();
    settings_->apply_caption_color(palette.text().color());
    stage_->set_highlight(palette.text(), palette.highlight());
}

void LocalPlaybackView::apply_font_scale(int percent)
{
    scale_window_font(*this, originalFont_, percent);
    status_.setFont(font());
    update_heading_fonts();
    library_->refresh_row_height();
    QMetaObject::invokeMethod(&bindings_, [this] { bar_->arrange_player_columns(); }, Qt::QueuedConnection);
    stage_->update_lyrics_font();
}

void LocalPlaybackView::update_heading_fonts()
{
    refresh_control_fonts(*this, stage_->widget());
    settings_->update_settings_fonts();
    routes_->update_fonts();
    stage_->update_stage_title();
}

} /* namespace tone_ferry::ui::desktop::view_detail */

namespace tone_ferry::ui::desktop
{
class LocalPlayback::Impl final
{
public:
    Impl(platform::arch::LocalPlaybackSession&                    session,
         PlaybackViewModel<platform::arch::LocalPlaybackSession>& playback, std::filesystem::path sample)
        : view_{session, playback, std::move(sample)}
    {
    }

    view_detail::LocalPlaybackView view_;
};

LocalPlayback::LocalPlayback(platform::arch::LocalPlaybackSession& session, view_detail::LocalPlaybackVM& playback,
                             std::filesystem::path sample)
{
    /* en: Caption buttons resolve their icon font during Window construction, before the view body runs.
       zh_CN: 窗口控制按钮在 Window 构造时解析图标字体，早于视图构造函数体。 */
    static const bool kResourcesReady{fluent::initializeResources()};
    if (!kResourcesReady)
        throw FluentResourceError{};
    impl_ = std::make_unique<Impl>(session, playback, std::move(sample));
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

core::application::Status LocalPlayback::start()
{
    return impl_->view_.start();
}

core::application::Status LocalPlayback::open_files(std::vector<std::filesystem::path> files)
{
    return impl_->view_.open_files(std::move(files));
}

void LocalPlayback::set_media_refresh(std::function<void()> refresh)
{
    impl_->view_.set_media_refresh(std::move(refresh));
}

void LocalPlayback::set_bus_availability(bool forwarding, bool media)
{
    impl_->view_.set_bus_availability(forwarding, media);
}

void LocalPlayback::media_command_accepted(bool stopped)
{
    impl_->view_.media_command_accepted(stopped);
}

void LocalPlayback::close_window()
{
    impl_->view_.close_window();
}

core::application::Status LocalPlayback::shutdown()
{
    return impl_->view_.shutdown();
}

} /* namespace tone_ferry::ui::desktop */
