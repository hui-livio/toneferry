module;

#include <QAccessible>
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
#include <QAccessibilityHints>
#endif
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
#include <FluentQt/FluentQt.h>
#include <FluentQt/components/collections/ListView.h>
#include <FluentQt/components/scrolling/ScrollBar.h>

#include <FluentQt/components/basicinput/Button.h>
#include <FluentQt/components/basicinput/CheckBox.h>
#include <FluentQt/components/basicinput/ComboBox.h>
#include <FluentQt/components/basicinput/RadioButton.h>
#include <FluentQt/components/basicinput/ToggleSwitch.h>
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
import ToneFerry.UI.Desktop.LocalLibraryService;

#include "local_playback_view.hpp"

extern "C++"
{
    namespace tone_ferry::ui::desktop::view_detail
    {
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
        pages_.setObjectName(QStringLiteral("localRoutes"));
        pages_.addTab(&homePage_, text("Home"));
        pages_.addTab(&queueSection_, text("Queue"));
        pages_.addTab(&libraryPage_, text("Favorites"));
        pages_.addTab(&settingsPage_, text("Settings"));
        pages_.setTabVisible(pages_.indexOf(&queueSection_), false);
        pages_.setTabVisible(pages_.indexOf(&libraryPage_), false);
        pages_.tabBar()->hide();
        /* en: Install Fluent bars before wiring lyric drag and focus tracking to their signals.
           zh_CN: 在绑定歌词拖动及焦点跟踪信号前安装 Fluent 滚动条。 */
        for (auto* list : {&favorites_, &queueList_, &lyricsList_, &stageQueueList_, &stageSourceList_})
            list->setVerticalScrollBar(new fluent::scrolling::ScrollBar{Qt::Vertical, list});
        lyricsSettingsPanel_.setVerticalScrollBar(
            new fluent::scrolling::ScrollBar{Qt::Vertical, &lyricsSettingsPanel_});
        setup_workspace(*shell);
        auto* pageLayout{new QVBoxLayout{&homePage_}};
        pageLayout->setContentsMargins(0, 0, 0, 0);
        auto* scroll{new QScrollArea{&homePage_}};
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setVerticalScrollBar(new fluent::scrolling::ScrollBar{Qt::Vertical, scroll});
        scroll->setWidgetResizable(true);
        auto* homeContent{new QWidget{scroll}};
        homeContent->setObjectName(QStringLiteral("homeContent"));
        scroll->setWidget(homeContent);
        pageLayout->addWidget(scroll);
        auto* home{new QVBoxLayout{homeContent}};
        home->setContentsMargins(28, 22, 28, 22);
        home->setSpacing(16);
        home->addWidget(section_title(text("Home"), homeContent, Typography::FontRole::Title));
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
        homeRecent_.setModel(&homeRows_);
        homeRecent_.setEditTriggers(QAbstractItemView::NoEditTriggers);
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
        sourceCopy->addWidget(section_title(text("Local files"), sourceCard, Typography::FontRole::BodyStrong));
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
        playerLayout_ = new QVBoxLayout{playerSlot};
        playerLayout_->setContentsMargins(0, 0, 0, 0);
        auto* player{new QFrame{playerSlot}};
        player->setObjectName(QStringLiteral("playbackControls"));
        playerLayout_->addWidget(player);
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
            entry.setFluentStyle(ShellButton::Subtle);
            entry.setFocusVisual(false);
            entry.installEventFilter(this);
            connect(&entry, &QPushButton::clicked, this, [this, opener = &entry] { show_fullscreen(true, opener); });
            return frame;
        }};
        auto*      artworkEntryFrame{entryFrame(artworkEntry_)};
        artworkEntry_.setObjectName(QStringLiteral("openFullscreenFromArtwork"));
        artworkEntry_.setAccessibleName(text("Open full-screen playback from artwork"));
        artworkEntry_.setMinimumSize(40, 40);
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
        titleEntry_.setMinimumHeight(24);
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
        volumeIcon_.setObjectName(QStringLiteral("playbackVolumeIcon"));
        volume_.setAccessibleName(text("Volume percent"));
        volume_.setObjectName(QStringLiteral("playbackVolume"));
        volume_.setRange(0, 100);
        volume_.setTracking(false);
        muted_.setObjectName(QStringLiteral("playbackMuted"));
        optionsRow->addWidget(&shuffle_);
        optionsRow->addWidget(&repeat_);
        optionsRow->addWidget(&volumeIcon_);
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
        const auto shortcut{[this](Qt::Key key, auto action) {
            auto* binding{
                new QShortcut{QKeySequence{Qt::CTRL | key}, this}
            };
            binding->setAutoRepeat(key == Qt::Key_Up || key == Qt::Key_Down);
            if (key != Qt::Key_M)
            {
                /* en: Disable before shortcut dispatch so editors keep their native word navigation.
                   zh_CN: 在分派快捷键前禁用绑定，保留编辑框原生的按词移动操作。 */
                connect(qApp, &QApplication::focusChanged, binding, [binding](QWidget*, QWidget* focus) {
                    binding->setEnabled(!focus || !focus->testAttribute(Qt::WA_InputMethodEnabled));
                });
            }
            connect(binding, &QShortcut::activated, this, [this, action] {
                if (!closing_ && !optionsBar_.isHidden() && !volume_.isSliderDown())
                    action();
            });
        }};
        shortcut(Qt::Key_Left, [this] { previous_.click(); });
        shortcut(Qt::Key_Right, [this] { next_.click(); });
        shortcut(Qt::Key_M, [this] { muted_.click(); });
        const auto adjustVolume{[this](int step) {
            if (volume_.isEnabled())
                volume_.setValue(volume_.value() + step);
        }};
        shortcut(Qt::Key_Up, [adjustVolume] { adjustVolume(5); });
        shortcut(Qt::Key_Down, [adjustVolume] { adjustVolume(-5); });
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
                submit_queue(queueVM_.reselect_favorite(*favorite, file, std::move(lyrics)));
            else if (insertion)
                submit_queue(queueVM_.queue_file(file, name.toUtf8().toStdString(), *insertion, std::move(lyrics)));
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
        for (auto* list : {&favorites_, &queueList_, &lyricsList_, &stageQueueList_, &stageSourceList_})
            list->setProperty("toneferryFallback", true);
        for (auto* control : std::array<QWidget*, 4>{&fontScale_, &repeat_, &progress_, &volume_})
            control->setProperty("toneferryFallback", true);
        refresh_navigation();
        update_theme();
        update_heading_fonts();
        arrange_player_columns();
        stageControls_ = std::make_unique<StageControls>(
            *this, *playerSlot, *player, fullscreen_,
            std::array<QWidget*, 3>{&stageQueue_, &stageSource_, &lyricsSettingsPanel_}, reduceStageMotion_);

        /* en: The single player owns the global motion and type scales for its lifetime. Restore
           the host defaults before another session creates a window in this process.
           zh_CN: 单一播放器在存活期间管理全局动效和字体比例；同进程的下一会话创建窗口前恢复宿主原值。 */
        connect(
            this, &QObject::destroyed, qApp,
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
            connect(hints, &QAccessibilityHints::motionPreferenceChanged, this, [this] { update_motion(); });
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
        const QSignalBlocker blocker{animationSwitch_};
        static_cast<fluent::basicinput::ToggleSwitch*>(animationSwitch_)->setIsOn(!disable);
        reduceStageMotion_.setChecked(disable);
    }

    LocalPlaybackView::~LocalPlaybackView()
    {
        /* en: Removing member pages emits currentChanged before QObject disconnects the window receiver.
 * zh_CN: 成员页面销毁时会发出 currentChanged，此时 QObject 尚未断开窗口接收者。 */
        disconnect(&pages_, nullptr, this, nullptr);
        disconnect(&favorites_, nullptr, this, nullptr);
        disconnect(&queueList_, nullptr, this, nullptr);
        disconnect(&stageQueueList_, nullptr, this, nullptr);
        artworkEntry_.removeEventFilter(this);
        titleEntry_.removeEventFilter(this);
        fullscreen_.removeEventFilter(this);
        progress_.removeEventFilter(this);
        stageContent_.removeEventFilter(this);
        stageTrackTitle_.removeEventFilter(this);
        settingsViewport_->removeEventFilter(this);
        for (auto* button : themeChoices_->buttons())
            button->removeEventFilter(this);
        lyricsList_.removeEventFilter(this);
        lyricsList_.viewport()->removeEventFilter(this);
        disconnect(lyricsList_.verticalScrollBar(), nullptr, this, nullptr);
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
        accessibilitySwitch_->setEnabled(canEditScale);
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

    app::Status LocalPlaybackView::shutdown()
    {
        closing_ = true;
        fontPump_.stop();
        libraryPump_.stop();
        diagnosticsPump_.stop();
        checkStorage_.setEnabled(false);
        copyDiagnostics_.setEnabled(false);
        followLyrics_.stop();
        stageControls_->set_active(false);
        libraryRequests_.invalidate();
        fontScale_.setEnabled(false);
        settingsFontScale_.setEnabled(false);
        accessibilitySwitch_->setEnabled(false);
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

    } /* namespace tone_ferry::ui::desktop::view_detail */
}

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

core::application::Status LocalPlayback::shutdown()
{
    return impl_->view_.shutdown();
}

} /* namespace tone_ferry::ui::desktop */
