#pragma once

/* en: The view implementation is shared textually only at the Qt boundary. GCC rejects Qt's TU-local
 * declarations in a BMI even with the member bodies out of line. Keep Qt out of all module interfaces.
 * zh_CN: 仅在 Qt 边界以文本方式共享视图声明。即使成员体外置，GCC 也不接受 Qt 翻译单元局部声明进入 BMI。
 * Qt 类型不进入任何模块接口。 */

extern "C++"
{
    namespace tone_ferry::ui::desktop::view_detail
    {
    namespace app         = core::application;
    namespace domain      = core::domain;
    namespace arch        = platform::arch;
    using LocalPlaybackVM = PlaybackViewModel<arch::LocalPlaybackSession>;

    using ShellButton      = fluent::basicinput::Button;
    using ShellComboBox    = fluent::basicinput::ComboBox;
    using ShellRadioButton = fluent::basicinput::RadioButton;

    class RouteButton final : public QPushButton
    {
    public:
        using QPushButton::QPushButton;

    private:
        void initStyleOption(QStyleOptionButton* option) const override;
    };

    class ThemeChoice final : public ShellRadioButton
    {
    public:
        using ShellRadioButton::ShellRadioButton;

        /** en: Treat the full tile as a hit target without changing the radio's accessibility role.
        zh_CN: 让整张选项卡可点击，同时保留单选按钮的无障碍角色。 */
        bool hitButton(const QPoint& position) const override;
    };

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

    void accent_button(ShellButton& button, bool primary = true);
    QPalette apply_desktop_theme(QWidget& window, const QString& name, bool stageVisible);

    class StageControls final : public QObject, private QAccessible::ActivationObserver
    {
    public:
        /** en: On the UI thread, borrow the window and its widgets until destruction; any visible panel blocks fading.
         * zh_CN: 在界面线程借用窗口及其控件直至析构；任一面板可见时阻止淡出。 */
        StageControls(QWidget& owner, QWidget& slot, QWidget& frame, QWidget& stage, std::array<QWidget*, 3> panels,
                      QCheckBox& reduceMotion);

        ~StageControls() override;

        void set_active(bool active);

        void keep_for_status(bool keep);

        /** en: Apply the committed app preference on the UI thread, without changing system accessibility.
         * zh_CN: 在界面线程应用已提交的应用偏好，不修改系统无障碍状态。 */
        void set_accessibility_mode(bool enabled);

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
        const QCheckBox&        reduceMotion_;
        QGraphicsOpacityEffect* effect_{new QGraphicsOpacityEffect{&frame_}};
        QPropertyAnimation      fade_{effect_, "opacity"};
        QTimer                  idle_{this};
        bool                    active_{};
        bool                    statusPinned_{};
        bool                    accessibilityActive_{};
        bool                    accessibilityMode_{};
    };

    class SeekSlider final : public QSlider
    {
    public:
        using QSlider::QSlider;

    private:
        void mousePressEvent(QMouseEvent* event) override;

        void mouseReleaseEvent(QMouseEvent* event) override;
    };

    QString text(const char* message);
    QString playback_time(std::uint32_t milliseconds);
    bool needs_file_reselection(domain::ErrorCode code, std::string_view messageKey);
    QString playback_error(domain::ErrorCode code, std::string_view messageKey = {}, bool canRestartSaved = false);

    class LocalPlaybackView final : public fluent::windowing::Window
    {
    public:
        LocalPlaybackView(arch::LocalPlaybackSession& session, LocalPlaybackVM& playback, std::filesystem::path sample);

        ~LocalPlaybackView() override;

        app::Status start();

        app::Status shutdown();

    private:
        static QFrame* card(QWidget* parent);

        static QLabel* section_title(const QString& title, QWidget* parent,
                                     Typography::FontRole role = Typography::FontRole::Subtitle);

        void update_heading_fonts();

        void update_shell_icons(const QPalette& palette);

        void setup_search();

        void refresh_search();

        void setup_workspace(QVBoxLayout& shell);

        static constexpr int kPlayerColumnGap{16};
        static constexpr int kPlayerRowGap{6};

        void arrange_player_columns();

        void resizeEvent(QResizeEvent* event) override;

        void refresh_navigation();

        void setup_settings();

        static void set_frame_state(QWidget& frame, const char* property, bool value);

        void arrange_theme_tiles(int viewportWidth);

        void show_settings_category(int index);

        void open_settings(int category);

        void setup_device_settings();

        static QFrame* settings_focus_frame(QWidget& control, QWidget* parent);
        void setup_diagnostics();

        void show_diagnostic_feedback(const QString& message);

        void check_storage();

        bool output_unavailable() const;

        void refresh_diagnostics();

        void refresh_device_settings();

        void refresh_settings_source();

        void apply_appearance(domain::AppearancePreferences committed);

        void choose_theme(int index);

        void save_appearance(domain::AppearancePreferences requested);

        void set_appearance_busy(bool busy);

        void update_theme();

        void update_motion();

        void changeEvent(QEvent* event) override;

        void setup_stage_content(QGridLayout& body);

        void arrange_stage();

        void update_stage_title();

        void update_title_entry_name();

        void set_playback_title(const QString& title = {});

        void setup_fullscreen(QVBoxLayout& shell, QBoxLayout& player);

        bool eventFilter(QObject* target, QEvent* event) override;

        void show_fullscreen(bool visible, QWidget* opener = nullptr);

        void show_stage_source(bool visible, bool restoreFocus = true);

        void request_lyrics();

        void close_lyrics_settings();

        void adjust_lyrics_offset(std::optional<std::int32_t> step);

        void refresh_lyrics_settings();

        void refresh_fullscreen();

        void update_lyrics_font();

        void mark_lyric(std::optional<std::size_t> line, bool current);

        void follow_current_lyric();

        const arch::LocalPlaybackSnapshot& poll_snapshot(bool startup = false);

        void render_home(HomeAction mode);

        void load_page();

        void setup_stage_queue();

        void open_queue_page();

        void focus_queue_list(QListWidget& list);

        void focus_stage_queue();

        void show_stage_queue(bool visible, bool restoreFocus = true);

        void choose_queue_file(app::QueueInsertion insertion);

        void update_stage_queue_actions();

        void play_stage_queue_row();

        void remove_stage_queue_row();

        void setup_queue();

        void submit_queue(app::Status result);

        void show_queue_error(const domain::ServiceError& error);

        void show_options();

        void change_options(domain::PlaybackOptionsPatch patch);

        void render_queue_rows(QListWidget& list, std::optional<domain::QueueItemId> selected);

        void refresh_queue(const arch::LocalQueueControls& controls, bool itemChanged);

        void show_primary();

        void setup_library();

        void update_library();

        void use_favorite(bool play);

        void update_favorite_actions();

        void change_favorite(domain::TrackId track, bool favorite);

        void request_library(const LocalLibraryCommand& command);

        void closeEvent(QCloseEvent* event) override;

        void set_enabled(bool enabled);

        void apply_font_scale(int percent);

        void save_font_scale(int percent);

        void show_time(int positionMs);

        void park_focus();

        void show_status(const QString& message);

        void show_restored(std::uint32_t positionMs);

        void begin_restored(bool resumeSaved);

        void begin(const std::filesystem::path& path, const QString& title, QPushButton& trigger,
                   std::optional<std::filesystem::path> lyrics = {});

        arch::LocalPlaybackSession&   session_;
        LocalPlaybackVM&              playback_;
        const std::filesystem::path   sample_;
        QFrame                        shellHeader_{this};
        QWidget                       workspace_{this};
        QFrame                        navigation_{&workspace_};
        RouteButton                   navHome_{text("Home"), &navigation_};
        RouteButton                   navQueue_{text("Queue"), &navigation_};
        RouteButton                   navFavorites_{text("Favorites"), &navigation_};
        RouteButton                   navSettings_{text("Settings"), &navigation_};
        RouteButton                   navSourceSettings_{text("Manage sources"), &navigation_};
        ShellButton                   skin_{&shellHeader_};
        std::array<QAction*, 4>       themeActions_{};
        QTabWidget                    pages_{&workspace_};
        QWidget                       homePage_{this};
        QWidget                       settingsPage_{&pages_};
        QStackedWidget                settingsCategories_{&settingsPage_};
        RouteButton                   appearanceCategory_{text("Appearance"), &settingsPage_};
        RouteButton                   sourcesCategory_{text("Sources"), &settingsPage_};
        RouteButton                   devicesCategory_{text("Devices"), &settingsPage_};
        QLabel                        deviceName_{&settingsPage_};
        QLabel                        deviceDetails_{&settingsPage_};
        ShellButton                   openDevices_{text("Output"), this};
        bool                          deviceStartupFailed_{};
        bool                          startupSucceeded_{};
        RouteButton                   diagnosticsCategory_{text("Diagnostics"), &settingsPage_};
        QLabel                        diagnosticVersion_{&settingsPage_};
        QLabel                        diagnosticSource_{&settingsPage_};
        QLabel                        diagnosticOutput_{&settingsPage_};
        QLabel                        diagnosticStorage_{&settingsPage_};
        QLabel                        diagnosticFeedback_{&settingsPage_};
        ShellButton                   checkStorage_{text("Check local storage"), &settingsPage_};
        ShellButton                   copyDiagnostics_{text("Copy summary"), &settingsPage_};
        QTimer                        diagnosticsPump_;
        ShellComboBox                 settingsFontScale_{&settingsPage_};
        QLabel                        settingsFontStatus_{&settingsPage_};
        QWidget*                      animationSwitch_{};
        fluent::basicinput::CheckBox  followMotion_{text("Follow system"), &settingsPage_};
        QWidget*                      accessibilitySwitch_{};
        QPointer<QWidget>             appearanceFocus_;
        QLabel                        appearanceStatus_{&settingsPage_};
        QButtonGroup*                 themeChoices_{};
        QWidget*                      settingsViewport_{};
        QGridLayout*                  themeTiles_{};
        int                           themeTileColumns_{2};
        domain::AppearancePreferences appearance_{};
        Qt::ColorScheme               systemScheme_{Qt::ColorScheme::Unknown};
        QLabel                        settingsSourceState_{&settingsPage_};
        ShellButton                   settingsSourceAction_{text("Local source unavailable"), &settingsPage_};
        QShortcut                     settingsShortcut_{QKeySequence{Qt::CTRL | Qt::Key_Comma}, this};
        HomeViewModel                 homeVM_;

        QLineEdit*      searchField_{};
        SearchViewModel searchVM_;

        QueueViewModel<arch::LocalPlaybackSession> queueVM_{session_};
        FavoritesViewModel                         favoritesVM_;
        HomeAction                                 homeMode_{HomeAction::OpenFile};
        ShellButton                                homeAction_{this};
        QLabel                                     heroKicker_{this};
        QLabel                                     heroTitle_{this};
        QLabel                                     heroDetail_{this};
        QLabel                                     sourceState_{this};
        QLabel                                     homeRecentLabel_{text("Recent plays"), this};
        QStringListModel                           homeRows_;
        fluent::collections::ListView              homeRecent_{this};
        LocalLibraryService                        libraryService_{session_};
        LibraryRequests                            libraryRequests_;
        std::optional<domain::TrackId>             reselectTrack_;
        QVBoxLayout*                               playerLayout_{};
        QBoxLayout*                                playerColumns_{};
        QBoxLayout*                                playerOptions_{};
        QHBoxLayout*                               playerActions_{};
        StageEntryButton                           artworkEntry_{this};
        StageEntryButton                           titleEntry_{this};
        QString                                    trackTitle_{text("No track playing")};
        QLabel                                     title_{trackTitle_, this};
        QLabel                                     status_{text("Choose a file or play the bundled sample."), this};
        ShellButton                                playSample_{text("Play sample"), this};
        ShellButton                                open_{text("Open file…"), this};
        ShellButton                                toggle_{text("Disable local source"), this};
        const QFont                                originalFont_{font()};
        QLabel                                     fontScaleLabel_{text("&Font size"), this};
        QComboBox                                  fontScale_{this};
        QLabel                                     fontScaleStatus_{this};
        SettingsViewModel                          settingsVM_;
        QTimer                                     fontPump_;
        ShellButton                                libraryButton_{text("Favorites and recent plays…"), this};
        QWidget                                    libraryPage_{this};
        QWidget                                    libraryControls_{&libraryPage_};
        QListWidget                                favorites_{&libraryControls_};
        QStringListModel                           recentRows_;
        fluent::collections::ListView              recentPlays_{&libraryControls_};
        QLabel                                     recentLabel_{text("&Recent plays"), &libraryControls_};
        ShellButton                  addFavorite_{text("Add current track to favorites"), &libraryControls_};
        ShellButton                  removeFavorite_{text("Remove selected favorite"), &libraryControls_};
        fluent::basicinput::CheckBox recordHistory_{text("Record playback history"), &libraryControls_};
        ShellButton                  clearHistory_{text("Clear playback history…"), &libraryControls_};
        ShellButton                  playFavorite_{text("Play selected favorite"), &libraryControls_};
        ShellButton                  enqueueFavorite_{text("Add favorite to queue"), &libraryControls_};
        ShellButton                  reselectFavorite_{text("Choose replacement file…"), &libraryControls_};
        QLabel                       libraryStatus_{&libraryPage_};
        QTimer                       libraryPump_;
        ShellButton                  resumeSaved_{text("Resume saved playback"), this};
        ShellButton                  pause_{text("Pause"), this};
        ShellButton                  stop_{text("Stop playback"), this};
        QPushButton*                 returnFocus_{};
        QLabel                       time_{this};
        SeekSlider                   progress_{Qt::Horizontal, this};
        QShortcut                    openShortcut_{QKeySequence::Open, this};
        QFileDialog                  picker_{this, text("Open local FLAC and optional lyrics")};
        QTimer                       pump_;
        QWidget                      fullscreen_{this};
        ShellButton                  openFullscreen_{text("Full-screen playback"), this};
        ShellButton                  closeFullscreen_{text("Back to workspace"), &fullscreen_};
        QWidget                      stageBody_{&fullscreen_};
        QWidget                      stageContent_{&stageBody_};
        QWidget                      stageTrack_{&stageContent_};
        QLabel                       stageArtwork_{&stageTrack_};
        QWidget                      stageTrackDetails_{&stageTrack_};
        QLabel                       stageTrackTitle_{&stageTrackDetails_};
        ShellButton                  stageTrackSource_{text("Local source"), &stageTrackDetails_};
        QBoxLayout*                  stageTrackLayout_{};
        QBoxLayout*                  stageContentLayout_{};
        QWidget                      stageLyrics_{&stageContent_};
        QLabel                       lyricsStatus_{&stageLyrics_};
        QListWidget                  lyricsList_{&stageLyrics_};
        ShellButton                  retryLyrics_{text("Retry lyrics"), &stageLyrics_};
        QFrame                       stageSource_{&stageBody_};
        ShellButton                  closeStageSource_{text("Close sources"), &stageSource_};
        QLabel                       stageSourceState_{&stageSource_};
        QListWidget                  stageSourceList_{&stageSource_};
        QFrame                       stageQueue_{&stageBody_};
        QLabel                       stageQueueCount_{text("Queue (0)"), &stageQueue_};
        QLabel                       stageQueueEmpty_{text("Queue is empty."), &stageQueue_};
        ShellButton                  closeStageQueue_{text("Close queue"), &stageQueue_};
        QListWidget                  stageQueueList_{&stageQueue_};
        ShellButton                  stageQueueAdd_{text("Add to queue…"), &stageQueue_};
        ShellButton                  stageQueueNext_{text("Play next…"), &stageQueue_};
        ShellButton                  stageQueuePlay_{text("Play selected"), &stageQueue_};
        ShellButton                  stageQueueRemove_{text("Remove selected"), &stageQueue_};
        ShellButton                  openQueue_{text("Queue"), this};
        QShortcut                    queueShortcut_{QKeySequence{Qt::CTRL | Qt::Key_L}, this};
        ShellButton                  lyricsSettings_{text("Lyrics settings…"), &fullscreen_};
        fluent::basicinput::CheckBox reduceStageMotion_{text("Reduce motion"), &fullscreen_};
        QScrollArea                  lyricsSettingsPanel_{&stageBody_};
        ShellComboBox                lyricsSize_{&lyricsSettingsPanel_};
        QWidget                      lyricsOffsetControls_{&lyricsSettingsPanel_};
        QLabel                       lyricsOffsetValue_{&lyricsOffsetControls_};
        QLabel                       lyricsOffsetStatus_{&lyricsOffsetControls_};
        ShellButton                  lyricsEarlier_{text("Earlier +100 ms"), &lyricsOffsetControls_};
        ShellButton                  lyricsLater_{text("Later −100 ms"), &lyricsOffsetControls_};
        ShellButton                  resetLyricsOffset_{text("Reset"), &lyricsOffsetControls_};
        QShortcut                    fullscreenShortcut_{QKeySequence{Qt::CTRL | Qt::SHIFT | Qt::Key_F}, this};
        QShortcut                    leaveFullscreenShortcut_{QKeySequence{Qt::Key_Escape}, this};
        QShortcut                    windowFullscreenShortcut_{QKeySequence{Qt::Key_F11}, this};
        QPointer<QWidget>            workspaceFocus_;
        QPointer<QWidget>            offsetFocus_;
        QTimer                       followLyrics_;
        QBrush                       lyricHighlightText_;
        QBrush                       lyricHighlightSurface_;
        std::uint64_t                shownLyricsRevision_{};
        std::optional<std::size_t>   shownLine_;
        bool                         previewMoved_{};
        std::optional<bool>          sourceRequest_;
        bool                         retryDisable_{};
        bool                         closing_{};

        QWidget                      optionsBar_{this};
        QComboBox                    repeat_{&optionsBar_};
        fluent::basicinput::CheckBox shuffle_{text("Shuffle"), &optionsBar_};
        QLabel                       volumeIcon_{&optionsBar_};
        QSlider                      volume_{Qt::Horizontal, &optionsBar_};
        fluent::basicinput::CheckBox muted_{text("Mute"), &optionsBar_};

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

    } /* namespace tone_ferry::ui::desktop::view_detail */
}
