#include <QAbstractAnimation>
#include <QAbstractItemModel>
#include <QAbstractItemView>
#include <QAccessible>
#include <QAction>
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QEnterEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGraphicsEffect>
#include <QHelpEvent>
#include <QInputMethodEvent>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMenu>
#include <QProcess>
#include <QProxyStyle>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSignalSpy>
#include <QSlider>
#include <QStyleHints>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolTip>
#include <QTranslator>
#include <QVariantAnimation>
#include <QtMultimedia/private/qplatformmediaintegration_p.h>
#include <catch2/catch_session.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <FluentQt/components/basicinput/Button.h>
#include <FluentQt/components/basicinput/ToggleSwitch.h>
#include <FluentQt/components/collections/ListView.h>
#include <FluentQt/components/dialogs_flyouts/ContentDialog.h>
#include <FluentQt/components/dialogs_flyouts/TeachingTip.h>
#include <FluentQt/components/foundation/MotionPolicy.h>
#include <FluentQt/components/foundation/ThemeRegistry.h>
#include <FluentQt/components/layout/Card.h>
#include <FluentQt/components/layout/Divider.h>
#include <FluentQt/components/layout/SettingGroup.h>
#include <FluentQt/components/status_info/ToolTip.h>
#include <FluentQt/components/textfields/AutoSuggestBox.h>
#include <FluentQt/components/textfields/Label.h>
#include <cerrno>
#include <csignal>
#include <sqlite3.h>
#include <sys/resource.h>
#include <sys/wait.h>

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;
import ToneFerry.Platform.Arch.Detail.DatabaseCall;
import ToneFerry.Platform.Arch.QtAudioOutput;
import ToneFerry.Platform.Arch.LocalPlaybackSession;
import ToneFerry.Platform.Arch.InstanceLock;
import ToneFerry.Test.MockAudioOutput;
import ToneFerry.Test.OfficialPluginFixture;
import ToneFerry.UI.Desktop.LocalPlayback;

#ifdef TONEFERRY_TEST_WRAP_UUID
/* en: Only the C++ test executable redirects the backend call. Worker threads keep using libuuid.
 * zh_CN: 仅在 C++ 测试程序中重定向后端调用，工作线程仍使用 libuuid。 */
static thread_local bool failNextUuid{};
extern "C" void __real_uuid_generate_random(unsigned char* bytes);

extern "C" void __wrap_uuid_generate_random(unsigned char* bytes)
{
    if (std::exchange(failNextUuid, false))
        throw std::runtime_error{"test UUID unavailable"};
    __real_uuid_generate_random(bytes);
}
#endif

namespace
{
namespace audio   = tone_ferry::core::audio;
namespace domain  = tone_ferry::core::domain;
namespace fixture = tone_ferry::test::official_plugin;
namespace arch    = tone_ferry::platform::arch;
namespace desktop = tone_ferry::ui::desktop;
using namespace std::chrono_literals;

class RecordingOutput final : public audio::IAudioOutput
{
public:
    /** en: Bound the retained PCM history in frames per track, including frames already consumed.
     * zh_CN: 按帧限制每曲保留的 PCM 历史，包含已消费的帧。 */
    explicit RecordingOutput(std::size_t captureLimit = 200'000)
        : mock_{
              captureLimit, {2, 0, 7}
    }
    {
    }

    audio::DeviceList enumerate_devices() const override
    {
        return mock_.enumerate_devices();
    }

    audio::OptionalDevice default_device() const override
    {
        return mock_.default_device();
    }

    std::shared_ptr<const audio::OutputDeviceView> linked_device() const noexcept override
    {
        return linked_;
    }

    std::string opened_device_name() const override
    {
        return deviceName_;
    }

    domain::Result<audio::PcmFormat> open(audio::DeviceSelection route, audio::PcmFormat format) override
    {
        ++opens_;
        if (missing_ ||
            (requireFixed_ && (route.mode_ != audio::DeviceRouteMode::Fixed || route.deviceId_ != "mock-default")))
            return std::unexpected(domain::ServiceError{.code_        = domain::ErrorCode::AudioDeviceUnavailable,
                                                        .messageKey_  = "test.device_missing",
                                                        .safeDetails_ = {}});
        return mock_.open(std::move(route), format);
    }

    domain::Result<audio::OutputTiming> query_timing() const override
    {
        if (failTiming_)
        {
            return std::unexpected(domain::ServiceError{
                .code_        = timingError_,
                .messageKey_  = timingError_ == domain::ErrorCode::Internal ? "test.timing_error" : "test.device_lost",
                .safeDetails_ = {}});
        }
        if (manualDrain_)
        {
            consumed_ += mock_.advance_frames(consume_.exchange(0));
        }
        auto timing{mock_.query_timing()};
        if (timing && estimatedTiming_)
        {
            timing->precise_ = false;
        }
        return timing;
    }

    audio::Status start() override
    {
        startGain_ = gain_.load();
        ++starts_;
        return mock_.start();
    }

    audio::Status pause() override
    {
        if (pauseGate_.valid())
            static_cast<void>(pauseGate_.wait_for(5s));
        auto paused{mock_.pause()};
        if (paused)
        {
            ++pauses_;
        }
        return paused;
    }

    audio::Status stop() override
    {
        ++stopAttempts_;
        if (stopGate_.valid())
        {
            static_cast<void>(stopGate_.wait_for(3s));
        }
        if (failStop_)
        {
            return std::unexpected(domain::ServiceError{.code_        = domain::ErrorCode::AudioDeviceUnavailable,
                                                        .messageKey_  = "test.stop_failed",
                                                        .safeDetails_ = {}});
        }
        const auto bytes{mock_.captured_bytes()};
        lastPcm_.assign(bytes.begin(), bytes.end());
        auto stopped{mock_.stop()};
        if (stopped)
        {
            ++stops_;
        }
        return stopped;
    }

    void close() noexcept override
    {
        mock_.close();
        closed_ = true;
    }

    audio::Status set_volume(float volume) override
    {
        gain_ = volume;
        return mock_.set_volume(volume);
    }

    audio::WriteResult submit_pcm(audio::PcmView pcm) noexcept override
    {
        ++writes_;
        if (failWrites_)
        {
            return {0, audio::WriteStatus::DeviceUnavailable};
        }
        if (block_ && frames_ >= blockFromFrame_)
        {
            return {0, audio::WriteStatus::WouldBlock};
        }
        const auto write{mock_.submit_pcm(pcm)};
        frames_ += manualDrain_ ? write.acceptedFrames_ : mock_.advance_frames(write.acceptedFrames_);
        return write;
    }

    std::shared_ptr<const audio::OutputDeviceView> linked_;
    std::string                                    deviceName_;
    bool                                           manualDrain_{};
    bool                                           estimatedTiming_{};
    mutable std::atomic<std::size_t>               consume_{};
    mutable std::atomic<std::size_t>               consumed_{};
    std::atomic<std::size_t>                       frames_{};
    std::atomic<bool>                              block_{};
    std::size_t                                    blockFromFrame_{1};
    std::atomic<unsigned>                          starts_{};
    std::atomic<unsigned>                          stopAttempts_{};
    std::atomic<unsigned>                          stops_{};
    std::atomic<unsigned>                          pauses_{};
    std::vector<std::byte>                         lastPcm_;
    std::atomic<unsigned>                          writes_{};
    std::atomic<float>                             gain_{-1.0F}, startGain_{-1.0F};
    std::atomic<bool>                              failWrites_{};
    bool                                           requireFixed_{};
    std::atomic<bool>                              missing_{};
    std::atomic<unsigned>                          opens_{};
    domain::ErrorCode                              timingError_{domain::ErrorCode::AudioDeviceUnavailable};
    std::atomic<bool>                              failTiming_{};
    std::shared_future<void>                       pauseGate_;
    std::shared_future<void>                       stopGate_;
    std::atomic<bool>                              failStop_{};
    std::atomic<bool>                              closed_{};

private:
    mutable audio::test::MockAudioOutput mock_;
};

bool wait_for(const auto& predicate)
{
    QElapsedTimer deadline;
    deadline.start();
    while (!predicate() && deadline.elapsed() < 7000)
    {
        QApplication::processEvents();
        std::this_thread::sleep_for(2ms);
    }
    return predicate();
}

bool check(bool condition, const char* description)
{
    if (!condition)
    {
        std::cerr << description << '\n';
    }
    return condition;
}

std::vector<std::byte> signed_provider(const fixture::FixtureKey& key)
{
    std::ifstream     provider{TONE_FERRY_PROVIDER, std::ios::binary};
    const std::string code{std::istreambuf_iterator<char>{provider}, {}};
    return fixture::archive_bytes(fixture::sign_files(key, {
                                                               {"index.js", code}
    }));
}

void change_flac_version(const std::filesystem::path& path)
{
    const auto mtime{std::filesystem::last_write_time(path)};
    {
        /* en: Change STREAMINFO's MD5, not the audio frames. zh_CN: 更改 STREAMINFO 的 MD5，不动音频帧。 */
        constexpr auto kStreamInfoMd5Offset{26};
        std::fstream   file{path, std::ios::in | std::ios::out | std::ios::binary};
        REQUIRE(file.seekg(kStreamInfoMd5Offset));
        const auto byte{file.get()};
        REQUIRE(byte != std::char_traits<char>::eof());
        REQUIRE(file.seekp(kStreamInfoMd5Offset));
        REQUIRE(file.put(static_cast<char>(byte ^ 1)));
    }
    std::filesystem::last_write_time(path, mtime);
}

auto open_queue_probe(const std::filesystem::path& profile)
{
    sqlite3*   raw{};
    const auto opened{sqlite3_open_v2((profile / "toneferry.db").c_str(), &raw, SQLITE_OPEN_READWRITE, nullptr)};
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database{raw, sqlite3_close};
    REQUIRE(opened == SQLITE_OK);
    REQUIRE(sqlite3_busy_timeout(raw, 3000) == SQLITE_OK);
    return database;
}

bool has_queue_row(sqlite3* db, const char* sql)
{
    sqlite3_stmt* raw{};
    const auto    prepared{sqlite3_prepare_v2(db, sql, -1, &raw, nullptr)};
    const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement{raw, sqlite3_finalize};
    REQUIRE(prepared == SQLITE_OK);
    const auto step{sqlite3_step(raw)};
    REQUIRE((step == SQLITE_ROW || step == SQLITE_DONE));
    return step == SQLITE_ROW;
}

QWidget* playback_window()
{
    for (auto* widget : QApplication::topLevelWidgets())
    {
        if (widget->objectName() == QStringLiteral("localPlaybackWindow"))
        {
            return widget;
        }
    }
    return nullptr;
}

void open_source_settings(QWidget& window, QPushButton& action)
{
    auto* nav{window.findChild<QFrame*>("workspaceNavigation")};
    REQUIRE(nav);
    const auto entries{nav->findChildren<QPushButton*>()};
    const auto manage{std::ranges::find_if(
        entries, [](const auto* entry) { return entry->accessibleName() == QStringLiteral("Manage sources"); })};
    REQUIRE(manage != entries.end());
    (*manage)->click();
    REQUIRE(action.isVisible());
    REQUIRE(action.isEnabled());
}

bool select_file(QPushButton& open, const QString& path, const QString& lyrics = {}, bool waitForFocus = false)
{
    open.click();
    auto* picker{open.window()->findChild<QFileDialog*>()};
    if (!picker || !picker->isVisible())
    {
        return false;
    }
    /* en: Keyboard tests need a real focus round trip. Closing the picker before it
       receives focus can leave delayed compositor events targeting an already hidden dialog.
       zh_CN: 键盘测试需要完整的焦点往返。选择器获焦前关闭时，合成器的迟到事件可能指向已隐藏的对话框。 */
    if ((waitForFocus || !lyrics.isEmpty()) && !QTest::qWaitForWindowFocused(picker))
        return false;
    if (path.isEmpty())
    {
        picker->reject();
    }
    else
    {
        picker->setDirectory(QFileInfo{path}.absolutePath());
        auto* filename{picker->findChild<QLineEdit*>(QStringLiteral("fileNameEdit"))};
        if (!filename)
        {
            return false;
        }
        /* en: The reused multi-file picker can retain an old selection alongside the typed path.
           zh_CN: 复用的多文件选择器可能同时保留上次选中项和本次输入路径。 */
        for (auto* view : picker->findChildren<QAbstractItemView*>())
            if (view->selectionMode() == QAbstractItemView::ExtendedSelection)
                view->clearSelection();
        filename->setText(
            lyrics.isEmpty()
                ? path
                : QStringLiteral("\"%1\" \"%2\"").arg(QFileInfo{path}.fileName(), QFileInfo{lyrics}.fileName()));
        static_cast<QDialog*>(picker)->accept();
    }
    return !picker->isVisible();
}

bool run(bool realDevice, bool failStop = false)
{
    const QTemporaryDir tracks;
    if (!tracks.isValid())
    {
        return false;
    }
    const auto selected{tracks.filePath(QStringLiteral("Selected.flac"))};
    const auto invalid{tracks.filePath(QStringLiteral("Invalid.flac"))};
    if (!QFile::copy(QString::fromUtf8(TONE_FERRY_SAMPLE), selected))
    {
        return false;
    }
    {
        QFile file{invalid};
        if (!file.open(QIODevice::WriteOnly) || file.write("bad FLAC") != 8)
        {
            return false;
        }
    }
    const fixture::FixtureKey key{1};
    const auto                archive{signed_provider(key)};
    const fixture::FixtureKey otherKey{2};
    if (!realDevice)
    {
        arch::LocalPlaybackSession untrustedSession{TONE_FERRY_WORKER, archive, otherKey.publicKey_,
                                                    std::make_unique<RecordingOutput>()};
        desktop::PlaybackViewModel playback{untrustedSession};
        desktop::LocalPlayback     untrusted{untrustedSession, playback, TONE_FERRY_SAMPLE};
        if (!check(!untrusted.start(), "wrong pinned key was accepted"))
        {
            return false;
        }
        for (auto* window : QApplication::topLevelWidgets())
        {
            if (window->objectName() == QStringLiteral("localPlaybackWindow"))
            {
                REQUIRE(window->isVisible());
                const auto* disabled{window->findChild<QPushButton*>(QStringLiteral("openLocalFile"))};
                REQUIRE(disabled);
                CHECK_FALSE(disabled->isEnabled());
                REQUIRE(window->findChild<QLabel*>(QStringLiteral("playbackStatus")));
                CHECK(window->findChild<QLabel*>(QStringLiteral("playbackStatus"))
                          ->text()
                          .contains(QStringLiteral("signed local source")));
            }
        }
    }
    auto                                 output{std::make_unique<RecordingOutput>()};
    auto*                                recording{output.get()};
    std::unique_ptr<audio::IAudioOutput> device{realDevice ? tone_ferry::platform::arch::make_qt_audio_output()
                                                           : std::unique_ptr<audio::IAudioOutput>{std::move(output)}};
    arch::LocalPlaybackSession           session{TONE_FERRY_WORKER, archive, key.publicKey_, std::move(device)};
    desktop::PlaybackViewModel           playback{session};
    desktop::LocalPlayback               shell{session, playback, TONE_FERRY_SAMPLE};
    if (!check(shell.start().has_value(), "desktop couldn't start verified provider and output"))
    {
        return false;
    }
    auto* window{playback_window()};
    if (!window)
    {
        return false;
    }
    auto* open{window->findChild<QPushButton*>(QStringLiteral("openLocalFile"))};
    auto* sample{window->findChild<QAction*>(QStringLiteral("temporarySample"))};
    auto* stop{window->findChild<QPushButton*>(QStringLiteral("stopPlayback"))};
    REQUIRE(stop);
    CHECK_FALSE(stop->isEnabled());
    const auto* status{window->findChild<QLabel*>(QStringLiteral("playbackStatus"))};
    const auto* title{window->findChild<QLabel*>(QStringLiteral("playbackTitle"))};
    if (!open || !sample || !status || !title)
    {
        return false;
    }
    CHECK(title->text() == QStringLiteral("No track playing"));
    if (failStop)
    {
        recording->block_ = true;
        sample->trigger();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playing"); }));
        recording->failStop_ = true;
        SECTION("Stop closes the failing output")
        {
            stop->click();
            REQUIRE(wait_for([&] { return status->text().contains(QStringLiteral("restart ToneFerry")); }));
        }
        SECTION("Disable reports the closed output as well as the disabled source")
        {
            auto* toggle{window->findChild<QPushButton*>(QStringLiteral("settingsLocalProvider"))};
            REQUIRE(toggle);
            toggle->click();
            REQUIRE(wait_for([&] { return toggle->isEnabled(); }));
            CHECK(status->text().contains(QStringLiteral("disabled")));
            CHECK(status->text().contains(QStringLiteral("restart ToneFerry")));
        }
        CHECK(recording->closed_);
        CHECK_FALSE(stop->isEnabled());
        CHECK_FALSE(open->isEnabled());
        CHECK_FALSE(sample->isEnabled());
        return window->close();
    }
    const auto before{status->text()};
    if (!check(select_file(*open, {}) && status->text() == before && open->isEnabled(),
               "cancel changed playback state"))
    {
        return false;
    }
    auto* pause{window->findChild<QPushButton*>(QStringLiteral("pausePlayback"))};
    REQUIRE(pause);
    REQUIRE(select_file(*open, invalid));
    REQUIRE(pause->isEnabled());
    pause->click();
    if (!check(wait_for([&] { return status->text().contains(QStringLiteral("could not")); }) && open->isEnabled(),
               "invalid FLAC did not report a readable error"))
    {
        return false;
    }
    if (!realDevice)
    {
        CHECK(recording->frames_ == 0);
    }
    if (!check(select_file(*open, selected) && open->isEnabled() &&
                   wait_for([&] { return status->text() == QStringLiteral("Playback finished."); }) &&
                   title->text() == QStringLiteral("Selected.flac"),
               "selected file did not finish playback"))
    {
        std::cerr << "status=" << status->text().toStdString() << " title=" << title->text().toStdString() << "\n";
        return false;
    }
    const auto expectedPcm{realDevice ? std::vector<std::byte>{} : recording->lastPcm_};
    sample->trigger();
    REQUIRE(pause->isEnabled());
    pause->click();
    REQUIRE(status->text() == QStringLiteral("Pausing…"));
    REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Paused"); }));
    if (!realDevice)
    {
        CHECK(recording->frames_ == 86'400 + 48'000);
    }
    pause->click();
    if (!check(sample->isEnabled() && wait_for([&] { return status->text() == QStringLiteral("Playback finished."); }),
               "bundled sample did not finish playback"))
    {
        return false;
    }
    if (!realDevice)
    {
        if (!check(recording->frames_ == 2 * (86'400 + 48'000),
                   "the output did not receive the expected media and tail frames"))
        {
            return false;
        }
        CHECK(recording->lastPcm_ == expectedPcm);
        recording->frames_ = 0;
        recording->block_  = true;
        sample->trigger();
        if (!check(wait_for([&] { return status->text() == QStringLiteral("Playing"); }),
                   "Playing was not delivered after the output accepted PCM"))
        {
            return false;
        }
        REQUIRE(pause->isEnabled());
        pause->click();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Paused"); }));
        CHECK(recording->pauses_ == 2);
        const auto pausedWrites{recording->writes_.load()};
        recording->block_ = false;
        std::this_thread::sleep_for(5200ms);
        QApplication::processEvents();
        CHECK(recording->writes_ == pausedWrites);
        CHECK(sample->isEnabled());
        pause->click();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playback finished."); }));
        CHECK(recording->frames_ == 86'400 + 48'000);
        CHECK(recording->lastPcm_ == expectedPcm);
        auto* progress{window->findChild<QSlider*>(QStringLiteral("playbackProgress"))};
        REQUIRE(progress);
        recording->frames_      = 0;
        recording->manualDrain_ = true;
        sample->trigger();
        REQUIRE(wait_for([&] { return progress->isEnabled() && recording->frames_ == 86'400 + 48'000; }));
        const auto   beforeReturn{recording->stops_.load()};
        const auto   origin{progress->value()};
        const QPoint handle{2, progress->height() / 2};
        QTest::mousePress(progress, Qt::LeftButton, Qt::NoModifier, handle);
        REQUIRE(progress->isSliderDown());
        QTest::mouseMove(progress, {progress->width() / 2, handle.y()});
        REQUIRE(progress->sliderPosition() > origin);
        recording->consume_ = 24'000;
        REQUIRE(wait_for([&] { return session.poll().positionMs_ == 500; }));
        QTest::mouseMove(progress, handle);
        CHECK(recording->stops_ == beforeReturn);
        QTest::mouseRelease(progress, Qt::LeftButton, Qt::NoModifier, handle);
        REQUIRE(status->text() == QStringLiteral("Seeking…"));
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playing"); }));
        CHECK(recording->stops_ == beforeReturn + 1);
        CHECK(progress->value() == origin);

        const QPoint groove{progress->width() * 3 / 4, progress->height() / 2};
        const auto   beforeClick{recording->stops_.load()};
        const auto   pageStep{progress->pageStep()};
        progress->setPageStep(250);
        QTest::mouseClick(progress, Qt::LeftButton, Qt::NoModifier, groove);
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playing") && progress->value() == 250; }));
        /* en: A released groove click must not fire again when Qt's page-repeat timer would expire.
         * zh_CN: 单击轨道释放后，即使超过 Qt 翻页重复计时器的等待时间也不应再次定位。
         */
        QTest::qWait(1200);
        CHECK(recording->stops_ == beforeClick + 1);
        progress->setPageStep(pageStep);

        const auto beforeJump{recording->stops_.load()};
        QTest::mouseClick(progress, Qt::MiddleButton, Qt::NoModifier, groove);
        REQUIRE(wait_for(
            [&] { return status->text() == QStringLiteral("Playing") && recording->stops_ == beforeJump + 1; }));
        CHECK_FALSE(progress->isSliderDown());
        const QPoint quarter{progress->width() / 4, groove.y()};
        const QPoint middle{progress->width() / 2, groove.y()};
        for (const auto& [press, release, holdMs] : {
                 std::tuple{quarter, middle,  0  },
                 std::tuple{groove,  quarter, 100}
        })
        {
            const auto beforeDrag{recording->stops_.load()};
            const auto initial{progress->value()};
            QTest::mousePress(progress, Qt::MiddleButton, Qt::NoModifier, press);
            const auto atPress{progress->sliderPosition()};
            REQUIRE(atPress != initial);
            CHECK(status->text() == QStringLiteral("Playing"));
            if (holdMs != 0)
            {
                QTest::qWait(holdMs);
            }
            QTest::mouseMove(progress, release);
            const auto target{progress->sliderPosition()};
            REQUIRE(target != atPress);
            REQUIRE(target != initial);
            CHECK(recording->stops_ == beforeDrag);
            QTest::mouseRelease(progress, Qt::MiddleButton, Qt::NoModifier, release);
            REQUIRE(wait_for(
                [&] { return status->text() == QStringLiteral("Playing") && recording->stops_ > beforeDrag; }));
            CHECK(recording->stops_ == beforeDrag + 1);
            CHECK(progress->value() == target);
        }
        const auto beforeHome{recording->stops_.load()};
        QTest::keyClick(progress, Qt::Key_Home);
        CHECK(status->text() == QStringLiteral("Seeking…"));
        REQUIRE(wait_for([&] {
            return status->text() == QStringLiteral("Playing") && recording->stops_ == beforeHome + 1 &&
                   progress->value() == 0;
        }));
        REQUIRE(select_file(*open, {}));
        REQUIRE(title->text() == QStringLiteral("Bundled sample"));
        REQUIRE(select_file(*open, selected));
        REQUIRE(title->text() == QStringLiteral("Selected.flac"));
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playing"); }));
        CHECK(title->text() == QStringLiteral("Selected.flac"));
        sample->trigger();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playing"); }));
        CHECK(title->text() == QStringLiteral("Bundled sample"));
        stop->click();
        REQUIRE(wait_for([&] { return sample->isEnabled(); }));
        recording->manualDrain_ = false;
        recording->frames_      = 0;
        recording->block_       = true;
        sample->trigger();
        REQUIRE(wait_for([&] { return progress->isEnabled(); }));
        REQUIRE(progress->maximum() == 1800);
        const auto& shared{playback.state()};
        const auto  committed{shared.snapshot_.positionMs_};
        const auto  beforeSeek{recording->stops_.load()};
        progress->setFocus();
        progress->setSliderDown(true);
        progress->setSliderPosition(950);
        progress->setSliderPosition(700);
        CHECK(shared.snapshot_.positionMs_ == committed);
        CHECK(recording->stops_ == beforeSeek);
        progress->setSliderDown(false);
        CHECK(status->text() == QStringLiteral("Seeking…"));
        REQUIRE(wait_for([&] { return recording->stops_ == beforeSeek + 1; }));
        recording->frames_ = 0;
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playing") && progress->value() >= 700; }));
        CHECK(window->focusWidget() == progress);
        pause->click();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Paused"); }));
        const auto beforePausedSeek{recording->writes_.load()};
        progress->setValue(250);
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Paused") && progress->value() == 250; }));
        CHECK(shared.snapshot_.positionMs_ == 250);
        CHECK(shared.primary_ == desktop::PlaybackAction::Continue);
        CHECK(recording->writes_ == beforePausedSeek);
        recording->frames_ = 0;
        recording->block_  = false;
        pause->click();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playback finished."); }));
        CHECK(recording->frames_ == 74'400 + 48'000);

        recording->frames_ = 0;
        recording->block_  = true;
        sample->trigger();
        REQUIRE(wait_for([&] { return progress->isEnabled(); }));
        const auto beforeEnd{recording->frames_.load()};
        progress->triggerAction(QAbstractSlider::SliderToMaximum);
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playback finished."); }));
        CHECK_FALSE(progress->isEnabled());
        CHECK(recording->frames_ == beforeEnd);
        recording->frames_ = 0;
        sample->trigger();
        REQUIRE(wait_for([&] { return progress->isEnabled(); }));
        progress->setValue(400);
        stop->click();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playback stopped."); }));

        recording->frames_ = 0;
        REQUIRE(select_file(*open, selected));
        REQUIRE(wait_for([&] { return progress->isEnabled(); }));
        pause->click();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Paused"); }));
        progress->triggerAction(QAbstractSlider::SliderToMaximum);
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Paused") && progress->value() == 1800; }));
        pause->click();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playback finished."); }));

        /* en: Both fixtures contain constant nonzero 44.1 kHz mono S16. At the target, one has a single
         * sample left and the other ends between sample boundaries with no remaining sample.
         * zh_CN: 两个夹具都是非零常量的 44.1 kHz 单声道 S16。目标处一个剩一个样本，另一个在末样本内部定位，无后续样本。
         */
        for (const auto& [file, target] : {
                 std::pair{"last_sample.flac",     1800},
                 {"between_samples.flac", 1801}
        })
        {
            recording->frames_ = 0;
            REQUIRE(select_file(*open, QString::fromUtf8(TONE_FERRY_SEEK_FIXTURES) + "/" + file));
            REQUIRE(wait_for([&] { return progress->isEnabled(); }));
            REQUIRE(progress->maximum() == target + 1);
            pause->click();
            REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Paused"); }));
            progress->setValue(target);
            REQUIRE(wait_for([&] { return progress->isEnabled() && status->text() == QStringLiteral("Paused"); }));
            CHECK(progress->value() == target);
            recording->block_ = false;
            pause->click();
            REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playback finished."); }));
            if (target == 1800)
            {
                constexpr std::size_t kStride{2 * sizeof(float)};
                REQUIRE(recording->lastPcm_.size() == (48'000 + 2) * kStride);
                CHECK(std::ranges::any_of(std::span{recording->lastPcm_}.first(kStride),
                                          [](auto b) { return b != std::byte{}; }));
            }
            else
            {
                CHECK(recording->lastPcm_.empty());
            }
            recording->block_ = true;
        }

        recording->frames_ = 0;
        REQUIRE(select_file(*open, selected));
        REQUIRE(wait_for([&] { return progress->isEnabled(); }));
        REQUIRE(QFile::rename(selected, selected + QStringLiteral(".old")));
        REQUIRE(QFile::copy(QString::fromUtf8(TONE_FERRY_SAMPLE), selected));
        progress->setValue(600);
        REQUIRE(wait_for([&] { return status->text().contains(QStringLiteral("selected file has changed")); }));
        recording->frames_ = 0;
        recording->block_  = true;
        sample->trigger();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playing"); }));
        pause->click();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Paused"); }));
        const auto lostWrites{recording->writes_.load()};
        recording->failTiming_ = true;
        REQUIRE(wait_for([&] { return status->text().contains(QStringLiteral("Audio output is unavailable")); }));
        CHECK(recording->writes_ == lostWrites);
        CHECK_FALSE(pause->isEnabled());
        recording->failTiming_ = false;
        recording->frames_     = 0;
        sample->trigger();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playing"); }));
        pause->click();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Paused"); }));
        const auto stopsBefore{recording->stops_.load()};
        REQUIRE(stop->isEnabled());
        window->activateWindow();
        REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
        REQUIRE(window->focusWidget() == stop);
        auto pressSpace = [&](QEvent::Type type) {
            QKeyEvent keyEvent{type, Qt::Key_Space, Qt::NoModifier};
            QApplication::sendEvent(window->focusWidget(), &keyEvent);
        };
        pressSpace(QEvent::KeyPress);
        pressSpace(QEvent::KeyRelease);
        CHECK(status->text() == QStringLiteral("Stopping playback…"));
        CHECK_FALSE(sample->isEnabled());
        const auto busyStopping{session.open_file(TONE_FERRY_SAMPLE, "Too early")};
        REQUIRE_FALSE(busyStopping);
        CHECK(busyStopping.error().code_ == domain::ErrorCode::Busy);
        REQUIRE(wait_for([&] { return sample->isEnabled(); }));
        CHECK(recording->stops_ == stopsBefore + 1);
        CHECK(status->text() == QStringLiteral("Playback stopped."));
        CHECK_FALSE(stop->isEnabled());
        CHECK(window->focusWidget() == open);
        const auto stoppedFrames{recording->frames_.load()};
        const auto stoppedWrites{recording->writes_.load()};
        recording->block_ = false;
        QApplication::processEvents();
        CHECK(recording->frames_ == stoppedFrames);
        CHECK(recording->writes_ == stoppedWrites);

        sample->trigger();
        REQUIRE(stop->isEnabled());
        stop->click();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playback stopped."); }));
        CHECK(recording->writes_ == stoppedWrites);

        sample->trigger();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playback finished."); }));
        CHECK(recording->frames_ == stoppedFrames + 86'400 + 48'000);

        recording->frames_ = 0;
        recording->block_  = true;
        sample->trigger();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playing"); }));
        recording->failWrites_ = true;
        REQUIRE(wait_for([&] { return status->text().contains(QStringLiteral("Audio output is unavailable")); }));
        recording->failWrites_ = false;

        recording->frames_ = 0;
        recording->block_  = true;
        sample->trigger();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playing"); }));
        pause->click();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Paused"); }));
    }
    else
    {
        sample->trigger();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playing"); }));
        pause->click();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Paused"); }));
        auto* progress{window->findChild<QSlider*>(QStringLiteral("playbackProgress"))};
        REQUIRE(progress);
        progress->setValue(700);
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Paused") && progress->value() == 700; }));
        pause->click();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playing"); }));
        progress->setValue(200);
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playing") && progress->value() >= 200; }));
        REQUIRE(select_file(*open, selected));
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playing"); }));
        CHECK(title->text() == QStringLiteral("Selected.flac"));
        stop->click();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playback stopped."); }));
        sample->trigger();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playing"); }));
    }
    return check(window->close() && shell.shutdown().has_value(), "closing didn't cancel and reap playback");
}
} /* namespace */

TEST_CASE("desktop opens a selected FLAC and the bundled sample through the signed provider",
          "[desktop-signed-provider]")
{
    REQUIRE(run(qEnvironmentVariableIsSet("TONEFERRY_TEST_DESKTOP_DEVICE")));
}

TEST_CASE("RAL-DEC-02/03 desktop opens a real FLAC and recovers in the same session", "[.][ral-desktop]")
{
    using enum arch::LocalPlaybackState;
    const std::filesystem::path input{qgetenv("TONEFERRY_RAL_INPUT").toStdString()};
    const std::filesystem::path recovery{qgetenv("TONEFERRY_RAL_RECOVERY").toStdString()};
    const auto                  expectation{qgetenv("TONEFERRY_RAL_EXPECT")};
    REQUIRE((expectation == "supported" || expectation == "unsupported"));
    REQUIRE(std::filesystem::is_regular_file(input));
    REQUIRE(std::filesystem::is_regular_file(recovery));
    REQUIRE_FALSE(std::filesystem::equivalent(input, recovery));

    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const std::filesystem::path directory{profile.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const fixture::FixtureKey key{1};
    /* en: B lasts 6.39 s. Retain eight seconds at the 48 kHz output rate without blocking.
       zh_CN: B 时长 6.39 秒，按 48 kHz 输出率保留八秒，避免捕获上限阻塞写入。 */
    auto                       output{std::make_unique<RecordingOutput>(8 * 48'000)};
    auto&                      device{*output};
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    auto* status{window->findChild<QLabel*>("playbackStatus")};
    auto* title{window->findChild<QLabel*>("playbackTitle")};
    REQUIRE((status && title));
    const auto& snapshot{playback.state().snapshot_};
    for (const bool recovering : {false, true})
    {
        CAPTURE(recovering);
        const auto&   path{recovering ? recovery : input};
        const bool    supported{recovering || expectation == "supported"};
        const auto    before{device.frames_.load()};
        const auto    starts{device.starts_.load()};
        QElapsedTimer elapsed;
        elapsed.start();
        REQUIRE(shell.open_files({path}));
        /* en: Only the window polls the session. Ignore stale Failed/Finished snapshots on recovery.
           Measure the UI thread's first observation of accepted frames.
           zh_CN: 仅由窗口轮询会话，恢复时忽略上一曲的失败或结束快照。记录界面线程首次观察到已接收帧的时刻。 */
        qint64     firstObservedMs{-1};
        const bool completed{QTest::qWaitFor(
            [&] {
                if (firstObservedMs < 0 && device.frames_ > before)
                    firstObservedMs = elapsed.elapsed();
                return (!recovering && snapshot.state_ == Failed) ||
                       (firstObservedMs >= 0 && snapshot.state_ == Finished &&
                        title->text() == QString::fromStdString(path.filename().string()));
            },
            30000)};
        rusage     usage{};
        REQUIRE(getrusage(RUSAGE_SELF, &usage) == 0);
        std::println("ral_desktop recovery={} first_observed_ms={} elapsed_ms={} frames={} peak_rss_kib={} reason={}",
                     recovering, firstObservedMs, elapsed.elapsed(), device.frames_.load() - before, usage.ru_maxrss,
                     snapshot.messageKey_);
        std::fflush(stdout);
        CAPTURE(snapshot.messageKey_, status->text().toStdString());
        REQUIRE(completed);
        if (supported)
        {
            REQUIRE(snapshot.state_ == Finished);
            CHECK_FALSE(snapshot.error_);
            CHECK(firstObservedMs >= 0);
            CHECK(device.starts_ == starts + 1);
            CHECK(title->text() == QString::fromStdString(path.filename().string()));
            CHECK(status->text() == QStringLiteral("Playback finished."));
        }
        else
        {
            CHECK(snapshot.state_ == Failed);
            CHECK(snapshot.error_ == domain::ErrorCode::Unsupported);
            CHECK(snapshot.messageKey_ == "audio.flac_pcm_format_unsupported");
            CHECK(device.frames_ == before);
            CHECK(session.queue().empty());
            CHECK(status->text() ==
                  QStringLiteral("Unsupported audio format. Choose a 16-bit mono or stereo FLAC file."));
        }
    }
    REQUIRE(shell.shutdown());
}

void check_flac_recovery(const std::filesystem::path& input, const std::filesystem::path& recovery,
                         std::size_t expectedFrames, std::string_view failureKey = {}, bool truncated = false)
{
    using enum arch::LocalPlaybackState;
    CAPTURE(input);
    REQUIRE(std::filesystem::is_regular_file(input));
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const std::filesystem::path directory{profile.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>(8 * 48000)};
    auto&                     device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    auto* title{window->findChild<QLabel*>("playbackTitle")};
    REQUIRE(title);
    const auto& state{playback.state().snapshot_};
    REQUIRE(shell.open_files({recovery}));
    REQUIRE(wait_for([&] { return state.state_ == Playing && session.queue().size() == 1; }));
    REQUIRE(session.stop());
    REQUIRE(wait_for([&] { return state.state_ == Stopped; }));
    const auto original{session.queue()};
    /* en: Compare accepted frames before draining. Each complete stream includes one second of output padding.
       zh_CN: 在排空前核对已接收帧，每条完整音频流含一秒输出填充。 */
    const auto finish = [&](const std::filesystem::path& path, std::size_t mediaFrames) {
        const auto before{device.frames_.load()};
        const auto total{mediaFrames + 48000};
        const auto starts{device.starts_.load()};
        const auto stops{device.stops_.load()};
        REQUIRE(shell.open_files({path}));
        REQUIRE(wait_for([&] { return state.state_ == Playing && device.frames_ >= before + total; }));
        REQUIRE(device.frames_ == before + total);
        CHECK(title->text() == QString::fromStdString(path.filename().string()));
        CHECK(session.media_snapshot().title_ == path.filename().string());
        device.consume_ = total;
        REQUIRE(wait_for([&] { return state.state_ == Finished; }));
        CHECK_FALSE(state.error_);
        CHECK(device.starts_ == starts + 1);
        CHECK(device.stops_ == stops + 1);
    };
    if (expectedFrames)
    {
        finish(input, expectedFrames);
        REQUIRE(session.queue().size() == 2);
        CHECK(session.queue().back().title_ == input.filename().string());
    }
    else
    {
        const auto before{device.frames_.load()};
        REQUIRE(shell.open_files({input}));
        REQUIRE(wait_for([&] { return state.state_ == Failed; }));
        CHECK(state.error_ == domain::ErrorCode::DecodeFailed);
        CHECK(state.messageKey_ == failureKey);
        CHECK_FALSE(session.media_snapshot().playback_.atConfirmedEnd_);
        if (truncated)
            CHECK(device.frames_ > before);
        else
        {
            CHECK(device.frames_ == before);
            CHECK(session.queue() == original);
        }
    }
    finish(recovery, 306783);
    REQUIRE(shell.shutdown());
}

TEST_CASE("RAL-ERR-01 faulty FLAC leaves the desktop able to replay B", "[.][ral-err-01]")
{
    const std::filesystem::path root{qgetenv("TONEFERRY_RAL_DATASET").toStdString()};
    REQUIRE_FALSE(root.empty());
    const auto        recovery{root / "audio/flac/samplelib-6s.flac"};
    const std::string name{GENERATE("03 - wrong bit depth.flac", "06 - missing streaminfo metadata block.flac",
                                    "10 - invalid vorbis comment metadata block.flac")};
    CAPTURE(name);
    const auto input{root / "edge_cases/faulty" / name};
    if (name.starts_with("10"))
        check_flac_recovery(input, recovery, 238558);
    else
        check_flac_recovery(input, recovery, 0,
                            name.starts_with("03") ? "audio.flac_decode_failed" : "audio.flac_open_failed");
}

TEST_CASE("RAL-ERR-02 desktop recovers from invalid and very short inputs", "[.][ral-err-02]")
{
    const std::filesystem::path root{qgetenv("TONEFERRY_RAL_DATASET").toStdString()};
    REQUIRE_FALSE(root.empty());
    const auto          base{root / "audio/flac"};
    const auto          recovery{base / "samplelib-6s.flac"};
    const QTemporaryDir temporary;
    REQUIRE(temporary.isValid());
    const auto input{std::filesystem::path{temporary.path().toStdString()} / "input.flac"};
    SECTION("empty or disguised")
    {
        const bool empty{GENERATE(true, false)};
        CAPTURE(empty);
        std::ofstream{input, std::ios::binary} << (empty ? "" : "plain text");
        check_flac_recovery(input, recovery, 0, "audio.flac_incomplete");
    }
    SECTION("truncated G")
    {
        REQUIRE(std::filesystem::copy_file(base / "filesamples-sample1.flac", input));
        std::filesystem::resize_file(input, 128 * 1024);
        check_flac_recovery(input, recovery, 0, "audio.flac_decode_failed", true);
    }
    SECTION("ten milliseconds")
    {
        check_flac_recovery(std::filesystem::path{TONE_FERRY_SEEK_FIXTURES} / "ten_ms.flac", recovery, 480);
    }
}

TEST_CASE("RAL-PLAY-02 exact endpoint finishes play and permits a paused rewind")
{
    using enum arch::LocalPlaybackState;
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output)};
    REQUIRE(session.start());
    REQUIRE(session.open_file(TONE_FERRY_SAMPLE, "Exact"));
    REQUIRE(wait_for([&] { return session.poll().state_ == Playing && device.frames_ == 86'400 + 48'000; }));
    REQUIRE(session.poll().durationMs_ == 1800);
    const auto accepted{device.frames_.load()};
    SECTION("playing")
    {
        REQUIRE(session.seek(1800));
        REQUIRE(wait_for([&] { return session.poll().state_ == Finished; }));
        CHECK(device.frames_ == accepted);
    }
    SECTION("paused")
    {
        REQUIRE(session.pause());
        REQUIRE(wait_for([&] { return session.poll().state_ == Paused; }));
        for (const auto target : {1800U, 900U})
        {
            CAPTURE(target);
            REQUIRE(session.seek(target));
            REQUIRE(wait_for([&] {
                const auto snapshot{session.poll()};
                return snapshot.state_ == Paused && snapshot.positionMs_ == target;
            }));
            CHECK(device.frames_ == accepted);
        }
        REQUIRE(session.resume());
        REQUIRE(
            wait_for([&] { return session.poll().state_ == Playing && device.frames_ == accepted + 43'200 + 48'000; }));
        device.consume_ = 43'200 + 48'000;
        REQUIRE(wait_for([&] { return session.poll().state_ == Finished; }));
    }
    REQUIRE(session.shutdown());
}

TEST_CASE("RAL-PLAY-01 natural queue advance and long FLAC tail", "[.][ral-play-01]")
{
    using enum arch::LocalPlaybackState;
    const std::filesystem::path root{qgetenv("TONEFERRY_RAL_DATASET").toStdString()};
    REQUIRE_FALSE(root.empty());
    const auto          base{root / "audio/flac"};
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const std::filesystem::path directory{profile.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>(600'000)};
    auto&                     device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    const auto& snapshot{playback.state().snapshot_};
    SECTION("A to B")
    {
        const bool sameName{GENERATE(false, true)};
        CAPTURE(sameName);
        auto first{base / "samplelib-3s.flac"};
        auto second{base / "samplelib-6s.flac"};
        if (sameName)
        {
            /* en: RAL-META-01 keeps the display names identical. Only paths and decoded lengths
               distinguish the copies during natural advance.
               zh_CN: RAL-META-01 保持显示名称相同，自然切歌时用路径和解码长度区分副本。 */
            const auto copy = [&](const std::filesystem::path& source, const char* folder) {
                const auto target{directory / folder / "same.flac"};
                REQUIRE(std::filesystem::create_directory(target.parent_path()));
                REQUIRE(std::filesystem::copy_file(source, target));
                return target;
            };
            first  = copy(first, "A");
            second = copy(second, "B");
        }
        REQUIRE(shell.open_files({first, second}));
        REQUIRE(wait_for([&] { return snapshot.state_ == Playing && snapshot.queue_.canNext_; }));
        const auto rows{session.queue()};
        REQUIRE(rows.size() == 2);
        REQUIRE(rows[0].current_);
        REQUIRE(rows[0].id_ != rows[1].id_);
        CHECK((rows[0].title_ == rows[1].title_) == sameName);
        /* en: Consume only the current track. A second start must come from natural completion.
           zh_CN: 只消费当前曲目，第二次启动必须由自然结束触发。 */
        REQUIRE(wait_for([&] { return device.frames_ == 153'392 + 48'000; }));
        CHECK(snapshot.durationMs_ == 3196);
        device.consume_ = device.frames_.load();
        REQUIRE(wait_for([&] { return snapshot.state_ == Playing && snapshot.queue_.playbackItem_ == rows[1].id_; }));
        REQUIRE(wait_for([&] { return device.frames_ == 153'392 + 306'783 + 96'000; }));
        CHECK(snapshot.durationMs_ == 6392);
        device.consume_ = 306'783 + 48'000;
        REQUIRE(wait_for([&] { return snapshot.state_ == Finished; }));
        CHECK(device.starts_ == 2);
        const auto retained{session.queue()};
        REQUIRE(retained.size() == 2);
        CHECK(retained[1].id_ == rows[1].id_);
        CHECK(retained[1].current_);
        CHECK_FALSE(snapshot.queue_.canNext_);
    }
    SECTION("D from 4:50")
    {
        REQUIRE(shell.open_files({base / "巴赫 - Goldberg Variations (Aria).flac"}));
        REQUIRE(wait_for([&] { return snapshot.state_ == Playing; }));
        REQUIRE(session.seek(290'000));
        shell.media_command_accepted(false);
        REQUIRE(wait_for([&] { return snapshot.state_ == Playing && snapshot.positionMs_ == 290'000; }));
        REQUIRE(wait_for([&] {
            device.consume_ = 48'000;
            return snapshot.state_ == Finished;
        }));
        CHECK(device.consumed_ == 456'960 + 48'000);
    }
    REQUIRE(shell.shutdown());
}

TEST_CASE("RAL-QUEUE-01 and RAL-QUEUE-02 navigate real tracks under repeat modes", "[.][ral-queue]")
{
    using enum arch::LocalPlaybackState;
    using enum domain::RepeatMode;
    const std::filesystem::path root{qgetenv("TONEFERRY_RAL_DATASET").toStdString()};
    REQUIRE_FALSE(root.empty());
    const auto          base{root / "audio/flac"};
    const auto          a{base / "samplelib-3s.flac"};
    const auto          b{base / "samplelib-6s.flac"};
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const std::filesystem::path directory{profile.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>(600'000)};
    auto&                     device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    const auto& snapshot{playback.state().snapshot_};
    const auto  playing = [&](domain::QueueItemId id) {
        return snapshot.state_ == Playing && snapshot.queue_.playbackItem_ == id && !snapshot.queue_.pending_;
    };
    const auto set_repeat = [&](domain::RepeatMode repeat) {
        REQUIRE(session.update_options({.repeat_ = repeat}));
        shell.media_command_accepted(false);
        REQUIRE(wait_for([&] { return snapshot.options_.repeat_ == repeat && !snapshot.queue_.pending_; }));
    };
    SECTION("previous on G")
    {
        const auto ms{GENERATE(2999U, 3000U, 3001U)};
        CAPTURE(ms);
        REQUIRE(shell.open_files({a, base / "filesamples-sample1.flac", b}));
        REQUIRE(wait_for([&] { return snapshot.state_ == Playing && session.queue().size() == 3; }));
        const auto rows{session.queue()};
        REQUIRE(session.next());
        shell.media_command_accepted(false);
        REQUIRE(wait_for([&] { return playing(rows[1].id_) && device.frames_ >= 201'392 + 48 * ms; }));
        /* en: Step the output clock in exact 48 kHz frames to avoid wall-clock jitter at three seconds.
           zh_CN: 按 48 kHz 精确消费帧，避免三秒边界受实际调度抖动影响。 */
        device.consume_ = 48 * ms;
        REQUIRE(wait_for([&] { return snapshot.positionMs_ == ms; }));
        REQUIRE(session.previous());
        shell.media_command_accepted(false);
        const auto target{rows[ms > 3000 ? 1 : 0].id_};
        REQUIRE(wait_for([&] { return playing(target) && snapshot.positionMs_ == 0; }));
    }
    SECTION("repeat one restarts A but next selects B")
    {
        const auto mode{GENERATE(All, Off)};
        REQUIRE(shell.open_files({a, b}));
        REQUIRE(wait_for([&] { return snapshot.state_ == Playing && snapshot.queue_.canNext_; }));
        const auto rows{session.queue()};
        REQUIRE(rows.size() == 2);
        set_repeat(One);
        constexpr std::size_t kA{153'392 + 48'000};
        constexpr std::size_t kB{306'783 + 48'000};
        REQUIRE(wait_for([&] { return playing(rows[0].id_) && device.frames_ == kA; }));
        device.consume_ = kA;
        REQUIRE(wait_for([&] { return playing(rows[0].id_) && device.starts_ == 2 && device.frames_ == 2 * kA; }));
        REQUIRE(session.next());
        shell.media_command_accepted(false);
        REQUIRE(wait_for([&] { return playing(rows[1].id_) && device.frames_ == 2 * kA + kB; }));
        set_repeat(mode);
        device.consume_ = kB;
        if (mode == All)
        {
            REQUIRE(wait_for([&] { return playing(rows[0].id_) && device.starts_ == 4; }));
            CHECK(snapshot.positionMs_ == 0);
        }
        else
        {
            REQUIRE(wait_for([&] { return snapshot.state_ == Finished; }));
            CHECK(device.starts_ == 3);
            CHECK_FALSE(snapshot.queue_.canNext_);
            REQUIRE_FALSE(session.next());
            const auto retained{session.queue()};
            REQUIRE(retained.size() == 2);
            CHECK(retained[1].current_);
            CHECK(retained[1].id_ == rows[1].id_);
        }
    }
    REQUIRE(shell.shutdown());
}

TEST_CASE("RAL-QUEUE-03 and RAL-QUEUE-04 retain queue intent and shuffle order", "[.][ral-queue-edit]")
{
    using enum arch::LocalPlaybackState;
    using enum tone_ferry::core::application::QueueInsertion;
    const std::filesystem::path root{qgetenv("TONEFERRY_RAL_DATASET").toStdString()};
    REQUIRE_FALSE(root.empty());
    const auto          base{root / "audio/flac"};
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const std::filesystem::path directory{profile.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    REQUIRE(session.start());
    const auto committed = [&](std::size_t count) {
        return wait_for([&] { return !session.poll().queue_.pending_ && session.queue().size() == count; });
    };
    REQUIRE(session.queue_file(base / "samplelib-3s.flac", "A", Append));
    REQUIRE(committed(1));
    REQUIRE(session.open_file(base / "samplelib-6s.flac", "B"));
    REQUIRE(wait_for([&] { return session.poll().state_ == Playing && session.queue().size() == 2; }));
    REQUIRE(session.queue_file(base / "star-spangled-banner.flac", "C", Append));
    REQUIRE(committed(3));
    const auto rows{session.queue()};
    REQUIRE(rows[1].current_);
    REQUIRE(device.starts_ == 1);
    SECTION("remove current then tail then only item")
    {
        const bool paused{GENERATE(false, true)};
        CAPTURE(paused);
        if (paused)
        {
            REQUIRE(session.pause());
            REQUIRE(wait_for([&] { return session.poll().state_ == Paused; }));
        }
        REQUIRE(session.remove_queued(rows[1].id_));
        REQUIRE(committed(2));
        REQUIRE(wait_for([&] {
            const auto snapshot{session.poll()};
            return snapshot.state_ == (paused ? Paused : Playing) && session.queue().back().current_ &&
                   device.starts_ == (paused ? 1U : 2U);
        }));
        REQUIRE(session.queue().back().id_ == rows[2].id_);
        REQUIRE(session.remove_queued(rows[2].id_));
        REQUIRE(committed(1));
        REQUIRE(wait_for([&] { return session.poll().state_ == Stopped; }));
        CHECK(session.queue().front().id_ == rows[0].id_);
        CHECK(session.queue().front().current_);
        REQUIRE(session.remove_queued(rows[0].id_));
        REQUIRE(committed(0));
        REQUIRE(wait_for([&] { return session.poll().state_ == Idle; }));
        CHECK(device.starts_ == (paused ? 1U : 2U));
    }
    SECTION("removing a different row leaves B running")
    {
        REQUIRE(wait_for([&] { return device.frames_ >= 9600; }));
        device.consume_ = 4800;
        REQUIRE(wait_for([&] { return session.poll().positionMs_ == 100; }));
        REQUIRE(session.remove_queued(rows[0].id_));
        REQUIRE(committed(2));
        device.consume_ = 4800;
        REQUIRE(wait_for([&] { return session.poll().positionMs_ == 200; }));
        CHECK(session.queue().front().id_ == rows[1].id_);
        CHECK(session.queue().front().current_);
        CHECK(device.starts_ == 1);
        CHECK(device.stops_ == 0);
    }
    SECTION("shuffle ranks survive a session restart")
    {
        const auto ranks = [&] {
            const auto                                                       db{open_queue_probe(directory)};
            sqlite3_stmt*                                                    raw{};
            const auto                                                       result{sqlite3_prepare_v2(
                db.get(), "SELECT shuffle_rank FROM queue_items WHERE queue_id='local' ORDER BY position", -1, &raw,
                nullptr)};
            const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement{raw, sqlite3_finalize};
            REQUIRE(result == SQLITE_OK);
            std::vector<int> values;
            int              step{};
            while ((step = sqlite3_step(raw)) == SQLITE_ROW)
            {
                REQUIRE(sqlite3_column_type(raw, 0) == SQLITE_INTEGER);
                values.push_back(sqlite3_column_int(raw, 0));
            }
            REQUIRE(step == SQLITE_DONE);
            return values;
        };
        REQUIRE(session.update_options({.shuffle_ = true}));
        REQUIRE(wait_for([&] { return session.poll().options_.shuffle_; }));
        const auto initial{ranks()};
        REQUIRE(initial.size() == 3);
        CHECK(initial[1] == 0);
        REQUIRE(session.queue_file(base / "巴赫 - Goldberg Variations (Aria).flac", "D", Next));
        REQUIRE(committed(4));
        const auto inserted{ranks()};
        REQUIRE(inserted.size() == 4);
        const auto nextId{session.queue()[2].id_};
        CHECK(session.queue()[2].title_ == "Aria");
        CHECK(inserted[1] == 0);
        CHECK(inserted[2] == 1);
        /* en: Append may land anywhere after B, including before D. Preserve the actual permutation.
           zh_CN: 追加项可排在 B 之后的任意位置，包括 D 之前。按实际生成的排列验证恢复。 */
        REQUIRE(session.queue_file(base / "cellar/60 - mono audio.flac", "E", Append));
        REQUIRE(committed(5));
        const auto saved{session.queue()};
        CHECK(saved[1].current_);
        CHECK(saved[1].id_ == rows[1].id_);
        CHECK(saved[2].id_ == nextId);
        CHECK(saved[3].id_ == rows[2].id_);
        CHECK(saved[4].title_ == "E");
        const auto order{ranks()};
        REQUIRE(order.size() == 5);
        CHECK(order[1] == 0);
        CHECK(order[4] > order[1]);
        CHECK(std::ranges::is_permutation(order, std::views::iota(0, 5)));
        REQUIRE(session.shutdown());
        auto  sink{std::make_unique<RecordingOutput>()};
        auto& reopenedDevice{*sink};
        reopenedDevice.manualDrain_ = true;
        arch::LocalPlaybackSession reopened{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(sink),
                                            directory};
        REQUIRE(reopened.start());
        REQUIRE(reopened.poll().options_.shuffle_);
        REQUIRE(reopened.queue() == saved);
        CHECK(ranks() == order);
        REQUIRE(reopened.update_options({.shuffle_ = false}));
        REQUIRE(wait_for([&] { return !reopened.poll().options_.shuffle_; }));
        REQUIRE(reopened.queue() == saved);
        CHECK(reopenedDevice.starts_ == 0);
        const auto probe{open_queue_probe(directory)};
        CHECK_FALSE(has_queue_row(probe.get(), "SELECT 1 FROM queue_items WHERE shuffle_rank IS NOT NULL"));
        for (std::size_t i{2}; i < saved.size(); ++i)
        {
            CAPTURE(i);
            REQUIRE(reopened.next());
            REQUIRE(wait_for([&] {
                const auto state{reopened.poll()};
                const auto current{reopened.queue()};
                return state.state_ == Paused && !state.queue_.pending_ && current.size() == saved.size() &&
                       current[i].current_ && current[i].id_ == saved[i].id_;
            }));
        }
        CHECK(reopenedDevice.starts_ == 0);
        REQUIRE(reopened.shutdown());
        return;
    }
    REQUIRE(session.shutdown());
}

TEST_CASE("RAL-PLAY-01 paused real FLAC resumes at the last committed seek", "[.][ral-play-01]")
{
    using enum arch::LocalPlaybackState;
    const std::filesystem::path root{qgetenv("TONEFERRY_RAL_DATASET").toStdString()};
    REQUIRE_FALSE(root.empty());
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output)};
    REQUIRE(session.start());
    REQUIRE(session.open_file(root / "audio/flac/filesamples-sample1.flac", "G"));
    REQUIRE(wait_for([&] { return session.poll().state_ == Playing && device.frames_ >= 48'000; }));
    device.consume_ = 48'000;
    REQUIRE(wait_for([&] { return session.poll().positionMs_ == 1000; }));
    REQUIRE(session.pause());
    REQUIRE(wait_for([&] { return session.poll().state_ == Paused; }));
    const auto accepted{device.frames_.load()};
    /* en: Keep polling throughout the pause so a stalled event loop cannot hide clock drift.
       zh_CN: 暂停期间持续轮询，避免事件循环停滞掩盖时钟漂移。 */
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 10'000)
    {
        QTest::qWait(50);
        const auto snapshot{session.poll()};
        REQUIRE(snapshot.state_ == Paused);
        REQUIRE(snapshot.positionMs_ == 1000);
        REQUIRE(device.frames_ == accepted);
    }
    for (const auto target : {60'000U, 0U, 120'000U})
    {
        CAPTURE(target);
        REQUIRE(session.seek(target));
        REQUIRE(wait_for([&] {
            const auto snapshot{session.poll()};
            return snapshot.state_ == Paused && snapshot.positionMs_ == target;
        }));
        REQUIRE(device.frames_ == accepted);
    }
    REQUIRE(session.resume());
    REQUIRE(wait_for([&] { return session.poll().state_ == Playing && device.frames_ >= accepted + 24'000; }));
    CHECK(session.poll().positionMs_ == 120'000);
    device.consume_ = 24'000;
    REQUIRE(wait_for([&] { return session.poll().positionMs_ == 120'500; }));
    REQUIRE(session.shutdown());
}

TEST_CASE("RAL-AUDIO-02 desktop drains real tracks without advancing into silence", "[.][ral-audio-desktop]")
{
    using enum arch::LocalPlaybackState;
    const std::filesystem::path root{qgetenv("TONEFERRY_RAL_DATASET").toStdString()};
    REQUIRE_FALSE(root.empty());

    struct Track
    {
        char        id_;
        const char* name_;
        std::size_t mediaFrames_;
    };

    /* en: Independent FFmpeg stereo float32 reference counts at 48 kHz exclude the one-second drain suffix.
       zh_CN: 独立 FFmpeg 参考以 48 kHz 双声道 float32 计帧，不含排空时附加的一秒静音。 */
    constexpr std::array kTracks{
        Track{'A', "samplelib-3s.flac",           153'392  },
        Track{'C', "star-spangled-banner.flac",   4'229'120},
        Track{'E', "cellar/60 - mono audio.flac", 247'344  }
    };
    constexpr std::size_t kRate{48'000};
    constexpr std::size_t kStride{2 * sizeof(float)};
    const QTemporaryDir   profile;
    REQUIRE(profile.isValid());
    const std::filesystem::path directory{profile.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>(kTracks[1].mediaFrames_ + kRate)};
    auto&                     device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    const auto& snapshot{playback.state().snapshot_};
    for (const auto& track : kTracks)
    {
        CAPTURE(track.id_);
        const auto path{root / "audio/flac" / track.name_};
        REQUIRE(std::filesystem::is_regular_file(path));
        const auto before{device.frames_.load()};
        const auto starts{device.starts_.load()};
        REQUIRE(shell.open_files({path}));
        REQUIRE(QTest::qWaitFor(
            [&] { return snapshot.state_ == Playing && device.frames_ >= before + track.mediaFrames_ + kRate; },
            30000));
        CHECK(device.starts_ == starts + 1);
        REQUIRE(device.consumed_ == before);
        CHECK(snapshot.positionMs_ == 0);
        /* en: Cross EOF in one consumption step. Leave half the silence queued so playback cannot finish
           before the UI reports the media endpoint, even if the track itself ends with silent samples.
           zh_CN: 一次消费跨过媒体终点，保留半秒静音，确保界面能在结束前报告媒体终点，不依赖原曲尾部是否静音。 */
        device.consume_ = track.mediaFrames_ - kRate;
        const auto endMs{track.mediaFrames_ * 1000 / kRate};
        REQUIRE(wait_for([&] { return snapshot.positionMs_ == endMs - 1000; }));
        device.consume_ = kRate + kRate / 2;
        REQUIRE(wait_for([&] { return snapshot.positionMs_ == endMs; }));
        REQUIRE(snapshot.state_ == Playing);
        CHECK(device.consumed_ == before + track.mediaFrames_ + kRate / 2);
        device.consume_ = kRate / 2;
        REQUIRE(wait_for([&] { return snapshot.state_ == Finished; }));
        const auto accepted{device.frames_.load() - before};
        const auto consumed{device.consumed_.load() - before};
        REQUIRE(accepted == track.mediaFrames_ + kRate);
        REQUIRE(consumed == accepted);
        REQUIRE(device.lastPcm_.size() == accepted * kStride);
        const auto silence{std::span{device.lastPcm_}.subspan(track.mediaFrames_ * kStride)};
        REQUIRE(std::ranges::all_of(silence, [](std::byte value) { return value == std::byte{}; }));
        std::println(
            "RAL-AUDIO-DESKTOP track={} accepted_frames={} consumed_frames={} silence_frames={} media_frames={}",
            track.id_, accepted, consumed, silence.size() / kStride, accepted - silence.size() / kStride);
        std::fflush(stdout);
    }
    REQUIRE(shell.shutdown());
}

TEST_CASE("external media commands update both playback views through one UI pump", "[desktop-queue-navigation]")
{
    using enum arch::LocalPlaybackState;
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const std::filesystem::path directory{profile.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const auto first{directory / "first.flac"};
    const auto second{directory / "second.flac"};
    REQUIRE(std::filesystem::copy_file(TONE_FERRY_SAMPLE, first));
    REQUIRE(std::filesystem::copy_file(TONE_FERRY_SAMPLE, second));
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    desktop::PlaybackViewModel playback{session};
    unsigned                   deliveries{};
    std::optional<domain::QueueItemId> observed;
    desktop::LocalPlayback             shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    window->activateWindow();
    REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
    auto* pause{window->findChild<QPushButton*>("pausePlayback")};
    auto* progress{window->findChild<QSlider*>("playbackProgress")};
    auto* volume{window->findChild<QSlider*>("playbackVolume")};
    auto* mute{window->findChild<QPushButton*>("playbackMuted")};
    auto* title{window->findChild<QLabel*>("playbackTitle")};
    auto* stageTitle{window->findChild<QLabel*>("fullscreenTrackTitle")};
    auto* expand{window->findChild<QPushButton*>("openFullscreenPlayback")};
    auto* back{window->findChild<QPushButton*>("closeFullscreenPlayback")};
    auto* search{window->findChild<QLineEdit*>("desktopSearch")};
    auto* status{window->findChild<QLabel*>("playbackStatus")};
    REQUIRE((pause && progress && volume && mute && title && stageTitle && expand && back && search && status));
    const auto& snapshot{playback.state().snapshot_};
    shell.set_media_refresh([&] {
        ++deliveries;
        observed = snapshot.queue_.playbackItem_;
    });
    /* en: The adapter submits into the application session, never via a simulated UI click.
     * Only the window drives poll(). Keep focus on unrelated controls across external commands.
     * zh_CN: 适配器直接提交到应用会话，不模拟控件点击。仅窗口轮询；
     * 外部命令执行时，焦点保持在其他控件上。 */
    search->setFocus();
    REQUIRE(wait_for([&] { return search->hasFocus(); }));
    REQUIRE(session.update_options({.volume_ = 0.25F, .muted_ = true}));
    shell.media_command_accepted(false);
    REQUIRE(wait_for([&] { return deliveries && volume->value() == 25 && mute->isChecked(); }));
    CHECK(search->hasFocus());
    CHECK(device.starts_ == 0);
    auto* fade{title->findChild<QAbstractAnimation*>("playbackTitleFade")};
    REQUIRE(fade);
    auto* opacity{qobject_cast<QGraphicsOpacityEffect*>(title->graphicsEffect())};
    REQUIRE(opacity);
    unsigned   fadeStarts{};
    QObject    observer;
    const auto connection{QObject::connect(fade, &QAbstractAnimation::stateChanged, &observer,
                                           [&](QAbstractAnimation::State current, QAbstractAnimation::State previous) {
                                               if (current == QAbstractAnimation::Running &&
                                                   previous == QAbstractAnimation::Stopped)
                                                   ++fadeStarts;
                                           })};
    REQUIRE(shell.open_files({first, second}));
    REQUIRE(wait_for([&] { return snapshot.state_ == Playing && snapshot.queue_.canNext_; }));
    REQUIRE(observed);
    const auto original{observed};
    CHECK(title->text() == QStringLiteral("first.flac"));
    CHECK(fadeStarts == 0);
    CHECK_FALSE(opacity->isEnabled());
    REQUIRE(device.starts_ == 1);
    expand->click();
    back->setFocus();
    REQUIRE(wait_for([&] { return back->isVisible() && back->hasFocus(); }));
    REQUIRE(session.pause());
    shell.media_command_accepted(false);
    REQUIRE(wait_for([&] { return snapshot.state_ == Paused && pause->text() == QStringLiteral("Continue"); }));
    CHECK(back->hasFocus());
    REQUIRE(session.seek(500, *original));
    shell.media_command_accepted(false);
    REQUIRE(wait_for([&] { return snapshot.state_ == Paused && progress->value() == 500; }));
    CHECK(status->text() == QStringLiteral("Paused"));
    CHECK(back->hasFocus());
    REQUIRE(session.resume());
    shell.media_command_accepted(false);
    REQUIRE(wait_for([&] { return snapshot.state_ == Playing && pause->text() == QStringLiteral("Pause"); }));
    REQUIRE(session.next());
    shell.media_command_accepted(false);
    REQUIRE(wait_for([&] { return snapshot.state_ == Playing && observed && observed != original; }));
    CHECK(stageTitle->text() == QStringLiteral("second.flac"));
    CHECK(back->hasFocus());
    const auto starts{device.starts_.load()};
    REQUIRE(session.seek(200, *original));
    shell.media_command_accepted(false);
    REQUIRE(session.update_options({.volume_ = 0.75F}));
    shell.media_command_accepted(false);
    REQUIRE(wait_for([&] { return !mute->isChecked() && volume->value() == 75; }));
    CHECK(progress->value() == 0);
    CHECK(device.starts_ == starts);
    CHECK(back->hasFocus());
    back->click();
    REQUIRE(wait_for([&] { return expand->isVisible(); }));
    CHECK(title->text() == QStringLiteral("second.flac"));
    search->setFocus();
    REQUIRE(wait_for([&] { return search->hasFocus(); }));
    const auto priorFades{fadeStarts};
    REQUIRE(session.previous());
    shell.media_command_accepted(false);
    REQUIRE(wait_for([&] { return snapshot.state_ == Playing && observed == original; }));
    CHECK(title->text() == QStringLiteral("first.flac"));
    CHECK(search->hasFocus());
    REQUIRE(fadeStarts == priorFades + 1);
    CHECK(fade->duration() == 150);
    fluent::MotionPolicy::instance().setMode(fluent::MotionPolicy::Mode::Disabled);
    CHECK(fade->state() == QAbstractAnimation::Stopped);
    CHECK_FALSE(opacity->isEnabled());
    CHECK(opacity->opacity() == 1.0);
    REQUIRE(session.next());
    shell.media_command_accepted(false);
    REQUIRE(wait_for([&] { return snapshot.state_ == Playing && title->text() == QStringLiteral("second.flac"); }));
    CHECK(fadeStarts == priorFades + 1);
    CHECK(search->hasFocus());
    QObject::disconnect(connection);
    fluent::MotionPolicy::instance().setMode(fluent::MotionPolicy::Mode::Full);
    REQUIRE(shell.open_files({second}));
    REQUIRE(session.stop());
    shell.media_command_accepted(true);
    REQUIRE(wait_for([&] { return snapshot.state_ == Stopped && pause->text() == QStringLiteral("Play"); }));
    CHECK(search->hasFocus());
    CHECK(session.queue().size() == 2);
    shell.set_media_refresh({});
    const auto detached{deliveries};
    REQUIRE(session.resume());
    shell.media_command_accepted(false);
    REQUIRE(wait_for([&] { return snapshot.state_ == Playing; }));
    CHECK(search->hasFocus());
    CHECK(deliveries == detached);
    shell.set_media_refresh([&] { ++deliveries; });
    shell.close_window();
    REQUIRE(window->isVisible());
    REQUIRE(wait_for([&] { return !window->isVisible(); }));
    REQUIRE(device.closed_);
    const auto closed{deliveries};
    shell.media_command_accepted(false);
    QTest::qWait(30);
    CHECK(deliveries == closed);
    CHECK(shell.shutdown());
}

TEST_CASE("B2 imports FLAC tags for the first selection, batch tail and queued files",
          "[desktop-queue-navigation][local-metadata]")
{
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const std::filesystem::path directory{profile.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    std::ifstream         sample{TONE_FERRY_SAMPLE, std::ios::binary};
    const std::string     bytes{std::istreambuf_iterator<char>{sample}, {}};
    constexpr std::size_t kStreamInfoEnd{4 + 4 + 34};
    REQUIRE(bytes.size() > kStreamInfoEnd);
    REQUIRE(bytes[4] == 0);
    /* en: Insert Vorbis comments after STREAMINFO while retaining the bundled file's audio frames.
     * zh_CN: 在 STREAMINFO 后插入 Vorbis 注释，保持随包文件的音频帧不变。 */
    const auto tagged{[&](std::string name, const std::vector<std::string>& fields) {
        std::string block;
        const auto  append{[&](std::size_t value) {
            for (unsigned shift{}; shift < 32; shift += 8)
                block.push_back(static_cast<char>((value >> shift) & 0xff));
        }};
        append(0);
        append(fields.size());
        for (const auto& field : fields)
        {
            append(field.size());
            block += field;
        }
        const auto    path{directory / name};
        std::ofstream file{path, std::ios::binary};
        file << bytes.substr(0, kStreamInfoEnd);
        file.put(4);
        for (const auto shift : {16, 8, 0})
            file.put(static_cast<char>((block.size() >> shift) & 0xff));
        file << block << bytes.substr(kStreamInfoEnd);
        file.close();
        REQUIRE(file);
        return path;
    }};
    const auto first{tagged("first.flac", {"TITLE=首曲", "ARTIST=甲", "ARTIST=乙", "ALBUM=甲乙集", "LYRICS=hidden"})};
    const auto second{tagged("second.flac", {"TITLE=" + std::string(1025, 'x'), "ALBUM=第二张", "ARTIST=\xff"})};
    std::vector<std::string> fields{"TITLE=追加项", "ALBUM=   "};
    for (int i{}; i < 33; ++i)
        fields.push_back("ARTIST=artist" + std::to_string(i));
    const auto                third{tagged("third.flac", fields)};
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    output->manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    REQUIRE(session.start());
    REQUIRE(session.open_file(first, "first.flac", arch::LocalFileLifetime::UserSelection, std::nullopt, {second}));
    REQUIRE(wait_for(
        [&] { return session.poll().state_ == arch::LocalPlaybackState::Playing && session.queue().size() == 2; }));
    REQUIRE(session.queue_file(third, "third.flac", tone_ferry::core::application::QueueInsertion::Append));
    REQUIRE(wait_for([&] { return !session.poll().queue_.pending_ && session.queue().size() == 3; }));
    const auto db{open_queue_probe(directory)};
    CHECK(has_queue_row(db.get(),
                        "SELECT 1 FROM tracks t JOIN track_artists a USING(track_id) "
                        "JOIN track_artists b USING(track_id) WHERE t.title='首曲' AND t.album_title='甲乙集' "
                        "AND a.artist_index=0 AND a.display_name='甲' AND b.artist_index=1 AND b.display_name='乙'"));
    CHECK(has_queue_row(db.get(),
                        "SELECT 1 FROM tracks LEFT JOIN track_artists USING(track_id) WHERE title='second.flac' "
                        "AND album_title='第二张' AND artist_index IS NULL"));
    CHECK(has_queue_row(db.get(), "SELECT 1 FROM tracks JOIN track_artists USING(track_id) WHERE title='追加项' "
                                  "AND album_title IS NULL GROUP BY track_id HAVING count(*)=32"));
    REQUIRE(session.shutdown());
}

TEST_CASE("RAL-RACE-10 desktop serializes explicit open batches across first-frame commits",
          "[desktop-queue-navigation]")
{
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const std::filesystem::path directory{profile.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const auto first{directory / "first.flac"};
    const auto second{directory / "second.flac"};
    REQUIRE(std::filesystem::copy_file(TONE_FERRY_SAMPLE, first));
    REQUIRE(std::filesystem::copy_file(TONE_FERRY_SAMPLE, second));
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    SECTION("stop, disable and close discard batches waiting for the first frame")
    {
        device.blockFromFrame_ = 0;
        device.block_          = true;
        REQUIRE(shell.open_files({first}));
        REQUIRE(shell.open_files({second}));
        REQUIRE(wait_for([&] { return device.writes_ > 0; }));
        const std::string_view action{GENERATE("stopPlayback", "settingsLocalProvider", "close")};
        const bool             lateFrame{GENERATE(false, true)};
        CAPTURE(action, lateFrame);
        auto* window{playback_window()};
        REQUIRE(window);
        REQUIRE(device.frames_ == 0);
        if (lateFrame)
        {
            /* en: Keep the UI pump idle until Audio has returned from its first successful write.
               The following write proves the start callback ran, but the owner has not accepted it.
               zh_CN: 暂停界面轮询，等音频域首次成功写入后再次写入。此时首帧回调已经执行，宿主尚未接纳。 */
            device.block_ = false;
            const auto deadline{std::chrono::steady_clock::now() + 2s};
            while (device.frames_ <= 2 && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(1ms);
            REQUIRE(device.frames_ > 2);
            REQUIRE(playback.state().snapshot_.state_ == arch::LocalPlaybackState::Opening);
            REQUIRE(session.queue().empty());
        }
        if (action == "close")
            REQUIRE(window->close());
        else
        {
            auto* button{window->findChild<QPushButton*>(QString::fromLatin1(action.data(), action.size()))};
            REQUIRE(button);
            REQUIRE(button->isEnabled());
            button->click();
            REQUIRE(wait_for([&] { return device.stops_ > 0; }));
            device.block_ = false;
            QTest::qWait(100);
            CHECK(session.queue().empty());
        }
        REQUIRE(shell.shutdown());
        CHECK(device.starts_ == 1);
        CHECK(device.closed_);
        if (!lateFrame)
            CHECK(device.frames_ == 0);
        const auto db{open_queue_probe(directory)};
        CHECK_FALSE(has_queue_row(db.get(), "SELECT 1 FROM queue_items"));
        CHECK_FALSE(has_queue_row(db.get(), "SELECT 1 FROM play_history"));
        return;
    }
    SECTION("consecutive batches preserve their entries and failed imports leave them intact")
    {
        REQUIRE(shell.open_files({}));
        REQUIRE(shell.open_files({first, second}));
        REQUIRE(shell.open_files({first}));
        REQUIRE(wait_for([&] { return session.queue().size() == 3; }));
        const auto rows{session.queue()};
        CHECK(rows[0].title_ == "first.flac");
        CHECK(rows[1].title_ == "first.flac");
        CHECK(rows[0].id_ != rows[1].id_);
        CHECK(rows[1].current_);
        CHECK(rows[2].title_ == "second.flac");
        CHECK(device.starts_ == 2);
        const auto invalid{directory / "removed.flac"};
        if (GENERATE(false, true))
            std::ofstream{invalid} << "not a FLAC";
        REQUIRE(shell.open_files({second, invalid}));
        REQUIRE(wait_for([&] { return playback.state().snapshot_.state_ == arch::LocalPlaybackState::Failed; }));
        CHECK(session.queue() == rows);
        CHECK(device.starts_ == 2);
        REQUIRE(shell.shutdown());
        const auto late{shell.open_files({first})};
        REQUIRE_FALSE(late);
        CHECK(late.error().code_ == domain::ErrorCode::Busy);
    }
}

std::vector<std::byte> signed_lyrics_provider(const fixture::FixtureKey& key)
{
    std::ifstream provider{TONE_FERRY_PROVIDER, std::ios::binary};
    REQUIRE(provider);
    std::string code{std::istreambuf_iterator<char>{provider}, {}};
    return fixture::archive_bytes(fixture::sign_lyrics_files(key, {
                                                                      {"index.js", std::move(code)}
    }));
}

void check_current_asset(sqlite3* db, const arch::LocalLyricsSelection& selection, const std::filesystem::path& path)
{
    /* en: All scenarios share a basename. Check the committed queue item and its authorized path
       against the snapshot used for lyrics rather than inferring identity from display text.
       zh_CN: 场景同名，须按歌词快照核对已提交队列项和授权路径，不能靠显示标题判断身份。 */
    sqlite3_stmt* raw{};
    const auto    prepared{
        sqlite3_prepare_v2(db,
                           "SELECT i.item_id,i.track_id,s.source_id,a.path_hint FROM queue_state q "
                           "JOIN queue_items i ON i.item_id=q.current_item_id "
                           "JOIN track_sources s ON s.source_id=i.selected_source_id AND s.track_id=i.track_id "
                           "JOIN local_assets a ON a.asset_id=s.stable_id AND a.provider_id=s.provider_id "
                           "WHERE q.queue_id='local' AND a.authorization_state='active'",
                           -1, &raw, nullptr)};
    const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement{raw, sqlite3_finalize};
    REQUIRE(prepared == SQLITE_OK);
    REQUIRE(sqlite3_step(raw) == SQLITE_ROW);
    const std::array expected{selection.item_.value().to_string(), selection.track_.value().to_string(),
                              selection.source_.value().to_string(), path.string()};
    for (int column{}; column < 4; ++column)
    {
        REQUIRE(sqlite3_column_type(raw, column) == SQLITE_TEXT);
        CHECK(std::string_view{reinterpret_cast<const char*>(sqlite3_column_text(raw, column))} == expected[column]);
    }
    CHECK(sqlite3_step(raw) == SQLITE_DONE);
}

TEST_CASE("RAL-META-01 full-screen metadata belongs to the selected FLAC", "[.][ral-meta-01]")
{
    using enum arch::LocalPlaybackState;
    const std::filesystem::path root{qgetenv("TONEFERRY_RAL_DATASET").toStdString()};
    REQUIRE_FALSE(root.empty());
    const bool             withSidecar{GENERATE(false, true)};
    const std::string_view from{withSidecar
                                    ? GENERATE("full", "lrc-only")
                                    : GENERATE("full", "cover-only", "embedded-only", "lrc-only", "bare", "mono")};
    const std::string_view to{
        withSidecar ? "bare" : GENERATE("full", "cover-only", "embedded-only", "lrc-only", "bare", "mono")};
    CAPTURE(withSidecar, from, to);
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const std::filesystem::path directory{profile.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_lyrics_provider(key), key.publicKey_,
                                       std::move(output), directory};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    auto* expand{window->findChild<QPushButton*>("openFullscreenPlayback")};
    auto* lines{window->findChild<QListWidget*>("fullscreenLyrics")};
    auto* cover{window->findChild<QLabel*>("fullscreenArtwork")};
    auto* artwork{window->findChild<QFrame*>("playbackArtwork")};
    REQUIRE((expand && lines && cover && artwork));
    auto* note{artwork->findChild<QLabel*>()};
    REQUIRE(note);
    const auto placeholder{note->pixmap().toImage()};
    REQUIRE_FALSE(placeholder.isNull());
    const auto  db{open_queue_probe(directory)};
    const auto& state{playback.state().snapshot_};
    const auto& lyrics{playback.state().lyrics_};
    const auto  openScene = [&](std::string_view scene, bool sidecar, unsigned count) {
        const auto                           path{root / "scenarios/flac" / scene / "star-spangled-banner.flac"};
        std::optional<std::filesystem::path> lrc;
        if (sidecar)
            lrc = path.parent_path() / "star-spangled-banner.lrc";
        const auto revision{lyrics.revision_};
        const auto previous{state.queue_.playbackItem_};
        const auto before{device.frames_.load()};
        REQUIRE(session.open_file(path, path.filename().string(), arch::LocalFileLifetime::UserSelection, lrc));
        shell.media_command_accepted(false);
        REQUIRE(wait_for([&] {
            return state.state_ == Playing && device.starts_ == count && device.frames_ >= before + 96000 &&
                   state.lyricsSelection_ && state.queue_.playbackItem_ != previous && session.queue().size() == count;
        }));
        REQUIRE(state.queue_.playbackItem_ == state.lyricsSelection_->item_);
        check_current_asset(db.get(), *state.lyricsSelection_, path);
        if (count == 1)
            expand->click();
        const bool synced{sidecar || scene == "full" || scene == "embedded-only"};
        const auto phase{synced ? desktop::LyricsPhase::Ready : desktop::LyricsPhase::Missing};
        REQUIRE(wait_for([&] { return cover->isVisible() && lyrics.revision_ > revision && lyrics.phase_ == phase; }));
        CHECK(lines->count() == (synced ? 8 : 0));
        CHECK(lines->isVisible() == synced);
        REQUIRE(lyrics.document_.has_value() == synced);
        if (synced)
        {
            CHECK(lyrics.document_->item_ == state.lyricsSelection_->item_);
            CHECK(lyrics.document_->source_ == state.lyricsSelection_->source_);
        }
        CHECK_FALSE(lyrics.currentLine_);
        CHECK(note->pixmap().toImage() == placeholder);
        const QPixmap brand{QStringLiteral(":/toneferry/assets/playback/cover.svg")};
        REQUIRE_FALSE(cover->pixmap().isNull());
        CHECK(cover->pixmap().toImage() ==
              brand.scaled(cover->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation).toImage());
    };
    openScene(from, withSidecar, 1);
    openScene(to, false, 2);
    REQUIRE(session.stop());
    shell.media_command_accepted(true);
    REQUIRE(wait_for([&] { return state.state_ == Stopped && device.stops_ == 2; }));
    /* en: Inspect only the stopped output. The mono fixture duplicates samples into both output
       channels, while the stereo fixtures differ within the first two seconds.
       zh_CN: 仅查看已停止的输出。单声道样本的两个输出声道一致，立体声样本在前两秒内有差异。 */
    constexpr std::size_t kFrames{96000};
    REQUIRE(device.lastPcm_.size() >= kFrames * 2 * sizeof(float));
    const auto pcm{std::span{device.lastPcm_}.first(kFrames * 2 * sizeof(float))};
    CHECK(std::ranges::any_of(pcm, [](std::byte value) { return value != std::byte{}; }));
    const bool stereo{std::ranges::any_of(std::views::iota(std::size_t{}, kFrames), [&](std::size_t i) {
        const auto frame{pcm.subspan(i * 2 * sizeof(float), 2 * sizeof(float))};
        return !std::ranges::equal(frame.first(sizeof(float)), frame.last(sizeof(float)));
    })};
    CHECK(stereo == (to != "mono"));
    REQUIRE(shell.shutdown());
}

TEST_CASE("RAL-META-03 full-screen lyrics follow paused seeks on C", "[.][ral-meta-03]")
{
    using enum arch::LocalPlaybackState;
    const std::filesystem::path root{qgetenv("TONEFERRY_RAL_DATASET").toStdString()};
    REQUIRE_FALSE(root.empty());
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const std::filesystem::path directory{profile.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_lyrics_provider(key), key.publicKey_,
                                       std::move(output), directory};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    auto* expand{window->findChild<QPushButton*>("openFullscreenPlayback")};
    auto* lines{window->findChild<QListWidget*>("fullscreenLyrics")};
    auto* progress{window->findChild<QSlider*>("playbackProgress")};
    auto* pause{window->findChild<QPushButton*>("pausePlayback")};
    REQUIRE((expand && lines && progress && pause));
    const auto& state{playback.state().snapshot_};
    const auto& lyrics{playback.state().lyrics_};
    REQUIRE(shell.open_files({root / "audio/flac/star-spangled-banner.flac"}));
    REQUIRE(wait_for([&] { return state.state_ == Playing && expand->isEnabled(); }));
    expand->click();
    REQUIRE(wait_for([&] { return lines->isVisible() && lines->count() == 8 && progress->isEnabled(); }));
    pause->click();
    REQUIRE(wait_for([&] { return state.state_ == Paused && progress->isEnabled(); }));
    const auto frames{device.frames_.load()};
    progress->setValue(45000);
    REQUIRE(wait_for([&] {
        return state.state_ == Paused && state.positionMs_ == 45000 && lyrics.currentLine_ == 4 &&
               lines->item(4)->font().bold();
    }));
    progress->setValue(0);
    REQUIRE(wait_for([&] { return state.state_ == Paused && state.positionMs_ == 0 && !lyrics.currentLine_; }));
    REQUIRE(lines->count() == 8);
    for (int i{}; i < lines->count(); ++i)
        CHECK_FALSE(lines->item(i)->font().bold());
    CHECK(device.frames_ == frames);
    REQUIRE(shell.shutdown());
}

TEST_CASE("desktop co-selects LRC and requests local lyrics without restarting playback", "[desktop-local-lyrics]")
{
    using enum arch::LocalPlaybackState;
    QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const std::filesystem::path directory{profile.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const auto song{QStringLiteral(
        "Moonlight Sonata - Beethoven - Piano Sonata No. 14 in C-Sharp Minor, Op. 27 No. 2 - First Movement")};
    const auto music{profile.filePath(song + QStringLiteral(".flac"))};
    const auto sidecar{profile.filePath(song + QStringLiteral(".lrc"))};
    const auto other{profile.filePath(QStringLiteral("Other.flac"))};
    const auto plain{profile.filePath(QStringLiteral("Plain.flac"))};
    const auto plainSidecar{profile.filePath(QStringLiteral("Plain.lrc"))};
    REQUIRE(QFile::copy(QStringLiteral(TONE_FERRY_SAMPLE), music));
    REQUIRE(QFile::copy(QStringLiteral(TONE_FERRY_SAMPLE), other));
    REQUIRE(QFile::copy(QStringLiteral(TONE_FERRY_SAMPLE), plain));
    {
        std::ofstream file{plainSidecar.toStdString()};
        REQUIRE(file << "纯文本第一行\n");
        for (int line{2}; line <= 24; ++line)
            REQUIRE(file << "纯文本第" << line << "行\n");
    }
    {
        std::ofstream file{sidecar.toStdString()};
        REQUIRE(file << "[00:01]明示歌词\n[00:01.200]第二行\n");
        for (int second{2}; second < 24; ++second)
            REQUIRE(file << std::format("[00:{:02}]后续歌词\n", second));
    }
    const fixture::FixtureKey key{1};
    auto                      archive{signed_lyrics_provider(key)};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    device.manualDrain_ = true;
    std::optional<domain::Result<arch::LocalLyricsDocument>> old, current;
    std::optional<tone_ferry::core::application::Status>     lateSave;
    int                                                      plainReceipts{}, syncedReceipts{};
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, std::move(archive), key.publicKey_, std::move(output),
                                       directory};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    auto* open{window->findChild<QPushButton*>(QStringLiteral("openLocalFile"))};
    REQUIRE(open);
    window->activateWindow();
    REQUIRE(QTest::qWaitForWindowFocused(window));
    /* en: RAL-META-02 rejects an unrelated sidecar before playback. Reuse the picker to prove
       the rejected selection cannot affect the matching pair that follows.
       zh_CN: RAL-META-02 在起播前拒绝不同名的旁文件。复用选择器确认拒绝后仍可正常同选。 */
    REQUIRE(select_file(*open, music, plainSidecar));
    auto* selectionStatus{window->findChild<QLabel*>("playbackStatus")};
    REQUIRE(selectionStatus);
    CHECK(selectionStatus->text() == QStringLiteral("The .lrc file must share the FLAC file's name and folder."));
    CHECK(session.poll().state_ == Idle);
    CHECK(session.queue().empty());
    CHECK(device.starts_ == 0);
    CHECK(device.writes_ == 0);
    window->activateWindow();
    REQUIRE(QTest::qWaitForWindowFocused(window));
    REQUIRE(select_file(*open, music, sidecar));
    window->activateWindow();
    REQUIRE(QTest::qWaitForWindowFocused(window));
    REQUIRE(wait_for([&] { return session.poll().state_ == Playing && session.saved_track().has_value(); }));
    const auto track{session.saved_track()};
    REQUIRE(track);
    const auto startCount{device.starts_.load()};
    const auto file{directory / "toneferry.db"};
    sqlite3*   raw{};
    REQUIRE(sqlite3_open_v2(file.c_str(), &raw, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db{raw, sqlite3_close};
    REQUIRE(sqlite3_busy_timeout(db.get(), 3000) == SQLITE_OK);
    const auto query{std::format("INSERT INTO lyrics_offsets VALUES ('{}',-250,0)", track->value().to_string())};
    REQUIRE(sqlite3_exec(db.get(), query.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK);
    REQUIRE(session.load_current_lyrics([&](auto&& result) noexcept { old.emplace(std::move(result)); }));
    REQUIRE(session.load_current_lyrics([&](auto&& result) noexcept { current.emplace(std::move(result)); }));
    REQUIRE(wait_for([&] {
        static_cast<void>(session.poll());
        return old.has_value() && current.has_value();
    }));
    REQUIRE_FALSE(*old);
    CHECK(old->error().code_ == domain::ErrorCode::Cancelled);
    INFO((*current ? "lyrics loaded" : current->error().messageKey_));
    REQUIRE(*current);
    CHECK((*current)->track_ == *track);
    CHECK((*current)->offsetMs_ == -250);
    REQUIRE((*current)->timeline_.lines().size() == 24);
    CHECK((*current)->timeline_.lines().front().text_ == "明示歌词");
    CHECK((*current)->timeline_.current_line(1250, (*current)->offsetMs_) == 0);
    CHECK(session.poll().state_ == Playing);
    CHECK(device.starts_ == startCount);
    const auto cached_files{[] {
        std::size_t count{};
        for (const auto& fd : std::filesystem::directory_iterator{"/proc/self/fd"})
        {
            std::error_code ignored;
            if (std::filesystem::read_symlink(fd.path(), ignored).native() == "/memfd:toneferry-lyrics (deleted)")
                ++count;
        }
        return count;
    }};
    REQUIRE(cached_files() == 1);
    REQUIRE(sqlite3_exec(db.get(), "UPDATE lyrics_offsets SET offset_ms=125", nullptr, nullptr, nullptr) == SQLITE_OK);
    current.reset();
    REQUIRE(session.load_current_lyrics([&](auto&& result) noexcept { current.emplace(std::move(result)); }));
    REQUIRE(wait_for([&] {
        static_cast<void>(session.poll());
        return current.has_value();
    }));
    REQUIRE(*current);
    CHECK((*current)->offsetMs_ == 125);
    CHECK(cached_files() == 1);

    auto* fullscreen{window->findChild<QWidget*>(QStringLiteral("fullscreenPlayback"))};
    auto* expand{window->findChild<QPushButton*>(QStringLiteral("openFullscreenPlayback"))};
    auto* back{window->findChild<QPushButton*>(QStringLiteral("closeFullscreenPlayback"))};
    auto* lines{window->findChild<QListWidget*>(QStringLiteral("fullscreenLyrics"))};
    auto* lyricsStatus{window->findChild<QLabel*>(QStringLiteral("fullscreenLyricsStatus"))};
    auto* progress{window->findChild<QSlider*>(QStringLiteral("playbackProgress"))};
    auto* pause{window->findChild<QPushButton*>(QStringLiteral("pausePlayback"))};
    auto* routes{window->findChild<QTabWidget*>(QStringLiteral("localRoutes"))};
    REQUIRE((fullscreen && expand && back && lines && lyricsStatus && progress && pause && routes));
    const auto route{routes->currentIndex()};
    const auto windowMode{window->windowState()};
    expand->setFocus();
    QTest::keyClick(expand, Qt::Key_Space);
    REQUIRE(wait_for([&] { return fullscreen->isVisible() && lines->count() == 24 && progress->isEnabled(); }));
    CHECK(window->focusWidget() == back);
    CHECK_FALSE(routes->isVisible());
    CHECK(progress->isVisible());
    CHECK(window->windowState() == windowMode);
    CHECK(device.starts_ == startCount);
    CHECK(lyricsStatus->text() == QStringLiteral("Synced lyrics"));
    CHECK_FALSE(lines->item(0)->font().bold());

    pause->click();
    REQUIRE(wait_for([&] { return playback.state().snapshot_.state_ == Paused && progress->isEnabled(); }));
    progress->setSliderDown(true);
    progress->setSliderPosition(1400);
    CHECK_FALSE(lines->item(1)->font().bold());
    progress->setSliderDown(false);
    REQUIRE(wait_for([&] {
        return playback.state().snapshot_.state_ == Paused && progress->value() == 1400 &&
               lines->item(1)->font().bold();
    }));
    auto* scroll{lines->verticalScrollBar()};
    REQUIRE(scroll->maximum() > 0);
    /* en: Run the timed reading check in a separate window. Keyboard navigation must not
       depend on the compositor keeping an idle window focused for the entire grace period.
       zh_CN: 计时阅读检查单独创建窗口，键盘导航不依赖合成器在整个保护期内为闲置窗口保留焦点。 */
    const bool manualReading{GENERATE(false, true)};
    CAPTURE(manualReading);
    if (manualReading)
    {
        scroll->setSliderDown(true);
        scroll->setSliderPosition(scroll->maximum());
        QTest::qWait(1000);
        const auto    manualPosition{scroll->value()};
        QElapsedTimer sinceRelease;
        sinceRelease.start();
        scroll->setSliderDown(false);
        REQUIRE_FALSE(lines->viewport()->rect().intersects(lines->visualItemRect(lines->item(0))));
        progress->setValue(900);
        REQUIRE(
            wait_for([&] { return playback.state().snapshot_.positionMs_ == 900 && lines->item(0)->font().bold(); }));
        CHECK_FALSE(lines->item(1)->font().bold());
        CHECK(lines->item(1)->foreground().style() == Qt::NoBrush);
        CHECK(scroll->value() == manualPosition);
        REQUIRE(wait_for([&] { return lines->viewport()->rect().intersects(lines->visualItemRect(lines->item(0))); }));
        CHECK(sinceRelease.elapsed() >= 5000);
        CHECK(playback.state().snapshot_.state_ == Paused);
        CHECK(progress->value() == 900);
        REQUIRE(shell.shutdown());
        return;
    }
    progress->setValue(1100);
    REQUIRE(wait_for([&] {
        return playback.state().snapshot_.state_ == Paused && playback.state().snapshot_.positionMs_ == 1100 &&
               progress->value() == 1100 && lines->item(1)->font().bold();
    }));
    auto* timing{window->findChild<QPushButton*>(QStringLiteral("fullscreenLyricsTiming"))};
    auto* size{window->findChild<QComboBox*>(QStringLiteral("fullscreenLyricsSize"))};
    auto* offsetPanel{window->findChild<QScrollArea*>(QStringLiteral("fullscreenLyricsOffsetPanel"))};
    auto* offsetValue{window->findChild<QLabel*>(QStringLiteral("fullscreenLyricsOffset"))};
    auto* offsetStatus{window->findChild<QLabel*>(QStringLiteral("fullscreenLyricsOffsetStatus"))};
    auto* later{window->findChild<QPushButton*>(QStringLiteral("fullscreenLyricsLater"))};
    auto* reset{window->findChild<QPushButton*>(QStringLiteral("fullscreenLyricsOffsetReset"))};
    REQUIRE((timing && size && offsetPanel && offsetValue && offsetStatus && later && reset));
    REQUIRE(timing->isVisible());
    window->activateWindow();
    REQUIRE(QTest::qWaitForWindowFocused(window));
    timing->setFocus();
    REQUIRE(wait_for([&] { return timing->hasFocus(); }));
    QTest::keyClick(timing, Qt::Key_Space);
    REQUIRE(offsetPanel->isVisible());
    REQUIRE(size->hasFocus());
    auto* detail{window->findChild<QAbstractAnimation*>("fullscreenDetailMotion")};
    REQUIRE(detail);
    REQUIRE(detail->state() == QAbstractAnimation::Running);
    CHECK(detail->duration() == 150);
    QApplication::processEvents();
    detail->setCurrentTime(75);
    CHECK_FALSE(offsetPanel->horizontalScrollBar()->isVisible());
    auto* layer{qobject_cast<QGraphicsOpacityEffect*>(offsetPanel->graphicsEffect())};
    REQUIRE(layer);
    CHECK(layer->opacity() > 0.);
    CHECK(layer->opacity() < 1.);
    if (const auto path{qEnvironmentVariable("TONEFERRY_TEST_TIMING_CAPTURE")}; !path.isEmpty())
        REQUIRE(window->grab().save(path + ".mid.png"));
    detail->setCurrentTime(detail->duration());
    CHECK_FALSE(layer->isEnabled());
    CHECK_FALSE(size->accessibleName().isEmpty());
    REQUIRE(size->count() == 3);
    REQUIRE(size->currentIndex() == 1);
    const auto fontSize{[](const QFont& font) {
        return font.pixelSize() > 0 ? static_cast<double>(font.pixelSize()) : font.pointSizeF();
    }};
    const auto medium{fontSize(lines->font())};
    const auto editStarts{device.starts_.load()};
    const auto lyricsRevision{playback.state().lyrics_.revision_};
    QTest::keyClick(size, Qt::Key_Up);
    REQUIRE(size->currentIndex() == 0);
    CHECK(fontSize(lines->font()) < medium);
    QTest::keyClick(size, Qt::Key_Down);
    CHECK(size->currentIndex() == 1);
    CHECK(fontSize(lines->font()) == medium);
    QTest::keyClick(size, Qt::Key_Down);
    REQUIRE(size->currentIndex() == 2);
    const auto large{fontSize(lines->font())};
    CHECK(large > medium);
    CHECK(fontSize(lines->item(1)->font()) > large);
    CHECK(lines->item(1)->font().bold());
    CHECK(playback.state().lyrics_.revision_ == lyricsRevision);
    CHECK(playback.state().snapshot_.state_ == Paused);
    CHECK(progress->value() == 1100);
    CHECK(device.starts_ == editStarts);
    CHECK(offsetValue->text() == QStringLiteral("Lyrics offset: +125 ms"));
    REQUIRE(sqlite3_exec(db.get(), "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK);
    later->click();
    CHECK(offsetValue->text() == QStringLiteral("Lyrics offset: +125 ms"));
    CHECK_FALSE(later->isEnabled());
    CHECK(offsetStatus->text() == QStringLiteral("Saving lyrics timing…"));
    CHECK(lines->item(1)->font().bold());
    REQUIRE(sqlite3_exec(db.get(), "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK);
    REQUIRE(wait_for([&] { return offsetValue->text() == QStringLiteral("Lyrics offset: +25 ms"); }));
    CHECK(lines->item(0)->font().bold());
    CHECK_FALSE(lines->item(1)->font().bold());
    REQUIRE(sqlite3_exec(db.get(),
                         "CREATE TRIGGER reject_offset BEFORE UPDATE ON lyrics_offsets "
                         "BEGIN SELECT RAISE(ABORT,'test'); END",
                         nullptr, nullptr, nullptr) == SQLITE_OK);
    later->click();
    REQUIRE(wait_for(
        [&] { return offsetStatus->text() == QStringLiteral("Lyrics timing could not be saved. Try again."); }));
    CHECK(offsetValue->text() == QStringLiteral("Lyrics offset: +25 ms"));
    CHECK(lines->item(0)->font().bold());
    REQUIRE(sqlite3_exec(db.get(), "DROP TRIGGER reject_offset", nullptr, nullptr, nullptr) == SQLITE_OK);
    reset->click();
    REQUIRE(wait_for([&] { return offsetValue->text() == QStringLiteral("Lyrics offset: 0 ms"); }));
    CHECK_FALSE(reset->isEnabled());
    current.reset();
    REQUIRE(session.load_current_lyrics([&](auto&& result) noexcept { current.emplace(std::move(result)); }));
    REQUIRE(wait_for([&] {
        static_cast<void>(session.poll());
        return current.has_value();
    }));
    REQUIRE(*current);
    CHECK((*current)->offsetMs_ == 0);
    /* en: At 1100 ms, −100 ms lands exactly on the first timestamp; one more step precedes it.
       zh_CN: 播放位置为 1100 ms 时，−100 ms 恰好命中首句，再调一步就早于首句。 */
    later->click();
    REQUIRE(wait_for([&] { return offsetValue->text() == QStringLiteral("Lyrics offset: -100 ms"); }));
    CHECK(lines->item(0)->font().bold());
    later->click();
    REQUIRE(wait_for([&] { return offsetValue->text() == QStringLiteral("Lyrics offset: -200 ms"); }));
    CHECK_FALSE(playback.state().lyrics_.currentLine_);
    CHECK_FALSE(lines->item(0)->font().bold());
    CHECK_FALSE(lines->item(1)->font().bold());
    reset->click();
    REQUIRE(wait_for(
        [&] { return offsetValue->text() == QStringLiteral("Lyrics offset: 0 ms") && lines->item(0)->font().bold(); }));
    CHECK(device.starts_ == editStarts);
    CHECK(progress->value() == 1100);
    window->activateWindow();
    REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
    auto* openQueue{window->findChild<QPushButton*>(QStringLiteral("openPlaybackQueue"))};
    auto* queuePanel{window->findChild<QWidget*>(QStringLiteral("fullscreenQueuePanel"))};
    auto* queueRows{window->findChild<fluent::collections::ListView*>("fullscreenQueueList")};
    auto* source{window->findChild<QPushButton*>(QStringLiteral("fullscreenTrackSource"))};
    auto* files{window->findChild<QListWidget*>(QStringLiteral("fullscreenSourceList"))};
    REQUIRE((openQueue && queuePanel && queueRows && source && files));
    source->click();
    REQUIRE(files->isVisible());
    CHECK_FALSE(offsetPanel->isVisible());
    timing->click();
    CHECK_FALSE(files->isVisible());
    CHECK(offsetPanel->isVisible());
    openQueue->click();
    CHECK(queuePanel->isVisible());
    CHECK(detail->state() == QAbstractAnimation::Stopped);
    CHECK_FALSE(offsetPanel->isVisible());
    QTest::keyClick(queueRows, Qt::Key_Escape);
    CHECK_FALSE(queuePanel->isVisible());
    CHECK_FALSE(offsetPanel->isVisible());
    CHECK(window->focusWidget() == openQueue);
    timing->click();
    REQUIRE(offsetPanel->isVisible());
    timing->setFocus();
    QTest::keyClick(timing, Qt::Key_Escape);
    REQUIRE(wait_for([&] { return !offsetPanel->isVisible(); }));
    CHECK(fullscreen->isVisible());
    CHECK(window->focusWidget() == timing);
    const auto originalSize{window->size()};
    window->resize(1440, 900);
    QApplication::processEvents();
    auto* cover{window->findChild<QLabel*>("fullscreenArtwork")};
    auto* heart{window->findChild<QPushButton*>("fullscreenFavorite")};
    REQUIRE((cover && heart));
    CHECK(cover->width() == cover->height());
    CHECK(cover->width() >= 320);
    CHECK(cover->mapTo(window, cover->rect().topRight()).x() < lines->mapTo(window, QPoint{}).x());
    CHECK_FALSE(lines->item(0)->icon().isNull());
    CHECK(lines->item(1)->icon().isNull());
    CHECK_FALSE(back->icon().isNull());
    CHECK_FALSE(timing->icon().isNull());
    auto* barHeart{window->findChild<QPushButton*>("favoritePlayback")};
    REQUIRE(barHeart);
    REQUIRE(wait_for([&] { return heart->isEnabled(); }));
    heart->click();
    REQUIRE(wait_for([&] { return heart->isEnabled() && heart->isChecked() && barHeart->isChecked(); }));
    barHeart->click();
    REQUIRE(wait_for([&] { return heart->isEnabled() && !heart->isChecked() && !barHeart->isChecked(); }));
    if (const auto capture{qEnvironmentVariable("TONEFERRY_TEST_FULLSCREEN_CAPTURE")}; !capture.isEmpty())
        REQUIRE(window->grab().save(capture));
    window->resize(originalSize);
    QApplication::processEvents();
    const auto startsAtExit{device.starts_.load()};
    window->activateWindow();
    REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
    back->setFocus();
    QTest::keyClick(back, Qt::Key_Escape);
    REQUIRE(wait_for([&] { return !fullscreen->isVisible(); }));
    CHECK(window->focusWidget() == expand);
    CHECK(routes->currentIndex() == route);
    CHECK(progress->value() == 1100);
    CHECK(window->findChildren<QSlider*>(QStringLiteral("playbackProgress")).size() == 1);
    CHECK(device.starts_ == startsAtExit);
    auto* scale{window->findChild<QComboBox*>(QStringLiteral("settingsFontScale"))};
    REQUIRE((scale && scale->isEnabled()));
    const auto initialWindowFont{fontSize(window->font())};
    scale->setFocus();
    QTest::keyClick(scale, Qt::Key_End);
    REQUIRE(wait_for([&] { return session.font_scale() == 200 && scale->isEnabled(); }));
    CHECK(fontSize(window->font()) == 2 * initialWindowFont);
    CHECK(fontSize(lyricsStatus->font()) == fontSize(window->font()));
    CHECK(fontSize(offsetValue->font()) == fontSize(window->font()));
    window->resize(960, 600);
    REQUIRE(wait_for([&] { return pause->height() >= pause->minimumSizeHint().height(); }));
    expand->click();
    REQUIRE(wait_for([&] { return timing->isVisible() && lines->count() == 24; }));
    timing->click();
    REQUIRE(wait_for([&] { return size->hasFocus(); }));
    if (detail->state() == QAbstractAnimation::Running)
        detail->setCurrentTime(detail->duration());
    auto* earlier{window->findChild<QPushButton*>(QStringLiteral("fullscreenLyricsEarlier"))};
    auto* heading{window->findChild<QLabel*>(QStringLiteral("fullscreenTrackTitle"))};
    REQUIRE((earlier && heading));
    QApplication::processEvents();
    if (const auto path{qEnvironmentVariable("TONEFERRY_TEST_TIMING_CAPTURE")}; !path.isEmpty())
        REQUIRE(window->grab().save(path));
    CHECK(window->size() == QSize(960, 600));
    CHECK_FALSE(offsetPanel->horizontalScrollBar()->isVisible());
    CHECK(size->visibleRegion().boundingRect() == size->rect());
    for (auto* action : {later, reset, earlier})
    {
        CHECK(action->height() >= action->minimumSizeHint().height());
        CHECK(action->width() >= action->minimumSizeHint().width());
    }
    CHECK(pause->height() >= pause->minimumSizeHint().height());
    CHECK(heading->height() >= heading->fontMetrics().height());
    CHECK(lines->viewport()->height() >= lines->sizeHintForRow(0));
    CHECK(lines->item(0)->font().bold());
    CHECK(progress->value() == 1100);
    CHECK(device.starts_ == startsAtExit);
    for (int step{}; step < 4 && !earlier->hasFocus(); ++step)
        QTest::keyClick(window->focusWidget(), Qt::Key_Tab);
    REQUIRE(earlier->hasFocus());
    CHECK(earlier->visibleRegion().boundingRect() == earlier->rect());
    QTest::keyClick(earlier, Qt::Key_Escape);
    REQUIRE(timing->hasFocus());
    QTest::keyClick(timing, Qt::Key_Escape);
    REQUIRE(expand->hasFocus());
    pause->click();
    REQUIRE(wait_for([&] { return playback.state().snapshot_.state_ == Playing; }));
    const auto startsBeforeChange{device.starts_.load()};
    const auto previousSelection{playback.state().snapshot_.lyricsSelection_};
    REQUIRE(previousSelection);
    const auto offsetReceipt{[&](auto result) noexcept { lateSave.emplace(std::move(result)); }};
    REQUIRE(session.set_current_lyrics_offset(*previousSelection, -100, offsetReceipt));

    old.reset();
    REQUIRE(session.load_current_lyrics([&](auto&& result) noexcept { old.emplace(std::move(result)); }));
    REQUIRE(session.open_file(other.toStdString(), "Other"));
    REQUIRE(wait_for([&] {
        const auto state{session.poll().state_};
        return old.has_value() && lateSave.has_value() && state == Playing && session.saved_track() != track &&
               session.saved_track().has_value();
    }));
    REQUIRE_FALSE(*old);
    CHECK(old->error().code_ == domain::ErrorCode::Cancelled);
    REQUIRE(*lateSave);
    lateSave.reset();
    const auto staleOffset{session.set_current_lyrics_offset(*previousSelection, 99, offsetReceipt)};
    REQUIRE_FALSE(staleOffset);
    CHECK(staleOffset.error().code_ == domain::ErrorCode::Conflict);
    CHECK_FALSE(lateSave);
    const auto offsetQuery{
        std::format("SELECT offset_ms FROM lyrics_offsets WHERE track_id='{}'", track->value().to_string())};
    sqlite3_stmt* stmt{};
    REQUIRE(sqlite3_prepare_v2(db.get(), offsetQuery.c_str(), -1, &stmt, nullptr) == SQLITE_OK);
    const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> offsetRow{stmt, sqlite3_finalize};
    REQUIRE(sqlite3_step(offsetRow.get()) == SQLITE_ROW);
    CHECK(sqlite3_column_int(offsetRow.get(), 0) == -100);
    REQUIRE(sqlite3_step(offsetRow.get()) == SQLITE_DONE);

    current.reset();
    REQUIRE(session.load_current_lyrics([&](auto&& result) noexcept { current.emplace(std::move(result)); }));
    REQUIRE(wait_for([&] {
        static_cast<void>(session.poll());
        return current.has_value();
    }));
    REQUIRE_FALSE(*current);
    CHECK(current->error().code_ == domain::ErrorCode::NotFound);
    CHECK(session.poll().state_ == Playing);
    CHECK(device.starts_ == startsBeforeChange + 1);
    CHECK(cached_files() == 1);
    const auto modeBeforeShortcut{window->windowState()};
    QTest::keyClick(pause, Qt::Key_F, Qt::ControlModifier | Qt::ShiftModifier);
    REQUIRE(wait_for(
        [&] { return fullscreen->isVisible() && lyricsStatus->text() == QStringLiteral("No lyrics available."); }));
    CHECK(window->windowState() == modeBeforeShortcut);
    CHECK(lines->count() == 0);
    CHECK_FALSE(lines->isVisible());
    CHECK(timing->isVisible());
    CHECK_FALSE(timing->isEnabled());
    CHECK(device.starts_ == startsBeforeChange + 1);
    source->click();
    REQUIRE(files->isVisible());
    REQUIRE(files->count() == 1);
    CHECK(files->item(0)->text() == QStringLiteral("Other"));
    REQUIRE(session.open_file(plain.toStdString(), "Plain", arch::LocalFileLifetime::UserSelection,
                              std::filesystem::path{plainSidecar.toStdString()}));
    REQUIRE(wait_for([&] { return session.poll().state_ == Playing && device.starts_ == startsBeforeChange + 2; }));
    REQUIRE(wait_for([&] { return lines->isVisible() && lyricsStatus->text() == QStringLiteral("Unsynced lyrics"); }));
    REQUIRE(lines->count() == 24);
    REQUIRE(files->count() == 1);
    CHECK(files->item(0)->text() == QStringLiteral("Plain"));
    CHECK(lines->item(0)->text() == QStringLiteral("纯文本第一行"));
    CHECK_FALSE(lines->item(0)->font().bold());
    timing->click();
    REQUIRE(size->isVisible());
    CHECK(size->currentIndex() == 2);
    CHECK(fontSize(lines->font()) == 2 * large);
    CHECK_FALSE(offsetValue->isVisible());
    CHECK_FALSE(later->isVisible());
    CHECK(device.starts_ == startsBeforeChange + 2);
    timing->click();
    pause->click();
    REQUIRE(wait_for([&] { return playback.state().snapshot_.state_ == Paused && progress->isEnabled(); }));
    REQUIRE(scroll->maximum() > 0);
    scroll->triggerAction(QAbstractSlider::SliderPageStepAdd);
    const auto readingPosition{scroll->value()};
    REQUIRE(readingPosition > 0);
    for (const int target : {1400, 200})
    {
        progress->setValue(target);
        REQUIRE(wait_for([&] {
            return playback.state().snapshot_.state_ == Paused &&
                   playback.state().snapshot_.positionMs_ == static_cast<std::uint32_t>(target) &&
                   progress->isEnabled();
        }));
        CHECK(scroll->value() == readingPosition);
        CHECK_FALSE(playback.state().lyrics_.currentLine_);
        for (int row{}; row < lines->count(); ++row)
            CHECK_FALSE(lines->item(row)->font().bold());
    }
    /* en: Outlast the five-second manual-scroll grace period before testing live progress.
       zh_CN: 等手动滚动的五秒保护期结束后，再检查实际播放进度推进时的行为。 */
    QTest::qWait(5500);
    pause->click();
    REQUIRE(wait_for([&] { return playback.state().snapshot_.state_ == Playing; }));
    device.consume_ = 4800;
    REQUIRE(wait_for([&] { return playback.state().snapshot_.positionMs_ >= 300; }));
    CHECK(scroll->value() == readingPosition);
    CHECK_FALSE(playback.state().lyrics_.currentLine_);

    /* en: Equal row counts must not carry the current line or its styling into plain lyrics.
       zh_CN: 两首歌行数相同时，纯文本歌词也不能继承上一曲的当前行或样式。 */
    /* en: Switch before the owner polls either outgoing read. Returning to the same file
       must not revive its first request or leak the intermediate synchronized document.
       zh_CN: 两次都在拥有者轮询旧读取前切歌。回到同一文件时，首个请求不能复活，中间的同步歌词不能串入。 */
    old.reset();
    current.reset();
    REQUIRE(session.load_current_lyrics([&](auto&& result) noexcept {
        ++plainReceipts;
        old.emplace(std::move(result));
    }));
    REQUIRE_FALSE(old);
    const auto beforeReplay{device.starts_.load()};
    REQUIRE(session.open_file(music.toStdString(), song.toStdString(), arch::LocalFileLifetime::UserSelection,
                              std::filesystem::path{sidecar.toStdString()}));
    REQUIRE(wait_for([&] {
        return session.poll().state_ == Playing && device.starts_ == beforeReplay + 1 &&
               playback.state().snapshot_.state_ == Playing &&
               lyricsStatus->text() == QStringLiteral("Synced lyrics") && lines->count() == 24 && progress->isEnabled();
    }));
    pause->click();
    REQUIRE(wait_for([&] { return playback.state().snapshot_.state_ == Paused && progress->isEnabled(); }));
    progress->setValue(1400);
    REQUIRE(wait_for([&] { return lines->count() == 24 && lines->item(1)->font().bold(); }));
    REQUIRE(lines->item(1)->foreground().style() != Qt::NoBrush);
    REQUIRE_FALSE(lines->item(1)->icon().isNull());
    CHECK(lines->item(1)->background().style() == Qt::NoBrush);
    REQUIRE(scroll->maximum() > scroll->minimum());
    scroll->setValue(scroll->maximum());
    REQUIRE(session.load_current_lyrics([&](auto&& result) noexcept {
        ++syncedReceipts;
        current.emplace(std::move(result));
    }));
    REQUIRE_FALSE(current);
    const auto beforePlain{device.starts_.load()};
    REQUIRE(session.open_file(plain.toStdString(), "Plain", arch::LocalFileLifetime::UserSelection,
                              std::filesystem::path{plainSidecar.toStdString()}));
    REQUIRE(wait_for([&] {
        return session.poll().state_ == Playing && device.starts_ == beforePlain + 1 &&
               playback.state().snapshot_.state_ == Playing &&
               lyricsStatus->text() == QStringLiteral("Unsynced lyrics") && lines->count() == 24;
    }));
    REQUIRE(wait_for([&] { return old.has_value() && current.has_value(); }));
    REQUIRE_FALSE(*old);
    REQUIRE_FALSE(*current);
    CHECK(old->error().code_ == domain::ErrorCode::Cancelled);
    CHECK(current->error().code_ == domain::ErrorCode::Cancelled);
    CHECK(wait_for([&] { return scroll->value() == scroll->minimum(); }));
    CHECK(lines->currentRow() == -1);
    CHECK(lines->item(1)->text() == QStringLiteral("纯文本第2行"));
    CHECK_FALSE(lines->item(1)->font().bold());
    CHECK(lines->item(1)->foreground().style() == Qt::NoBrush);
    CHECK(lines->item(1)->background().style() == Qt::NoBrush);
    CHECK_FALSE(playback.state().lyrics_.currentLine_);
    CHECK(fullscreen->isVisible());
    using tone_ferry::core::application::PluginViewState;
    REQUIRE(session.plugins().set_local_source_enabled(false));
    REQUIRE(wait_for([&] {
        static_cast<void>(session.poll());
        return session.plugins().local_source_state() == PluginViewState::Disabled;
    }));
    CHECK(cached_files() == 0);
    REQUIRE(shell.shutdown());
    CHECK(plainReceipts == 1);
    CHECK(syncedReceipts == 1);
}

TEST_CASE("UI-14 home keeps a long title accessible on one line", "[desktop-fullscreen-controls]")
{
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const auto directory{std::filesystem::path{profile.path().toStdString()}};
    const auto lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    output->manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    window->activateWindow();
    REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
    auto* hero{window->findChild<fluent::textfields::Label*>(QStringLiteral("homeHeroTitle"))};
    auto* open{window->findChild<QPushButton*>(QStringLiteral("openLocalFile"))};
    auto* action{open};
    auto* scale{window->findChild<QComboBox*>(QStringLiteral("settingsFontScale"))};
    REQUIRE((hero && open && action && scale));
    using Theme = domain::AppearanceTheme;
    const auto theme{GENERATE(Theme::Light, Theme::Dark, Theme::HighContrast)};
    CAPTURE(theme);
    auto* menu{window->findChild<QMenu*>("themeMenu")};
    auto* primary{window->findChild<QPushButton*>("homePrimaryAction")};
    auto* recent{window->findChild<QWidget*>("homeRecentPlays")};
    REQUIRE((menu && primary && recent));
    menu->actions().at(static_cast<int>(theme))->trigger();
    REQUIRE(wait_for([&] { return session.appearance() && session.appearance()->theme_ == theme; }));
    CHECK(primary->isHidden());
    CHECK(recent->isHidden());
    CHECK(action->property("toneferryAccent").toBool());
    CHECK(hero->wordWrap());
    window->resize(960, 600);
    auto* home{window->findChild<QWidget*>("homeContent")};
    REQUIRE(home);
    auto* scroll{qobject_cast<QScrollArea*>(home->parentWidget()->parentWidget())};
    REQUIRE(scroll);
    REQUIRE(wait_for([&] { return action->isEnabled() && open->isEnabled(); }));
    CHECK(scroll->verticalScrollBar()->value() == scroll->verticalScrollBar()->minimum());
    CHECK(action->visibleRegion().boundingRect() == action->rect());
    CHECK(open->visibleRegion().boundingRect() == open->rect());
    auto* library{window->findChild<QPushButton*>("openLocalLibrary")};
    REQUIRE(library);
    CHECK_FALSE(home->findChild<QComboBox*>());
    CHECK_FALSE(home->findChild<QPushButton*>("settingsLocalProvider"));
    CHECK_FALSE(home->findChild<QPushButton*>("playSample"));
    const auto tabBetweenActions{[&](bool scrollAway) {
        if (!recent->isHidden())
            return;
        open->setFocus(Qt::TabFocusReason);
        QTest::keyClick(open, Qt::Key_Tab);
        REQUIRE(wait_for([&] { return library->hasFocus(); }));
        if (scrollAway)
            scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());
        QTest::keyClick(library, Qt::Key_Tab, Qt::ShiftModifier);
        REQUIRE(wait_for([&] { return open->hasFocus() && open->visibleRegion().boundingRect() == open->rect(); }));
    }};
    tabBetweenActions(false);
    /* en: Force overflow only for scroll recovery. The natural layout may fit with smaller fonts.
       zh_CN: 仅在验证滚动恢复时制造溢出，小字号下自然布局可能无需滚动。 */
    const int minimum{home->minimumHeight()};
    home->setMinimumHeight(home->height() + scroll->viewport()->height());
    REQUIRE(wait_for([&] { return scroll->verticalScrollBar()->maximum() >= scroll->viewport()->height(); }));
    tabBetweenActions(true);
    home->setMinimumHeight(minimum);
    const auto name{QStringLiteral("ToneFerry narrow window playback with a long local title ").repeated(2) +
                    QStringLiteral("01.flac")};
    const auto file{profile.filePath(name)};
    REQUIRE(QFile::copy(QStringLiteral(TONE_FERRY_SEEK_FIXTURES "/keyboard_seek.flac"), file));
    REQUIRE(select_file(*open, file));
    REQUIRE(wait_for([&] { return hero->text() == name && action->isVisible(); }));
    window->activateWindow();
    REQUIRE(wait_for([&] { return window->isActiveWindow() && action->isEnabled(); }));
    CHECK_FALSE(primary->isVisible());
    tabBetweenActions(false);
    CHECK(action->property("toneferryAccent").toBool());
    for (const int percent : {100, 200})
    {
        if (percent == 200)
        {
            scale->setFocus();
            QTest::keyClick(scale, Qt::Key_End);
            REQUIRE(wait_for([&] { return session.font_scale() == 200 && scale->isEnabled(); }));
        }
        for (const auto& [width, phase] : {
                 std::pair{960,  "initial"},
                 std::pair{1280, "wide"   },
                 std::pair{960,  "return" }
        })
        {
            CAPTURE(percent, width, phase);
            window->resize(width, 600);
            QApplication::processEvents();
            if (const auto path{qEnvironmentVariable("TONEFERRY_TEST_BREAKPOINT_CAPTURE")}; !path.isEmpty())
                REQUIRE(window->grab().save(QStringLiteral("%1-home-title-%2-%3-%4-%5.png")
                                                .arg(path)
                                                .arg(static_cast<int>(theme))
                                                .arg(percent)
                                                .arg(width)
                                                .arg(QString::fromLatin1(phase))));
            REQUIRE(wait_for([&] {
                return hero->height() >= hero->fontMetrics().height() &&
                       action->height() >= action->minimumSizeHint().height();
            }));
            CHECK_FALSE(hero->wordWrap());
            CHECK(hero->isTextElided());
            CHECK(hero->text() == name);
            auto* accessible{QAccessible::queryAccessibleInterface(hero)};
            REQUIRE(accessible);
            CHECK(accessible->text(QAccessible::Name) == name);
            action->setFocus(Qt::TabFocusReason);
            REQUIRE(wait_for(
                [&] { return action->hasFocus() && action->visibleRegion().boundingRect() == action->rect(); }));
        }
    }
    REQUIRE(shell.shutdown());
}

TEST_CASE("UI-14 route indicator follows activation and retargets in flight", "[desktop-fullscreen-controls]")
{
    using Mode = fluent::MotionPolicy::Mode;
    auto&     policy{fluent::MotionPolicy::instance()};
    const int width{GENERATE(960, 1280)};
    using Theme = domain::AppearanceTheme;
    const auto theme{GENERATE(Theme::Light, Theme::Dark, Theme::HighContrast)};
    CAPTURE(width, theme);
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const fixture::FixtureKey key{1};
    const bool                measurePlayback{qEnvironmentVariableIsSet("TONEFERRY_TEST_ROUTE_PLAYBACK")};
    if (measurePlayback)
    {
        /* en: Fail closed before opening audio if the isolated PipeWire endpoint is absent.
           zh_CN: 打开音频前检查隔离的 PipeWire 端点，缺失时停止测试。 */
        const std::filesystem::path socket{qgetenv("TONEFERRY_TEST_PIPEWIRE_SOCKET").toStdString()};
        REQUIRE(socket.is_absolute());
        REQUIRE(std::filesystem::is_socket(socket));
        REQUIRE(socket == std::filesystem::path{qgetenv("PIPEWIRE_RUNTIME_DIR").toStdString()} /
                              qgetenv("PIPEWIRE_REMOTE").toStdString());
        REQUIRE(!qEnvironmentVariableIsEmpty("TONEFERRY_TEST_ROUTE_TIMING"));
        REQUIRE(QPlatformMediaIntegration::audioBackendName() == QLatin1StringView{"PipeWire"});
    }
    std::unique_ptr<audio::IAudioOutput> output{std::make_unique<RecordingOutput>()};
    if (measurePlayback)
        output = arch::make_qt_audio_output();
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       profile.path().toStdString()};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    window->resize(width, 600);
    window->activateWindow();
    REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
    auto* menu{window->findChild<QMenu*>("themeMenu")};
    REQUIRE(menu);
    menu->actions().at(static_cast<int>(theme))->trigger();
    REQUIRE(wait_for([&] { return session.appearance() && session.appearance()->theme_ == theme; }));
    auto* nav{window->findChild<QFrame*>("workspaceNavigation")};
    auto* pages{window->findChild<QTabWidget*>("localRoutes")};
    REQUIRE((nav && pages));
    const auto links{nav->findChildren<QPushButton*>()};
    REQUIRE(links.size() == 5);
    auto* home{links.at(0)};
    auto* queue{links.at(1)};
    auto* settings{links.at(3)};
    auto* marker{nav->findChild<QWidget*>("routeSelectionIndicator")};
    auto* motion{nav->findChild<QAbstractAnimation*>("routeSelectionMotion")};
    REQUIRE((marker && motion));
    const auto y{[&] { return marker->geometry().center().y(); }};
    const auto aligned{[&](QPushButton* link) {
        return link->isChecked() && marker->isVisible() && std::abs(y() - link->geometry().center().y()) <= 1 &&
               std::ranges::count_if(links, [](auto* button) { return button->isChecked(); }) == 1;
    }};
    const auto capture{[&](const QString& name) {
        if (const auto path{qEnvironmentVariable("TONEFERRY_TEST_MOTION_CAPTURE")}; !path.isEmpty())
            REQUIRE(nav->grab().save(
                QStringLiteral("%1-%2-%3-%4.png").arg(path).arg(width).arg(static_cast<int>(theme)).arg(name)));
    }};
    REQUIRE(policy.mode() == Mode::Full);
    REQUIRE(wait_for([&] { return aligned(home); }));
    if (const auto prefix{qEnvironmentVariable("TONEFERRY_TEST_ROUTE_TIMING")}; !prefix.isEmpty())
    {
        REQUIRE(window->width() == width);

        /* en: Observe natural indicator paints separately from the manually stepped checks below.
           Buffer timestamps until completion so file I/O cannot stall the animation. Paint delivery
           measures the widget event loop, not compositor presentation.
           zh_CN: 单独观察自然时钟下的指示条绘制，与下方手动推进分开。结束后再写时间戳，避免文件
           操作阻塞动画。绘制事件只反映控件事件循环，不代表合成器呈现。 */
        struct PaintTrace final : QObject
        {
            QElapsedTimer             timer_;
            QList<QPair<qint64, int>> samples_;
            qint64                    finishedNs_{};

            bool eventFilter(QObject* object, QEvent* event) override
            {
                if (event->type() == QEvent::Paint)
                    samples_.append({timer_.nsecsElapsed(), static_cast<QWidget*>(object)->geometry().center().y()});
                return false;
            }
        } trace;

        const auto& state{playback.state().snapshot_};
        const auto* progress{window->findChild<QSlider*>("playbackProgress")};
        if (measurePlayback)
        {
            auto* sample{window->findChild<QAction*>("temporarySample")};
            REQUIRE((sample && sample->isEnabled() && progress && progress->isVisible()));
            sample->trigger();
            REQUIRE(
                wait_for([&] { return state.state_ == arch::LocalPlaybackState::Playing && progress->value() > 0; }));
            REQUIRE(state.queue_.playbackItem_);
            REQUIRE(progress->value() == static_cast<int>(state.positionMs_));
            REQUIRE(aligned(home));
        }
        const auto item{state.queue_.playbackItem_};
        const auto before{state.positionMs_};
        trace.samples_.reserve(32);
        QObject::connect(
            motion, &QAbstractAnimation::finished, &trace, [&] { trace.finishedNs_ = trace.timer_.nsecsElapsed(); },
            Qt::SingleShotConnection);
        marker->installEventFilter(&trace);
        trace.timer_.start();
        trace.samples_.append({0, y()});
        QTest::mouseClick(queue, Qt::LeftButton);
        REQUIRE(wait_for([&] { return aligned(queue) && motion->state() == QAbstractAnimation::Stopped; }));
        REQUIRE(wait_for([&] { return trace.samples_.back().second == y(); }));
        marker->removeEventFilter(&trace);
        REQUIRE(trace.finishedNs_ > 0);
        if (measurePlayback)
        {
            CAPTURE(before, state.positionMs_, progress->value());
            REQUIRE(state.state_ == arch::LocalPlaybackState::Playing);
            REQUIRE(state.queue_.playbackItem_ == item);
            REQUIRE(state.positionMs_ > before);
            REQUIRE(progress->isVisible());
            REQUIRE(progress->value() == static_cast<int>(state.positionMs_));
            std::println(
                "route width={} theme={} before_ms={} after_ms={} slider_ms={} finished_ns={} start_mono_ms={}", width,
                static_cast<int>(theme), before, state.positionMs_, progress->value(), trace.finishedNs_,
                trace.timer_.msecsSinceReference());
            std::fflush(stdout);
        }
        QFile file{QStringLiteral("%1-%2-%3.csv").arg(prefix).arg(width).arg(static_cast<int>(theme))};
        REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QByteArray rows{"elapsed_ns,center_y,finished_ns\n"};
        for (const auto& [elapsed, center] : trace.samples_)
            rows += QByteArray::number(elapsed) + ',' + QByteArray::number(center) + ',' +
                    QByteArray::number(trace.finishedNs_) + '\n';
        REQUIRE(file.write(rows) == rows.size());
        REQUIRE(file.flush());
        home->click();
        REQUIRE(wait_for([&] { return aligned(home) && motion->state() == QAbstractAnimation::Stopped; }));
    }
    CHECK(marker->testAttribute(Qt::WA_TransparentForMouseEvents));
    home->setFocus();
    QTest::keyClick(home, Qt::Key_Tab);
    REQUIRE(queue->hasFocus());
    CHECK(aligned(home));
    capture("home");
    QTest::mousePress(queue, Qt::LeftButton);
    QTest::mouseRelease(queue, Qt::LeftButton, Qt::NoModifier, QPoint{-2, -2});
    CHECK(aligned(home));
    CHECK(motion->state() == QAbstractAnimation::Stopped);
    QTest::keyClick(queue, Qt::Key_Return);
    REQUIRE(pages->currentIndex() == 1);
    REQUIRE(queue->isChecked());
    REQUIRE(motion->state() == QAbstractAnimation::Running);
    REQUIRE(motion->duration() == 150);
    /* en: Drive the animation clock directly so a slow runner cannot miss the intermediate frame.
     * zh_CN: 直接推进动画时钟，避免运行环境较慢时错过中间帧。 */
    motion->setCurrentTime(45);
    const int midway{y()};
    CHECK(midway > home->geometry().center().y());
    CHECK(midway < queue->geometry().center().y());
    const auto fills{nav->findChildren<QFrame*>("routeSelectionFill")};
    REQUIRE(fills.size() == 1);
    auto* fill{fills.front()};
    REQUIRE(fill->isVisible());
    CHECK(fill->geometry().center().y() == midway);
    const auto midRow{fill->geometry()};
    const auto checkOpaquePage{[&] {
        CHECK_FALSE(pages->graphicsEffect());
        const auto image{window->grab().toImage()};
        CHECK(image.pixelColor(pages->mapTo(window, QPoint{8, 8}) * image.devicePixelRatio()).alpha() == 255);
    }};
    checkOpaquePage();
    capture("mid");
    QTest::mouseClick(settings, Qt::LeftButton);
    REQUIRE(settings->isChecked());
    CHECK(y() == midway);
    CHECK(fill->geometry() == midRow);
    REQUIRE(motion->state() == QAbstractAnimation::Running);
    motion->setCurrentTime(motion->duration());
    CHECK(aligned(settings));
    checkOpaquePage();
    CHECK(fill->geometry() == settings->geometry());
    capture("settings");
    if (const auto path{qEnvironmentVariable("TONEFERRY_TEST_MOTION_CAPTURE")}; !path.isEmpty())
        REQUIRE(window->grab().save(
            QStringLiteral("%1-%2-%3-routes.png").arg(path).arg(width).arg(static_cast<int>(theme))));
    if (theme == Theme::HighContrast)
    {
        /* en: Isolate the cyan glyph from the marker and the expanded label on the black rail.
           zh_CN: 在黑色侧栏上排除竖线和展开文字，只测量青色图标。 */
        const auto image{nav->grab(settings->geometry()).toImage()};
        const auto scale{image.devicePixelRatio()};
        QRect      ink;
        for (int y{}; y < image.height(); ++y)
            for (int x{qRound(7 * scale)}; x < qRound(34 * scale); ++x)
                if (image.pixelColor(x, y).green() - image.pixelColor(x, y).red() > 100)
                    ink |= QRect{x, y, 1, 1};
        REQUIRE(!ink.isEmpty());
        if (width < 1200)
            CHECK(std::abs(ink.center().x() - image.rect().center().x()) <= scale);
        else
            CHECK(ink.left() >= 14 * scale);
    }
    auto* diagnostics{pages->currentWidget()->findChild<QPushButton*>("diagnosticsCategory")};
    REQUIRE(diagnostics);
    auto* categories{diagnostics->parentWidget()};
    auto* categoryMarker{categories->findChild<QFrame*>("routeSelectionIndicator")};
    auto* categoryMotion{categories->findChild<QAbstractAnimation*>("routeSelectionMotion")};
    REQUIRE((categoryMarker && categoryMotion));
    const auto rows{categories->findChildren<QPushButton*>(QString{}, Qt::FindDirectChildrenOnly)};
    REQUIRE(rows.size() == 4);
    const auto startY{categoryMarker->y()};
    QTest::keyClick(diagnostics, Qt::Key_Return);
    REQUIRE(diagnostics->isChecked());
    REQUIRE(categoryMotion->state() == QAbstractAnimation::Running);
    CHECK(categoryMotion->duration() == motion->duration());
    categoryMotion->setCurrentTime(45);
    const auto midY{categoryMarker->y()};
    CHECK(midY > startY);
    CHECK(midY < diagnostics->y());
    const auto layers{categories->findChildren<QFrame*>("routeSelectionFill")};
    REQUIRE(layers.size() == 1);
    auto* categoryFill{layers.front()};
    REQUIRE(categoryFill->isVisible());
    const auto midCategory{categoryFill->geometry()};
    CHECK(midCategory.center().y() == categoryMarker->geometry().center().y());
    if (const auto path{qEnvironmentVariable("TONEFERRY_TEST_MOTION_CAPTURE")}; !path.isEmpty())
        REQUIRE(categories->grab().save(
            QStringLiteral("%1-%2-%3-category-mid.png").arg(path).arg(width).arg(static_cast<int>(theme))));
    rows.at(1)->click();
    CHECK(categoryMarker->y() == midY);
    CHECK(categoryFill->geometry() == midCategory);
    policy.setMode(Mode::Disabled);
    CHECK(categoryMotion->state() == QAbstractAnimation::Stopped);
    CHECK(categoryMarker->geometry().center().y() == rows.at(1)->geometry().center().y());
    CHECK(categoryFill->geometry() == rows.at(1)->geometry());
    rows.front()->click();
    CHECK(categoryMarker->y() == startY);
    CHECK(aligned(settings));
    policy.setMode(Mode::Full);
    settings->click();
    CHECK(motion->state() == QAbstractAnimation::Stopped);
    home->setFocus();
    QTest::keyClick(home, Qt::Key_Space);
    REQUIRE(home->isChecked());
    REQUIRE(motion->state() == QAbstractAnimation::Running);
    checkOpaquePage();
    policy.setMode(Mode::Disabled);
    CHECK(motion->state() == QAbstractAnimation::Stopped);
    CHECK(aligned(home));
    queue->click();
    CHECK(aligned(queue));
    CHECK(motion->state() == QAbstractAnimation::Stopped);
    policy.setMode(Mode::Full);
    QTest::keyClick(window, Qt::Key_Comma, Qt::ControlModifier);
    REQUIRE(settings->isChecked());
    window->resize(width == 960 ? 1280 : 960, 600);
    QApplication::processEvents();
    CHECK(aligned(settings));
    CHECK(motion->state() == QAbstractAnimation::Stopped);
    home->click();
    auto* scale{window->findChild<QComboBox*>("settingsFontScale")};
    REQUIRE(scale);
    scale->setFocus();
    QTest::keyClick(scale, Qt::Key_End);
    /* en: Font persistence may finish before the expanded rail receives its new size hint.
       zh_CN: 字号保存完成时，展开侧栏可能尚未按新的尺寸提示完成重排。 */
    REQUIRE(wait_for([&] {
        const auto* source{links.back()};
        return session.font_scale() == 200 && scale->isEnabled() && aligned(home) &&
               (source->text().isEmpty() || source->width() >= source->minimumSizeHint().width());
    }));
    CHECK(motion->state() == QAbstractAnimation::Stopped);
    capture("large");

    QTest::mouseClick(queue, Qt::LeftButton);
    REQUIRE(wait_for([&] { return aligned(queue) && motion->state() == QAbstractAnimation::Stopped; }));
    checkOpaquePage();

    /* en: A synchronous policy change during painting must win over the interrupted frame.
       zh_CN: 绘制期间同步改变动效策略时，旧帧不得覆盖中断后的终态。 */
    auto* clock{qobject_cast<QVariantAnimation*>(motion)};
    REQUIRE(clock);
    home->click();
    QObject::connect(
        clock, &QVariantAnimation::valueChanged, window, [&policy] { policy.setMode(Mode::Disabled); },
        Qt::SingleShotConnection);
    motion->setCurrentTime(45);
    CHECK(fill->geometry() == home->geometry());
    CHECK(policy.mode() == Mode::Disabled);
    CHECK(motion->state() == QAbstractAnimation::Stopped);
    CHECK(aligned(home));
    checkOpaquePage();
    policy.setMode(Mode::Full);
    REQUIRE(shell.shutdown());
}

TEST_CASE("UI-14 keeps navigation and inline volume usable across desktop breakpoints", "[desktop-fullscreen-controls]")
{
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const auto directory{std::filesystem::path{profile.path().toStdString()}};
    const auto lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const fixture::FixtureKey  key{1};
    auto                       output{std::make_unique<RecordingOutput>()};
    auto&                      device{*output};
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    window->activateWindow();
    REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
    auto* frame{window->findChild<QFrame*>(QStringLiteral("playbackControls"))};
    auto* nav{window->findChild<QFrame*>(QStringLiteral("workspaceNavigation"))};
    auto* volume{window->findChild<QSlider*>(QStringLiteral("playbackVolume"))};
    auto* scale{window->findChild<QComboBox*>(QStringLiteral("settingsFontScale"))};
    auto* expand{window->findChild<QPushButton*>(QStringLiteral("openFullscreenPlayback"))};
    auto* back{window->findChild<QPushButton*>(QStringLiteral("closeFullscreenPlayback"))};
    auto* volumeIcon{frame ? frame->findChild<QPushButton*>(QStringLiteral("playbackMuted")) : nullptr};
    REQUIRE((frame && nav && volume && volumeIcon && scale && expand && back));
    CHECK_FALSE(volumeIcon->icon().isNull());
    for (const auto* id : {"previousPlayback", "pausePlayback", "nextPlayback", "playbackRepeat", "playbackShuffle",
                           "openOutputSettings", "openFullscreenPlayback", "openPlaybackQueue", "stopPlayback"})
    {
        CAPTURE(id);
        auto* control{frame->findChild<QPushButton*>(QString::fromLatin1(id))};
        REQUIRE(control);
        CHECK_FALSE(control->icon().isNull());
        CHECK_FALSE(control->toolTip().isEmpty());
        auto* hint{control->findChild<fluent::status_info::ToolTip*>(Qt::FindDirectChildrenOnly)};
        REQUIRE(hint);
        CHECK(hint->text() == control->toolTip());
    }
    const auto links{nav->findChildren<QPushButton*>()};
    REQUIRE(links.size() == 5);
    CHECK(window->minimumSize() == QSize(960, 600));
    window->resize(800, 480);
    REQUIRE(window->size() == QSize(960, 600));
    for (const int percent : {100, 200})
    {
        if (percent == 200)
        {
            scale->setFocus();
            QTest::keyClick(scale, Qt::Key_End);
            REQUIRE(wait_for([&] { return session.font_scale() == 200 && scale->isEnabled(); }));
            auto* stop{frame->findChild<QPushButton*>(QStringLiteral("stopPlayback"))};
            REQUIRE(stop);
            REQUIRE(wait_for([&] {
                return expand->height() >= expand->minimumSizeHint().height() &&
                       stop->width() >= stop->minimumSizeHint().width();
            }));
        }
        volume->setFocus();
        /* en: Keep the minimum-height sweep and compare both sides of each breakpoint at design height.
           zh_CN: 保留最小高度覆盖，同时在对稿高度验证各断点两侧。 */
        for (const QSize size : {
                 QSize{1440, 900},
                 QSize{1280, 800},
                 QSize{1200, 800},
                 QSize{1199, 800},
                 QSize{1100, 800},
                 QSize{1099, 800},
                 QSize{1024, 800},
                 QSize{1023, 800},
                 QSize{1280, 600},
                 QSize{1200, 600},
                 QSize{1199, 600},
                 QSize{1100, 600},
                 QSize{1099, 600},
                 QSize{1024, 600},
                 QSize{1023, 600},
                 QSize{960,  600},
                 QSize{1280, 600}
        })
        {
            const auto width{size.width()};
            CAPTURE(percent, width, size.height());
            window->resize(size);
            QApplication::processEvents();
            if (size == QSize{960, 600})
            {
                auto* home{window->findChild<QWidget*>("homeContent")};
                REQUIRE(home);
                auto* scroll{qobject_cast<QScrollArea*>(home->parentWidget()->parentWidget())};
                REQUIRE(scroll);
                scroll->verticalScrollBar()->setValue(0);
                QApplication::processEvents();
                for (const auto* name : {"openLocalFile"})
                {
                    auto* action{home->findChild<QPushButton*>(name)};
                    REQUIRE(action);
                    CHECK(action->visibleRegion().boundingRect() == action->rect());
                }
            }
            if (const auto path{qEnvironmentVariable("TONEFERRY_TEST_BREAKPOINT_CAPTURE")}; !path.isEmpty())
            {
                const auto suffix{size.height() == 600 ? QString{} : QStringLiteral("x%1").arg(size.height())};
                REQUIRE(window->grab().save(
                    QStringLiteral("%1-%2-%3%4.png").arg(path).arg(percent).arg(width).arg(suffix)));
            }
            REQUIRE(window->size() == size);
            CHECK((nav->width() == 64) == (width < 1200));
            for (auto* link : links)
            {
                CHECK(link->isVisible());
                CHECK_FALSE(link->accessibleName().isEmpty());
                CHECK_FALSE(link->icon().isNull());
                CHECK(link->toolTip() == link->accessibleName());
                CHECK(link->text() == (width < 1200 ? QString{} : link->accessibleName()));
                CHECK(nav->rect().contains(link->geometry()));
            }
            CHECK(volume->hasFocus());
            CHECK(frame->isAncestorOf(volume));
            CHECK(volumeIcon->isVisible());
            CHECK(volume->visibleRegion().boundingRect() == volume->rect());
            CHECK(volume->width() >= volume->minimumSizeHint().width());
            for (auto* control : frame->findChildren<QWidget*>())
            {
                if (!control->isVisible() ||
                    (!qobject_cast<QAbstractButton*>(control) && !qobject_cast<QComboBox*>(control)))
                    continue;
                CAPTURE(control->objectName().toStdString());
                CHECK(control->visibleRegion().boundingRect() == control->rect());
                CHECK(control->width() >= control->minimumSizeHint().width());
                CHECK(control->height() >= control->minimumSizeHint().height());
            }
            if (width == 960)
            {
                expand->click();
                QApplication::processEvents();
                CHECK_FALSE(nav->isVisible());
                CHECK(volume->visibleRegion().boundingRect() == volume->rect());
                back->click();
                volume->setFocus();
            }
        }
    }
    CHECK(device.starts_ == 0);
    device.manualDrain_ = true;
    auto* open{window->findChild<QPushButton*>(QStringLiteral("openLocalFile"))};
    auto* pause{frame->findChild<QPushButton*>(QStringLiteral("pausePlayback"))};
    auto* title{frame->findChild<QLabel*>(QStringLiteral("playbackTitle"))};
    auto* library{window->findChild<QPushButton*>(QStringLiteral("openLocalLibrary"))};
    auto* recent{window->findChild<fluent::collections::ListView*>(QStringLiteral("localRecentPlays"))};
    auto* add{window->findChild<QPushButton*>(QStringLiteral("addLocalFavorite"))};
    auto* clear{window->findChild<QPushButton*>(QStringLiteral("clearPlayHistory"))};
    REQUIRE((open && pause && title && library && recent && add && clear));
    const bool unbroken{GENERATE(false, true)};
    const auto name{unbroken ? QString(180, QChar{'W'}) + QStringLiteral(".flac")
                             : QStringLiteral("Moonlight Sonata - Beethoven - Piano Sonata No. 14 in C-Sharp Minor, "
                                              "Op. 27 No. 2 - First Movement.flac")};
    const auto file{profile.filePath(name)};
    REQUIRE(QFile::copy(QStringLiteral(TONE_FERRY_SAMPLE), file));
    REQUIRE(select_file(*open, file));
    REQUIRE(wait_for([&] { return playback.state().snapshot_.state_ == arch::LocalPlaybackState::Playing; }));
    if (unbroken)
    {
        auto* entry{frame->findChild<QPushButton*>(QStringLiteral("openFullscreenFromTitle"))};
        REQUIRE(entry);
        CHECK(entry->accessibleName().contains(name));
        CHECK(entry->toolTip().contains(name));
        CHECK(title->text().endsWith(QChar{0x2026}));
        CHECK(title->fontMetrics().horizontalAdvance(title->text()) <= title->width());
    }
    else
    {
        pause->click();
        REQUIRE(wait_for([&] { return playback.state().snapshot_.state_ == arch::LocalPlaybackState::Paused; }));
        for (const int width : {960, 1280, 960})
        {
            CAPTURE(width);
            window->resize(width, 600);
            QApplication::processEvents();
            if (const auto path{qEnvironmentVariable("TONEFERRY_TEST_BREAKPOINT_CAPTURE")}; !path.isEmpty())
                REQUIRE(window->grab().save(QStringLiteral("%1-title-%2.png").arg(path).arg(width)));
            CHECK(title->text() == name);
            CHECK(title->height() >= title->heightForWidth(title->width()));
        }
        auto* heart{frame->findChild<QPushButton*>(QStringLiteral("favoritePlayback"))};
        REQUIRE(heart);
        REQUIRE(wait_for([&] { return heart->isEnabled() && !heart->isChecked(); }));
        heart->click();
        REQUIRE(wait_for([&] { return heart->isEnabled() && heart->isChecked(); }));
        CHECK(heart->accessibleName() == QStringLiteral("Remove current track from favorites"));
        heart->click();
        REQUIRE(wait_for([&] { return heart->isEnabled() && !heart->isChecked(); }));
        CHECK(playback.state().snapshot_.state_ == arch::LocalPlaybackState::Paused);
        library->click();
        REQUIRE(wait_for([&] { return recent->model()->rowCount() == 1 && add->isEnabled() && clear->isEnabled(); }));
        QApplication::processEvents();
        CHECK(recent->viewport()->height() >= recent->sizeHintForRow(0));
        for (auto* action : {add, clear})
            CHECK(action->height() >= action->minimumSizeHint().height());
        window->activateWindow();
        add->setFocus();
        REQUIRE(wait_for([&] { return add->hasFocus(); }));
        for (int step{}; step < 5 && !clear->hasFocus(); ++step)
            QTest::keyClick(window->focusWidget(), Qt::Key_Tab);
        REQUIRE(clear->hasFocus());
        CHECK(clear->visibleRegion().boundingRect() == clear->rect());
        if (const auto path{qEnvironmentVariable("TONEFERRY_TEST_BREAKPOINT_CAPTURE")}; !path.isEmpty())
            REQUIRE(window->grab().save(path + QStringLiteral("-favorites.png")));
        CHECK(device.starts_ == 1);
    }
    REQUIRE(shell.shutdown());
}

TEST_CASE("UI-18 preserves inline volume and mute across fullscreen transitions", "[desktop-fullscreen-controls]")
{
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const auto directory{std::filesystem::path{profile.path().toStdString()}};
    const auto lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    window->activateWindow();
    REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
    auto* open{window->findChild<QPushButton*>(QStringLiteral("openLocalFile"))};
    auto* frame{window->findChild<QFrame*>(QStringLiteral("playbackControls"))};
    auto* volume{window->findChild<QSlider*>(QStringLiteral("playbackVolume"))};
    auto* mute{window->findChild<QPushButton*>(QStringLiteral("playbackMuted"))};
    auto* expand{window->findChild<QPushButton*>(QStringLiteral("openFullscreenPlayback"))};
    auto* back{window->findChild<QPushButton*>(QStringLiteral("closeFullscreenPlayback"))};
    REQUIRE((open && frame && volume && mute && expand && back));
    window->resize(960, 600);
    REQUIRE(select_file(*open, QStringLiteral(TONE_FERRY_SEEK_FIXTURES "/keyboard_seek.flac")));
    const auto& state{playback.state().snapshot_};
    REQUIRE(wait_for([&] { return state.state_ == arch::LocalPlaybackState::Playing && volume->isEnabled(); }));
    const auto item{state.queue_.playbackItem_};
    REQUIRE(item);
    REQUIRE(volume->value() == 100);
    REQUIRE(wait_for([&] { return device.frames_ >= 9600; }));
    const auto drag{[&](int from, int to) {
        REQUIRE(frame->isAncestorOf(volume));
        REQUIRE(volume->visibleRegion().boundingRect() == volume->rect());
        REQUIRE(mute->visibleRegion().boundingRect() == mute->rect());
        const auto committed{state.options_.volume_};
        const auto y{volume->height() / 2};
        QTest::mousePress(volume, Qt::LeftButton, Qt::NoModifier, {from, y});
        REQUIRE(volume->isSliderDown());
        QTest::mouseMove(volume, {to, y});
        const int preview{volume->sliderPosition()};
        REQUIRE(preview != volume->value());
        /* en: Deliver a real snapshot mid-drag. It must neither overwrite the preview nor commit it.
           zh_CN: 拖动期间交付一次真实快照，不能覆盖预览或提前提交音量。 */
        const auto position{state.positionMs_};
        device.consume_ = 4800;
        REQUIRE(wait_for([&] { return state.positionMs_ > position; }));
        auto* bubble{volume->findChild<fluent::status_info::ToolTip*>("volumePreview")};
        REQUIRE(bubble);
        CHECK(bubble->isVisible());
        CHECK(bubble->text() == QString::number(preview) + "%");
        CHECK(volume->sliderPosition() == preview);
        CHECK(state.options_.volume_ == committed);
        CHECK(device.gain_ == committed);
        CHECK_FALSE(state.queue_.pending_);
        QTest::mouseRelease(volume, Qt::LeftButton, Qt::NoModifier, {to, y});
        CHECK_FALSE(bubble->isVisible());
        const auto expected{static_cast<float>(preview) / 100.0F};
        REQUIRE(wait_for([&] {
            return volume->isEnabled() && volume->value() == preview && state.options_.volume_ == expected &&
                   device.gain_ == expected;
        }));
        CHECK_FALSE(mute->isChecked());
        CHECK_FALSE(state.options_.muted_);
    }};
    drag(volume->width() - 3, 0);
    REQUIRE(volume->value() == 0);
    expand->click();
    REQUIRE(wait_for([&] { return back->isVisible() && volume->isVisible(); }));
    drag(2, volume->width() / 2);
    const auto level{volume->value()};
    REQUIRE(level > 0);
    REQUIRE(level < 100);
    mute->click();
    REQUIRE(
        wait_for([&] { return mute->isEnabled() && mute->isChecked() && state.options_.muted_ && device.gain_ == 0; }));
    CHECK(state.options_.volume_ == static_cast<float>(level) / 100.0F);
    back->click();
    REQUIRE(expand->isVisible());
    CHECK(volume->value() == level);
    CHECK(mute->isChecked());
    mute->click();
    REQUIRE(wait_for([&] { return !state.options_.muted_ && device.gain_ == static_cast<float>(level) / 100.0F; }));
    CHECK(volume->value() == level);
    CHECK(state.queue_.playbackItem_ == item);
    CHECK(state.state_ == arch::LocalPlaybackState::Playing);
    CHECK(device.starts_ == 1);
    REQUIRE(shell.shutdown());
}

TEST_CASE("UI-12 routes playback shortcuts without overriding editors or duplicating seeks",
          "[desktop-fullscreen-controls]")
{
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const auto directory{std::filesystem::path{profile.path().toStdString()}};
    const auto lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    window->activateWindow();
    REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
    auto* open{window->findChild<QPushButton*>(QStringLiteral("openLocalFile"))};
    auto* pause{window->findChild<QPushButton*>(QStringLiteral("pausePlayback"))};
    auto* progress{window->findChild<QSlider*>(QStringLiteral("playbackProgress"))};
    auto* volume{window->findChild<QSlider*>(QStringLiteral("playbackVolume"))};
    auto* stage{window->findChild<QWidget*>(QStringLiteral("fullscreenPlayback"))};
    auto* expand{window->findChild<QPushButton*>(QStringLiteral("openFullscreenPlayback"))};
    auto* back{window->findChild<QPushButton*>(QStringLiteral("closeFullscreenPlayback"))};
    REQUIRE((open && pause && progress && volume && stage && expand && back));
    /* en: 40 s of mono 8 kHz, 16-bit silence distinguishes 5 s and 30 s jumps without hitting EOF.
       zh_CN: 40 秒单声道 8 kHz、16 位静音夹具可区分 5 秒与 30 秒定位，不会直接到达曲尾。 */
    REQUIRE(select_file(*open, QStringLiteral(TONE_FERRY_SEEK_FIXTURES "/keyboard_seek.flac")));
    window->activateWindow();
    REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
    const auto& state{playback.state().snapshot_};
    REQUIRE(wait_for([&] { return state.state_ == arch::LocalPlaybackState::Playing && progress->isEnabled(); }));
    REQUIRE(progress->maximum() == 40000);
    pause->click();
    REQUIRE(wait_for([&] { return state.state_ == arch::LocalPlaybackState::Paused && progress->isEnabled(); }));
    const auto pausedWrites{device.writes_.load()};
    const auto first{state.queue_.playbackItem_};
    REQUIRE(first);
    REQUIRE(session.queue_file(TONE_FERRY_SAMPLE, "Second", tone_ferry::core::application::QueueInsertion::Append));
    REQUIRE(wait_for([&] { return state.queue_.canNext_ && !state.queue_.pending_; }));
    REQUIRE(session.queue().size() == 2);
    const auto second{session.queue().back().id_};
    QLineEdit  editor{window};
    editor.setText(QStringLiteral("one two"));
    editor.setCursorPosition(0);
    editor.show();
    editor.setFocus();
    REQUIRE(editor.hasFocus());
    QTest::keyClick(&editor, Qt::Key_Right, Qt::ControlModifier);
    CHECK(editor.cursorPosition() == 4);
    QTest::keyClick(&editor, Qt::Key_Down, Qt::ControlModifier);
    CHECK(volume->isEnabled());
    CHECK(state.queue_.playbackItem_ == first);
    editor.hide();
    expand->setFocus();
    QTest::keyClick(expand, Qt::Key_Down, Qt::ControlModifier);
    REQUIRE(wait_for([&] { return volume->isEnabled() && volume->value() == 95; }));
    QTest::keyClick(expand, Qt::Key_M, Qt::ControlModifier);
    REQUIRE(wait_for([&] { return volume->isEnabled() && state.options_.muted_; }));
    expand->click();
    REQUIRE(back->hasFocus());
    QTest::keyClick(back, Qt::Key_M, Qt::ControlModifier);
    REQUIRE(wait_for([&] { return volume->isEnabled() && !state.options_.muted_; }));
    CHECK(volume->value() == 95);
    volume->setFocus();
    QTest::keyClick(volume, Qt::Key_Up, Qt::ControlModifier);
    REQUIRE(wait_for([&] { return volume->isEnabled() && volume->value() == 100; }));
    back->setFocus();
    QTest::keyClick(back, Qt::Key_Right);
    CHECK(progress->value() == 0);
    auto* queue{window->findChild<QPushButton*>(QStringLiteral("openPlaybackQueue"))};
    auto* rows{window->findChild<fluent::collections::ListView*>("fullscreenQueueList")};
    REQUIRE((queue && rows));
    queue->click();
    REQUIRE(rows->hasFocus());
    CHECK_FALSE(rows->testAttribute(Qt::WA_InputMethodEnabled));
    QTest::keyClick(rows, Qt::Key_Right);
    CHECK(progress->value() == 0);
    QTest::keyClick(rows, Qt::Key_Escape);
    REQUIRE(queue->hasFocus());
    volume->setFocus();
    const auto gain{volume->value()};
    QTest::keyClick(volume, Qt::Key_Left);
    REQUIRE(wait_for([&] { return volume->isEnabled() && volume->value() == gain - volume->singleStep(); }));
    CHECK(state.positionMs_ == 0);
    CHECK(device.starts_ == 1);
    const auto seek{[&](QWidget* target, Qt::Key key, Qt::KeyboardModifiers modifiers, int expected) {
        target->setFocus();
        REQUIRE(target->hasFocus());
        QTest::keyClick(target, key, modifiers);
        REQUIRE(wait_for([&] {
            return progress->isEnabled() && progress->value() == expected &&
                   state.state_ == arch::LocalPlaybackState::Paused &&
                   state.positionMs_ == static_cast<std::uint32_t>(expected);
        }));
    }};
    back->setFocus();
    QTest::keyClick(back, Qt::Key_Backtab);
    REQUIRE(stage->hasFocus());
    /* en: Diverge the display from the paused clock without submitting a slider seek.
       zh_CN: 仅改变显示值使其偏离暂停时钟，不提交滑块定位。 */
    {
        const QSignalBlocker blocker{progress};
        progress->setValue(1200);
    }
    seek(stage, Qt::Key_Right, Qt::NoModifier, 5000);
    seek(progress, Qt::Key_Right, Qt::ShiftModifier, 35000);
    seek(stage, Qt::Key_Left, Qt::ShiftModifier, 5000);
    seek(progress, Qt::Key_Left, Qt::NoModifier, 0);
    seek(stage, Qt::Key_Right, Qt::ShiftModifier, 30000);
    seek(stage, Qt::Key_Left, Qt::NoModifier, 25000);
    seek(stage, Qt::Key_Left, Qt::ShiftModifier, 0);
    progress->setFocus();
    QTest::keyClick(progress, Qt::Key_Right, Qt::ControlModifier);
    REQUIRE(wait_for([&] { return state.queue_.playbackItem_ == second && !state.queue_.pending_; }));
    CHECK(state.positionMs_ == 0);
    back->click();
    queue->click();
    auto* workspaceRows{window->findChild<fluent::collections::ListView*>("localPlaybackQueue")};
    REQUIRE((workspaceRows && workspaceRows->hasFocus()));
    CHECK_FALSE(workspaceRows->currentIndex().flags().testFlag(Qt::ItemIsEditable));
    CHECK_FALSE(workspaceRows->testAttribute(Qt::WA_InputMethodEnabled));
    QTest::keyClick(workspaceRows, Qt::Key_Left, Qt::ControlModifier);
    REQUIRE(wait_for([&] { return state.queue_.playbackItem_ == first && !state.queue_.pending_; }));
    CHECK(state.state_ == arch::LocalPlaybackState::Paused);
    expand->click();
    CHECK(device.writes_ == pausedWrites);
    stage->setFocus();
    QTest::keyClick(stage, Qt::Key_Space);
    REQUIRE(wait_for([&] { return state.state_ == arch::LocalPlaybackState::Playing && progress->isEnabled(); }));
    REQUIRE(session.seek_by(5000, second));
    CHECK(session.poll().state_ == arch::LocalPlaybackState::Playing);
    device.consume_ = 4800;
    REQUIRE(wait_for([&] { return state.positionMs_ > 0; }));
    const auto expected{state.positionMs_ + 5000};
    stage->setFocus();
    QTest::keyClick(stage, Qt::Key_Right);
    REQUIRE(
        wait_for([&] { return state.state_ == arch::LocalPlaybackState::Playing && state.positionMs_ == expected; }));
    REQUIRE(shell.shutdown());
}

TEST_CASE("fullscreen controls fade only when idle and unpinned", "[desktop-fullscreen-controls]")
{
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const auto directory{std::filesystem::path{profile.path().toStdString()}};
    const auto lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const fixture::FixtureKey  key{1};
    auto                       output{std::make_unique<RecordingOutput>()};
    auto&                      device{*output};
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    window->activateWindow();
    REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
    auto* frame{window->findChild<QFrame*>(QStringLiteral("playbackControls"))};
    auto* idle{window->findChild<QTimer*>(QStringLiteral("fullscreenControlsIdle"))};
    auto* stage{window->findChild<QWidget*>(QStringLiteral("fullscreenPlayback"))};
    auto* expand{window->findChild<QPushButton*>(QStringLiteral("openFullscreenPlayback"))};
    auto* back{window->findChild<QPushButton*>(QStringLiteral("closeFullscreenPlayback"))};
    auto* queue{window->findChild<QPushButton*>(QStringLiteral("openPlaybackQueue"))};
    auto* closeQueue{window->findChild<QPushButton*>(QStringLiteral("closeFullscreenQueue"))};
    auto* reduceMotion{window->findChild<fluent::basicinput::Button*>(QStringLiteral("fullscreenReduceMotion"))};
    REQUIRE((frame && idle && stage && expand && back && queue && closeQueue && reduceMotion));
    CHECK_FALSE(idle->isActive());
    expand->setFocus();
    QTest::keyClick(expand, Qt::Key_Space);
    REQUIRE(stage->isVisible());
    REQUIRE(idle->isActive());
    CHECK(idle->interval() == 3000);
    QApplication::processEvents();
    const auto    size{stage->size()};
    QElapsedTimer sinceEntry;
    sinceEntry.start();
    REQUIRE(wait_for([&] { return frame->isHidden(); }));
    CHECK(sinceEntry.elapsed() >= 2900);
    UNSCOPED_INFO("stage size " << size.width() << "x" << size.height() << " -> " << stage->width() << "x"
                                << stage->height());
    CHECK(stage->size() == size);
    CHECK(back->hasFocus());
    QTest::mouseMove(back, {2, 2});
    REQUIRE(wait_for([&] { return frame->isVisible(); }));
    CHECK(idle->isActive());

    queue->setFocus();
    REQUIRE(queue->hasFocus());
    CHECK_FALSE(idle->isActive());
    REQUIRE(QMetaObject::invokeMethod(idle, "timeout"));
    CHECK(frame->isVisible());
    QTest::keyClick(queue, Qt::Key_Space);
    REQUIRE(closeQueue->isVisible());
    CHECK_FALSE(idle->isActive());
    REQUIRE(QMetaObject::invokeMethod(idle, "timeout"));
    CHECK(frame->isVisible());
    QTest::keyClick(closeQueue, Qt::Key_Escape);
    REQUIRE_FALSE(closeQueue->isVisible());
    CHECK(queue->hasFocus());
    CHECK_FALSE(idle->isActive());

    auto* leave{window->findChild<fluent::basicinput::Button*>("closeFullscreenPlayback")};
    REQUIRE(leave);
    for (auto* action : {leave, reduceMotion})
    {
        CHECK(action->fluentLayout() == fluent::basicinput::Button::IconOnly);
        CHECK_FALSE(action->icon().isNull());
        CHECK_FALSE(action->accessibleName().isEmpty());
        CHECK_FALSE(action->toolTip().isEmpty());
    }
    reduceMotion->setFocus();
    const auto motionIcon{reduceMotion->icon().cacheKey()};
    reduceMotion->setChecked(true);
    CHECK(reduceMotion->icon().cacheKey() != motionIcon);
    CHECK(reduceMotion->toolTip() == QStringLiteral("Restore motion"));
    CHECK_FALSE(idle->isActive());
    REQUIRE(QMetaObject::invokeMethod(idle, "timeout"));
    CHECK(frame->isVisible());
    reduceMotion->setChecked(false);
    REQUIRE(idle->isActive());

    struct RestoreAccessibility
    {
        bool previous_{QAccessible::isActive()};

        ~RestoreAccessibility()
        {
            QAccessible::setActive(previous_);
        }
    } restoreAccessibility;

    QAccessible::setActive(true);
    REQUIRE(wait_for([&] { return !idle->isActive(); }));
    REQUIRE(QMetaObject::invokeMethod(idle, "timeout"));
    CHECK(frame->isVisible());
    QAccessible::setActive(false);
    REQUIRE(wait_for([&] { return idle->isActive(); }));
    REQUIRE(wait_for([&] { return frame->isHidden(); }));
    QTest::keyClick(reduceMotion, Qt::Key_A);
    REQUIRE(frame->isVisible());
    REQUIRE(stage->isVisible());
    QTest::keyClick(reduceMotion, Qt::Key_Escape);
    REQUIRE_FALSE(stage->isVisible());
    CHECK(frame->isVisible());
    CHECK_FALSE(idle->isActive());
    CHECK(window->focusWidget() == expand);
    CHECK(playback.state().snapshot_.state_ == arch::LocalPlaybackState::Idle);
    CHECK(device.starts_ == 0);
    CHECK(device.writes_ == 0);
    REQUIRE(shell.shutdown());
}

TEST_CASE("fullscreen queue panel shares committed rows and separates focus from playback",
          "[desktop-fullscreen-queue]")
{
    using enum arch::LocalPlaybackState;
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const std::filesystem::path directory{profile.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const auto first{profile.filePath(QStringLiteral("first.flac"))};
    const auto second{profile.filePath(QStringLiteral("second.flac"))};
    REQUIRE(QFile::copy(QStringLiteral(TONE_FERRY_SAMPLE), first));
    REQUIRE(QFile::copy(QStringLiteral(TONE_FERRY_SAMPLE), second));
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    window->activateWindow();
    REQUIRE(QTest::qWaitForWindowFocused(window));
    auto* expand{window->findChild<QPushButton*>(QStringLiteral("openFullscreenPlayback"))};
    auto* openQueue{window->findChild<QPushButton*>(QStringLiteral("openPlaybackQueue"))};
    auto* panel{window->findChild<QWidget*>(QStringLiteral("fullscreenQueuePanel"))};
    auto* empty{window->findChild<QLabel*>(QStringLiteral("fullscreenQueueEmpty"))};
    auto* stage{window->findChild<QWidget*>(QStringLiteral("fullscreenPlayback"))};
    auto* list{window->findChild<fluent::collections::ListView*>("fullscreenQueueList")};
    auto* add{window->findChild<QPushButton*>(QStringLiteral("fullscreenQueueAdd"))};
    auto* play{window->findChild<QPushButton*>(QStringLiteral("fullscreenQueuePlay"))};
    auto* routes{window->findChild<QTabWidget*>(QStringLiteral("localRoutes"))};
    auto* workspaceList{window->findChild<fluent::collections::ListView*>("localPlaybackQueue")};
    REQUIRE((expand && openQueue && panel && empty && stage && list && add && play && routes && workspaceList));
    auto* source{window->findChild<QPushButton*>(QStringLiteral("fullscreenTrackSource"))};
    auto* sources{window->findChild<QWidget*>(QStringLiteral("fullscreenSourcePanel"))};
    auto* closeSource{window->findChild<QPushButton*>(QStringLiteral("closeFullscreenSource"))};
    auto* files{window->findChild<QListWidget*>(QStringLiteral("fullscreenSourceList"))};
    auto* idle{window->findChild<QTimer*>(QStringLiteral("fullscreenControlsIdle"))};
    REQUIRE((source && sources && closeSource && files && idle));
    const auto originalRoute{routes->currentIndex()};
    expand->setFocus();
    QTest::keyClick(expand, Qt::Key_Space);
    REQUIRE(stage->isVisible());
    CHECK(source->isVisible());
    CHECK_FALSE(source->isEnabled());
    REQUIRE(QTest::qWaitForWindowFocused(window));
    openQueue->setFocus();
    REQUIRE(openQueue->hasFocus());
    QTest::keyClick(openQueue, Qt::Key_L, Qt::ControlModifier);
    REQUIRE(panel->isVisible());
    auto* motion{panel->findChild<QAbstractAnimation*>("fullscreenQueueMotion")};
    REQUIRE(motion);
    REQUIRE(motion->state() == QAbstractAnimation::Running);
    CHECK(motion->duration() == 150);
    motion->setCurrentTime(75);
    auto* opacity{qobject_cast<QGraphicsOpacityEffect*>(panel->graphicsEffect())};
    REQUIRE(opacity);
    CHECK(opacity->opacity() > 0.);
    CHECK(opacity->opacity() < 1.);
    if (const auto capture{qEnvironmentVariable("TONEFERRY_TEST_QUEUE_CAPTURE")}; !capture.isEmpty())
        REQUIRE(window->grab().save(capture + ".mid.png"));
    QTest::keyClick(add, Qt::Key_Escape);
    CHECK_FALSE(panel->isVisible());
    CHECK(window->focusWidget() == openQueue);
    CHECK(motion->duration() == 100);
    auto* exitLayer{window->findChild<QWidget*>("fullscreenQueueExit")};
    REQUIRE(exitLayer);
    CHECK(exitLayer->isVisible());
    QTest::keyClick(openQueue, Qt::Key_L, Qt::ControlModifier);
    REQUIRE(panel->isVisible());
    CHECK_FALSE(exitLayer->isVisible());
    using Mode = fluent::MotionPolicy::Mode;
    auto& policy{fluent::MotionPolicy::instance()};
    policy.setMode(Mode::Disabled);
    CHECK(motion->state() == QAbstractAnimation::Stopped);
    CHECK_FALSE(list->selectedIndicatorAnimationEnabled());
    CHECK_FALSE(workspaceList->selectedIndicatorAnimationEnabled());
    QTest::keyClick(add, Qt::Key_Escape);
    CHECK_FALSE(exitLayer->isVisible());
    QTest::keyClick(openQueue, Qt::Key_L, Qt::ControlModifier);
    CHECK(motion->state() == QAbstractAnimation::Stopped);
    policy.setMode(Mode::Full);
    CHECK(list->selectedIndicatorAnimationEnabled());
    CHECK(workspaceList->selectedIndicatorAnimationEnabled());
    CHECK(empty->isVisible());
    CHECK_FALSE(list->isVisible());
    CHECK_FALSE(play->isEnabled());
    CHECK(window->focusWidget() == add);
    CHECK(device.starts_ == 0);
    REQUIRE(select_file(*add, first));
    REQUIRE(wait_for([&] { return list->isVisible() && list->model()->rowCount() == 1 && add->isEnabled(); }));
    window->activateWindow();
    REQUIRE(QTest::qWaitForWindowFocused(window));
    list->setFocus();
    REQUIRE(list->hasFocus());
    QTest::keyClick(list, Qt::Key_Delete);
    REQUIRE(wait_for([&] { return empty->isVisible() && add->isEnabled(); }));
    CHECK(add->hasFocus());
    CHECK(workspaceList->model()->rowCount() == 0);
    CHECK(device.starts_ == 0);
    REQUIRE(select_file(*add, first));
    REQUIRE(wait_for([&] { return list->isVisible() && list->model()->rowCount() == 1 && add->isEnabled(); }));
    window->activateWindow();
    REQUIRE(QTest::qWaitForWindowFocused(window));
    REQUIRE(select_file(*add, second));
    REQUIRE(wait_for([&] { return list->model()->rowCount() == 2 && add->isEnabled(); }));
    CHECK(workspaceList->model()->rowCount() == 2);
    workspaceList->setSelectedIndex(1);
    CHECK(list->currentIndex().row() == 0);
    window->activateWindow();
    REQUIRE(QTest::qWaitForWindowFocused(window));
    REQUIRE(select_file(*add, first));
    REQUIRE(wait_for([&] { return list->model()->rowCount() == 3 && add->isEnabled(); }));
    window->activateWindow();
    REQUIRE(QTest::qWaitForWindowFocused(window));
    list->setFocus();
    list->setSelectedIndex(2);
    CHECK(workspaceList->currentIndex().row() == 1);
    QTest::keyClick(list, Qt::Key_Delete);
    REQUIRE(wait_for([&] { return list->model()->rowCount() == 2 && add->isEnabled(); }));
    CHECK(list->hasFocus());
    CHECK(list->currentIndex().row() == 1);
    list->setSelectedIndex(0);
    CHECK(!playback.state().snapshot_.queue_.playbackItem_);
    CHECK(device.starts_ == 0);
    CHECK(device.writes_ == 0);
    window->activateWindow();
    REQUIRE(QTest::qWaitForWindowFocused(window));
    REQUIRE(list->currentIndex().row() == 0);
    REQUIRE(play->isEnabled());
    const auto border{[&] {
        const auto image{list->grab().toImage()};
        return image.pixelColor(image.width() / 2, 0);
    }};
    add->setFocus(Qt::TabFocusReason);
    REQUIRE(add->hasFocus());
    const auto idleBorder{border()};
    list->setFocus(Qt::TabFocusReason);
    REQUIRE(list->hasFocus());
    CHECK(border() == list->themeColors().strokeFocusOuter);
    CHECK(border() != idleBorder);
    QTest::keyClick(list, Qt::Key_Return);
    REQUIRE(wait_for([&] { return playback.state().snapshot_.state_ == Playing && device.starts_ == 1; }));
    const auto current{session.queue().front().id_};
    REQUIRE(wait_for(
        [&] { return list->model()->index(0, 0).data().toString() == QStringLiteral("Current: first.flac"); }));
    CHECK(panel->isVisible());
    CHECK(workspaceList->currentIndex().row() == 1);
    CHECK(stage->isAncestorOf(panel));
    CHECK(panel->geometry().right() == panel->parentWidget()->contentsRect().right());
    CHECK(panel->width() < panel->parentWidget()->width());
    if (const auto capture{qEnvironmentVariable("TONEFERRY_TEST_QUEUE_CAPTURE")}; !capture.isEmpty())
        REQUIRE(window->grab().save(capture));

    list->setFocus();
    QTest::keyClick(list, Qt::Key_Down);
    CHECK(list->currentIndex().row() == 1);
    CHECK(playback.state().snapshot_.queue_.playbackItem_ == current);
    CHECK(device.starts_ == 1);
    QTest::keyClick(list, Qt::Key_Delete);
    REQUIRE(wait_for([&] { return list->model()->rowCount() == 1 && workspaceList->model()->rowCount() == 1; }));
    CHECK(playback.state().snapshot_.queue_.playbackItem_ == current);
    CHECK(device.starts_ == 1);

    window->activateWindow();
    REQUIRE(QTest::qWaitForWindowFocused(window));
    list->setFocus();
    QTest::keyClick(list, Qt::Key_Escape);
    REQUIRE_FALSE(panel->isVisible());
    CHECK(stage->isVisible());
    CHECK(window->focusWidget() == openQueue);
    source->setFocus();
    QTest::keyClick(source, Qt::Key_Space);
    REQUIRE(sources->isVisible());
    auto* detail{window->findChild<QAbstractAnimation*>("fullscreenDetailMotion")};
    auto* outgoing{window->findChild<QWidget*>("fullscreenDetailExit")};
    auto* sourceLayer{qobject_cast<QGraphicsOpacityEffect*>(sources->graphicsEffect())};
    REQUIRE((detail && outgoing && sourceLayer));
    REQUIRE(detail->state() == QAbstractAnimation::Running);
    CHECK(detail->duration() == 150);
    const auto edge{sources->parentWidget()->contentsRect().right()};
    CHECK(sources->geometry().right() == edge + 12);
    detail->setCurrentTime(75);
    CHECK(sources->geometry().right() > edge);
    CHECK(sources->geometry().right() < edge + 12);
    CHECK(sourceLayer->opacity() > 0.);
    CHECK(sourceLayer->opacity() < 1.);
    if (const auto path{qEnvironmentVariable("TONEFERRY_TEST_SOURCE_CAPTURE")}; !path.isEmpty())
        REQUIRE(window->grab().save(path + ".mid.png"));
    QTest::keyClick(closeSource, Qt::Key_Escape);
    CHECK_FALSE(sources->isVisible());
    CHECK(source->hasFocus());
    REQUIRE(outgoing->isVisible());
    CHECK(outgoing->testAttribute(Qt::WA_TransparentForMouseEvents));
    CHECK(detail->duration() == 100);
    detail->setCurrentTime(40);
    const auto previous{outgoing->pos()};
    source->click();
    CHECK_FALSE(outgoing->isVisible());
    CHECK(sources->pos() == previous);
    detail->setCurrentTime(detail->duration());
    CHECK_FALSE(sourceLayer->isEnabled());
    CHECK(sources->geometry().right() == sources->parentWidget()->contentsRect().right());
    CHECK(closeSource->hasFocus());
    CHECK(source->isEnabled());
    if (const auto capture{qEnvironmentVariable("TONEFERRY_TEST_SOURCE_CAPTURE")}; !capture.isEmpty())
        REQUIRE(window->grab().save(capture));
    CHECK_FALSE(idle->isActive());
    REQUIRE(files->count() == 1);
    CHECK(files->item(0)->text() == QStringLiteral("first.flac"));
    QTest::keyClick(closeSource, Qt::Key_L, Qt::ControlModifier);
    REQUIRE(panel->isVisible());
    CHECK_FALSE(sources->isVisible());
    QTest::keyClick(list, Qt::Key_Escape);
    source->click();
    detail->setCurrentTime(75);
    policy.setMode(Mode::Disabled);
    CHECK(detail->state() == QAbstractAnimation::Stopped);
    CHECK(sources->geometry().right() == edge);
    QTest::keyClick(closeSource, Qt::Key_Escape);
    CHECK_FALSE(outgoing->isVisible());
    policy.setMode(Mode::Full);
    CHECK_FALSE(sources->isVisible());
    CHECK(source->hasFocus());
    CHECK(stage->isVisible());
    CHECK(playback.state().snapshot_.state_ == Playing);
    QTest::keyClick(source, Qt::Key_Escape);
    REQUIRE_FALSE(stage->isVisible());
    CHECK(routes->currentIndex() == originalRoute);
    CHECK(window->focusWidget() == expand);
    QTest::keyClick(expand, Qt::Key_L, Qt::ControlModifier);
    REQUIRE(routes->currentWidget()->isAncestorOf(workspaceList));
    CHECK(window->focusWidget() == workspaceList);
    auto* artwork{window->findChild<QPushButton*>(QStringLiteral("openFullscreenFromArtwork"))};
    auto* title{window->findChild<QPushButton*>(QStringLiteral("openFullscreenFromTitle"))};
    auto* back{window->findChild<QPushButton*>(QStringLiteral("closeFullscreenPlayback"))};
    REQUIRE((artwork && title && back));
    CHECK(title->accessibleName().contains(QStringLiteral("first.flac")));
    REQUIRE_FALSE(window->isFullScreen());
    QTest::mouseClick(artwork, Qt::LeftButton);
    REQUIRE(stage->isVisible());
    CHECK_FALSE(window->isFullScreen());
    CHECK_FALSE(artwork->isEnabled());
    CHECK_FALSE(title->isEnabled());
    REQUIRE(back->hasFocus());
    /* en: The window mode and the playback view must survive each other's exit independently.
       zh_CN: 窗口全屏与播放视图相互独立，退出其中之一不能改变另一项。 */
    QTest::keyClick(back, Qt::Key_F11);
    REQUIRE(wait_for([&] { return window->isFullScreen(); }));
    REQUIRE(stage->isVisible());
    QTest::keyClick(back, Qt::Key_Escape);
    REQUIRE_FALSE(stage->isVisible());
    CHECK(window->isFullScreen());
    REQUIRE(artwork->hasFocus());
    CHECK(routes->currentWidget()->isAncestorOf(workspaceList));
    QTest::keyClick(artwork, Qt::Key_Tab);
    REQUIRE(title->hasFocus());
    QTest::keyClick(title, Qt::Key_Space);
    REQUIRE(stage->isVisible());
    CHECK(window->isFullScreen());
    QTest::keyClick(back, Qt::Key_F11);
    REQUIRE(wait_for([&] { return !window->isFullScreen(); }));
    REQUIRE(stage->isVisible());
    QTest::mouseClick(back, Qt::LeftButton);
    REQUIRE_FALSE(stage->isVisible());
    CHECK(title->hasFocus());
    CHECK(routes->currentWidget()->isAncestorOf(workspaceList));
    CHECK(playback.state().snapshot_.state_ == Playing);
    const auto position{playback.state().snapshot_.positionMs_};
    device.consume_ = 4800;
    REQUIRE(wait_for([&] { return playback.state().snapshot_.positionMs_ > position; }));
    CHECK(device.pauses_ == 0);
    CHECK(device.stops_ == 0);
    CHECK(workspaceList->currentIndex().row() == 0);
    CHECK(playback.state().snapshot_.queue_.playbackItem_ == current);
    CHECK(device.starts_ == 1);
    REQUIRE(shell.shutdown());
}

TEST_CASE("desktop edits the ordered queue, advances at EOF and switches silently while paused",
          "[desktop-queue-navigation]")
{
    using enum arch::LocalPlaybackState;
    const QTemporaryDir         profile;
    const std::filesystem::path directory{profile.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    for (const auto* name : {"first.flac", "appended.flac", "next.flac"})
        REQUIRE(std::filesystem::copy_file(TONE_FERRY_SAMPLE, directory / name));
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    auto* list{window->findChild<fluent::collections::ListView*>("localPlaybackQueue")};
    auto* add{window->findChild<QPushButton*>(QStringLiteral("addLocalToQueue"))};
    auto* playNext{window->findChild<QPushButton*>(QStringLiteral("playLocalNext"))};
    auto* play{window->findChild<QPushButton*>(QStringLiteral("pausePlayback"))};
    auto* next{window->findChild<QPushButton*>(QStringLiteral("nextPlayback"))};
    auto* previous{window->findChild<QPushButton*>(QStringLiteral("previousPlayback"))};
    auto* remove{window->findChild<QPushButton*>(QStringLiteral("removeQueuedItem"))};
    auto* title{window->findChild<QLabel*>(QStringLiteral("playbackTitle"))};
    REQUIRE((list && add && playNext && play && next && previous && remove && title));
    const auto state{[&](arch::LocalPlaybackState expected) { return session.poll().state_ == expected; }};
    const bool removeLast{GENERATE(false, true)};
    auto*      empty{window->findChild<fluent::textfields::Label*>("queueEmpty")};
    auto*      heading{window->findChild<fluent::textfields::Label*>("queueHeading")};
    auto*      openFile{window->findChild<QPushButton*>("queueOpenFile")};
    auto*      goSearch{window->findChild<QPushButton*>("queueGoSearch")};
    auto*      search{window->findChild<QLineEdit*>("desktopSearch")};
    if (removeLast)
    {
        REQUIRE((empty && heading && openFile && goSearch && search));
        window->activateWindow();
        REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
        QTest::keyClick(window, Qt::Key_L, Qt::ControlModifier);
        REQUIRE(wait_for([&] { return add->hasFocus() && empty->isVisible(); }));
        CHECK(empty->text() == QStringLiteral("Queue is empty."));
        CHECK(openFile->isVisible());
        CHECK(openFile->isEnabled());
        REQUIRE(goSearch->isVisible());
        QTest::mouseClick(goSearch, Qt::LeftButton);
        REQUIRE(wait_for([&] { return search->hasFocus(); }));
        QTest::keyClick(search, Qt::Key_Escape);
    }
    REQUIRE(select_file(*add, profile.filePath(QStringLiteral("first.flac")), {}, removeLast));
    REQUIRE(wait_for([&] { return list->model()->rowCount() == 1 && play->isEnabled(); }));
    CHECK(state(Idle));
    CHECK_FALSE(session.queue().front().current_);
    CHECK(title->text() == QStringLiteral("No track selected"));
    if (removeLast)
    {
        window->activateWindow();
        REQUIRE(wait_for([&] { return window->isActiveWindow() && list->isVisible(); }));
        CHECK_FALSE(empty->isVisible());
        CHECK_FALSE(openFile->isVisible());
        CHECK_FALSE(goSearch->isVisible());
        REQUIRE(heading->isVisible());
        CHECK(heading->text().contains(QStringLiteral("(1)")));
        list->setSelectedIndex(0);
        REQUIRE(remove->isEnabled());
        const auto key{GENERATE(Qt::Key_Return, Qt::Key_Enter, Qt::Key_Delete, Qt::Key_Space)};
        CAPTURE(key);
        add->setFocus();
        REQUIRE(add->hasFocus());
        QTest::keyClick(add, Qt::Key_Delete);
        CHECK_FALSE(session.poll().queue_.pending_);
        CHECK(list->model()->rowCount() == 1);
        if (key == Qt::Key_Space)
        {
            remove->setFocus(Qt::TabFocusReason);
            REQUIRE(remove->hasFocus());
            QTest::keyClick(remove, key);
        }
        else
        {
            list->setFocus();
            REQUIRE(list->hasFocus());
            QTest::keyClick(list, key);
            if (key != Qt::Key_Delete)
            {
                REQUIRE(wait_for([&] { return state(Playing) && session.queue().front().current_; }));
                CHECK(device.starts_ == 1);
                CHECK(list->hasFocus());
                REQUIRE(shell.shutdown());
                return;
            }
        }
        REQUIRE(wait_for([&] { return list->model()->rowCount() == 0 && empty->isVisible() && add->hasFocus(); }));
        CHECK(openFile->isVisible());
        CHECK(goSearch->isVisible());
        CHECK(title->text() == QStringLiteral("No track playing"));
        CHECK(device.starts_ == 0);
        REQUIRE(select_file(*openFile, {}, {}, true));
        CHECK(empty->isVisible());
        CHECK(device.starts_ == 0);
        REQUIRE(select_file(*openFile, profile.filePath(QStringLiteral("first.flac"))));
        REQUIRE(wait_for([&] { return state(Playing) && list->model()->rowCount() == 1; }));
        CHECK(device.starts_ == 1);
        CHECK_FALSE(empty->isVisible());
        REQUIRE(shell.shutdown());
        return;
    }
    CHECK(device.starts_ == 0);
    CHECK(device.writes_ == 0);

    next->click();
    REQUIRE(wait_for([&] { return session.queue().front().current_ && play->isEnabled(); }));
    CHECK(state(Stopped));
    CHECK(device.starts_ == 0);
    play->click();
    REQUIRE(wait_for([&] { return state(Playing) && add->isEnabled(); }));
    REQUIRE(select_file(*add, profile.filePath(QStringLiteral("appended.flac"))));
    REQUIRE(wait_for([&] { return list->model()->rowCount() == 2 && playNext->isEnabled(); }));
    auto* stageList{window->findChild<fluent::collections::ListView*>("fullscreenQueueList")};
    REQUIRE(stageList);
    list->setSelectedIndex(1);
    REQUIRE(stageList->currentIndex().row() == 0);
    REQUIRE(select_file(*playNext, profile.filePath(QStringLiteral("next.flac"))));
    REQUIRE(wait_for([&] { return list->model()->rowCount() == 3 && next->isEnabled(); }));
    const auto order{session.queue()};
    CHECK(order[0].title_ == "first.flac");
    CHECK(order[1].title_ == "next.flac");
    CHECK(order[2].title_ == "appended.flac");
    CHECK(list->currentIndex().row() == 2);
    CHECK(list->currentIndex().data().toString() == QStringLiteral("appended.flac"));
    CHECK(stageList->currentIndex().row() == 0);
    CHECK(device.starts_ == 1);

    constexpr std::size_t kTrackWithTail{134'400};
    REQUIRE(wait_for([&] { return device.frames_ == kTrackWithTail; }));
    if (GENERATE(false, true))
    {
        auto* repeat  = window->findChild<QPushButton*>(QStringLiteral("playbackRepeat"));
        auto* shuffle = window->findChild<QPushButton*>(QStringLiteral("playbackShuffle"));
        auto* mute    = window->findChild<QPushButton*>(QStringLiteral("playbackMuted"));
        auto* volume  = window->findChild<QSlider*>(QStringLiteral("playbackVolume"));
        REQUIRE((repeat && shuffle && mute && volume));
        const auto& view = playback.state().snapshot_;
        shuffle->click();
        REQUIRE(wait_for([&] { return view.options_.shuffle_ && repeat->isEnabled(); }));
        REQUIRE_FALSE(repeat->icon().isNull());
        repeat->click();
        REQUIRE(wait_for([&] { return view.options_.repeat_ == domain::RepeatMode::All && repeat->isEnabled(); }));
        CHECK(repeat->accessibleName() == QStringLiteral("Repeat all"));
        QTest::keyClick(repeat, Qt::Key_End);
        REQUIRE(wait_for([&] { return view.options_.repeat_ == domain::RepeatMode::One && volume->isEnabled(); }));
        volume->setValue(45);
        REQUIRE(wait_for([&] { return device.gain_ == 0.45F && mute->isEnabled(); }));
        mute->click();
        REQUIRE(wait_for([&] { return view.options_.muted_ && device.gain_ == 0 && mute->isChecked(); }));
        REQUIRE(volume->value() == 45);
        device.consume_ = kTrackWithTail;
        REQUIRE(wait_for([&] { return device.starts_ == 2 && view.state_ == Playing; }));
        CHECK(device.startGain_ == 0.0F);
        CHECK(view.queue_.playbackItem_ == order[0].id_);
        volume->setValue(25);
        REQUIRE(wait_for([&] { return device.gain_ == 0.25F && !mute->isChecked(); }));
        const auto db = open_queue_probe(directory);
        REQUIRE(sqlite3_exec(db.get(),
                             "CREATE TRIGGER reject_gain BEFORE UPDATE OF volume ON queue_state BEGIN SELECT "
                             "RAISE(ABORT,'fixture'); END",
                             nullptr, nullptr, nullptr) == SQLITE_OK);
        REQUIRE(sqlite3_exec(db.get(), "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK);
        REQUIRE(wait_for([&] { return device.frames_ == 2 * kTrackWithTail; }));
        volume->setValue(65);
        device.consume_ = kTrackWithTail;
        REQUIRE(wait_for([&] { return view.state_ == Opening && view.queue_.pending_; }));
        REQUIRE(sqlite3_exec(db.get(), "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK);
        REQUIRE(wait_for([&] { return volume->isEnabled() && device.starts_ == 3 && view.state_ == Playing; }));
        REQUIRE(window->findChild<QLabel*>(QStringLiteral("queueStatus")));
        CHECK(window->findChild<QLabel*>(QStringLiteral("queueStatus"))
                  ->text()
                  .contains(QStringLiteral("could not be saved")));
        CHECK(volume->value() == 25);
        CHECK(device.gain_ == 0.25F);
        /* en: RAL-DB-02 must replay the committed item at its saved gain, even on the first output start.
           zh_CN: RAL-DB-02 须按已提交模式重播原项，从输出启动时就使用已保存的增益。 */
        CHECK(device.startGain_ == 0.25F);
        CHECK(view.queue_.playbackItem_ == order[0].id_);
        CHECK(view.options_.repeat_ == domain::RepeatMode::One);
        const auto committed{"SELECT 1 FROM queue_state WHERE queue_id='local' AND volume=0.25 AND muted=0 "
                             "AND repeat_mode='one' AND current_item_id='" +
                             order[0].id_.value().to_string() + "'"};
        CHECK(has_queue_row(db.get(), committed.c_str()));
        REQUIRE(sqlite3_exec(db.get(), "DROP TRIGGER reject_gain", nullptr, nullptr, nullptr) == SQLITE_OK);
        next->click();
        REQUIRE(wait_for([&] {
            return view.state_ == Playing && view.queue_.playbackItem_ != order[0].id_ && device.starts_ == 4;
        }));
        REQUIRE(shell.shutdown());
        return;
    }
    auto* progress{window->findChild<QSlider*>(QStringLiteral("playbackProgress"))};
    REQUIRE(progress);
    REQUIRE(progress->isEnabled());
    progress->setSliderDown(true);
    progress->setSliderPosition(700);
    device.consume_ = kTrackWithTail;
    REQUIRE(wait_for([&] { return device.starts_ == 2 && title->text() == QStringLiteral("next.flac"); }));
    REQUIRE(wait_for([&] {
        return playback.state().snapshot_.state_ == Playing &&
               playback.state().snapshot_.queue_.playbackItem_ == order[1].id_;
    }));
    const auto beforeStaleRelease{device.stops_.load()};
    progress->setSliderDown(false);
    CHECK(playback.state().canSeek_);
    CHECK(device.stops_ == beforeStaleRelease);
    REQUIRE(session.seek(700, order[0].id_));
    CHECK(state(Playing));
    CHECK(device.starts_ == 2);
    REQUIRE(session.pause());
    REQUIRE(wait_for([&] { return state(Paused) && next->isEnabled(); }));
    const auto writesWhilePaused{device.writes_.load()};
    previous->click();
    REQUIRE(wait_for([&] { return state(Paused) && title->text() == QStringLiteral("first.flac"); }));
    REQUIRE(next->isEnabled());
    next->click();
    REQUIRE(wait_for([&] { return state(Paused) && title->text() == QStringLiteral("next.flac"); }));
    REQUIRE(next->isEnabled());
    next->click();
    REQUIRE(wait_for([&] { return state(Paused) && title->text() == QStringLiteral("appended.flac"); }));
    CHECK(device.starts_ == 2);
    CHECK(device.writes_ == writesWhilePaused);
    list->setSelectedIndex(2);
    REQUIRE(remove->isEnabled());
    remove->click();
    REQUIRE(wait_for([&] { return list->model()->rowCount() == 2 && state(Stopped); }));
    CHECK(session.queue().back().id_ == order[1].id_);
    CHECK(session.queue().back().current_);
    CHECK(device.starts_ == 2);
    const auto savedQueue{session.queue()};
    const auto beforeSample{device.frames_.load()};
    REQUIRE(session.open_file(TONE_FERRY_SAMPLE, "Temporary sample", arch::LocalFileLifetime::TemporarySample));
    REQUIRE(wait_for([&] { return state(Playing) && device.frames_ == beforeSample + kTrackWithTail; }));
    device.consume_ = kTrackWithTail;
    REQUIRE(wait_for([&] { return state(Finished); }));
    CHECK(session.queue() == savedQueue);
    CHECK(device.starts_ == 3);
    REQUIRE(shell.shutdown());

    auto                       reopenedOutput{std::make_unique<RecordingOutput>()};
    auto&                      reopenedDevice{*reopenedOutput};
    arch::LocalPlaybackSession reopened{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_,
                                        std::move(reopenedOutput), directory};
    REQUIRE(reopened.start());
    CHECK(reopened.poll().state_ == Paused);
    const auto restoredQueue{reopened.queue()};
    REQUIRE(restoredQueue.size() == 2);
    CHECK(restoredQueue.back().id_ == order[1].id_);
    CHECK(restoredQueue.back().current_);
    CHECK(reopenedDevice.starts_ == 0);
    CHECK(reopenedDevice.writes_ == 0);
    REQUIRE(reopened.remove_queued(restoredQueue.front().id_));
    REQUIRE(wait_for([&] {
        static_cast<void>(reopened.poll());
        return reopened.queue().size() == 1;
    }));
    REQUIRE(reopened.remove_queued(restoredQueue.back().id_));
    REQUIRE(wait_for([&] { return reopened.poll().state_ == Idle && reopened.queue().empty(); }));
    CHECK(reopenedDevice.starts_ == 0);
    REQUIRE(reopened.shutdown());
}

TEST_CASE("RAL-QUEUE-05 natural advance skips unavailable successors", "[.][ral-queue-unavailable]")
{
    using enum arch::LocalPlaybackState;
    using enum tone_ferry::core::application::QueueInsertion;
    const std::filesystem::path root{qgetenv("TONEFERRY_RAL_DATASET").toStdString()};
    REQUIRE_FALSE(root.empty());
    const auto          base{root / "audio/flac"};
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const std::filesystem::path directory{profile.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const fixture::FixtureKey key{1};
    const bool                allMissing{GENERATE(false, true)};
    CAPTURE(allMissing);
    {
        arch::LocalPlaybackSession seed{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_,
                                        std::make_unique<RecordingOutput>(), directory};
        REQUIRE(seed.start());
        std::size_t count{};
        for (const auto* file : {"samplelib-3s.flac", "samplelib-6s.flac", "star-spangled-banner.flac"})
        {
            REQUIRE(seed.queue_file(base / file, file, Append));
            ++count;
            REQUIRE(wait_for([&] { return !seed.poll().queue_.pending_ && seed.queue().size() == count; }));
        }
        REQUIRE(seed.shutdown());
    }
    /* en: Inject known unavailability in the isolated profile before reopening. Leave real assets untouched.
       zh_CN: 重开前只在隔离配置中注入已知失效标记，保留真实音频文件。 */
    {
        const auto db{open_queue_probe(directory)};
        const auto sql{allMissing ? "UPDATE queue_items SET unavailable=1 WHERE position>0"
                                  : "UPDATE queue_items SET unavailable=1 WHERE position=1"};
        REQUIRE(sqlite3_exec(db.get(), sql, nullptr, nullptr, nullptr) == SQLITE_OK);
    }
    auto  output{std::make_unique<RecordingOutput>(250'000)};
    auto& device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    const auto rows{session.queue()};
    REQUIRE(rows.size() == 3);
    REQUIRE(rows[1].unavailable_);
    REQUIRE(rows[2].unavailable_ == allMissing);
    const auto& state{playback.state().snapshot_};
    REQUIRE(session.play_queued(rows[0].id_));
    shell.media_command_accepted(false);
    REQUIRE(wait_for([&] { return state.state_ == Playing && device.frames_ == 201'392; }));
    device.consume_ = 201'392;
    if (allMissing)
    {
        REQUIRE(wait_for([&] { return state.state_ == Finished; }));
        REQUIRE(playback_window());
        auto* status{playback_window()->findChild<QLabel*>("queueStatus")};
        REQUIRE(status);
        CHECK(status->text() == QStringLiteral("The remaining queue items are unavailable."));
        CHECK_FALSE(state.queue_.canNext_);
        CHECK(session.queue().front().current_);
        CHECK(device.starts_ == 1);
    }
    else
    {
        REQUIRE(wait_for([&] { return state.state_ == Playing && state.queue_.playbackItem_ == rows[2].id_; }));
        CHECK(device.starts_ == 2);
    }
    REQUIRE(shell.shutdown());
}

TEST_CASE("RAL-QUEUE-05 clear requires confirmation and resets playback", "[desktop-queue-navigation]")
{
    using Dialog = fluent::dialogs_flyouts::ContentDialog;
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const std::filesystem::path directory{profile.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    auto* clear{window->findChild<QPushButton*>("clearQueue")};
    auto* title{window->findChild<QLabel*>("playbackTitle")};
    auto* add{window->findChild<QPushButton*>("addLocalToQueue")};
    REQUIRE((clear && title && add));
    REQUIRE(shell.open_files({TONE_FERRY_SAMPLE, TONE_FERRY_SEEK_FIXTURES "/last_sample.flac"}));
    const auto& state{playback.state().snapshot_};
    REQUIRE(wait_for([&] { return state.state_ == arch::LocalPlaybackState::Playing && state.queue_.canNext_; }));
    window->activateWindow();
    QTest::keyClick(window, Qt::Key_L, Qt::ControlModifier);
    REQUIRE(wait_for([&] { return clear->isVisible() && clear->isEnabled(); }));
    const auto saved{session.queue()};
    const auto revision{state.queue_.revision_};
    const auto dialog = [&] { return window->findChild<Dialog*>("queueConfirmation"); };
    clear->click();
    REQUIRE(dialog());
    REQUIRE(wait_for([&] { return dialog()->focusWidget(); }));
    auto* cancel{qobject_cast<QPushButton*>(dialog()->focusWidget())};
    REQUIRE(cancel);
    REQUIRE(cancel->text() == dialog()->closeButtonText());
    QTest::keyClick(cancel, Qt::Key_Return);
    REQUIRE(wait_for([&] { return !dialog(); }));
    CHECK(session.queue() == saved);
    CHECK(state.queue_.revision_ == revision);
    CHECK(device.stops_ == 0);
    REQUIRE(revision);
    const auto stale{session.clear_queue(*revision - 1)};
    REQUIRE_FALSE(stale);
    CHECK(stale.error().code_ == domain::ErrorCode::Conflict);
    {
        const auto db{open_queue_probe(directory)};
        REQUIRE(sqlite3_exec(db.get(),
                             "CREATE TRIGGER block_clear BEFORE DELETE ON queue_items "
                             "BEGIN SELECT RAISE(ABORT,'blocked'); END",
                             nullptr, nullptr, nullptr) == SQLITE_OK);
        REQUIRE(session.clear_queue(*revision));
        shell.media_command_accepted(false);
        auto* status{window->findChild<QLabel*>("queueStatus")};
        REQUIRE(status);
        REQUIRE(wait_for([&] { return !state.queue_.pending_ && !status->text().isEmpty() && clear->isEnabled(); }));
        CHECK(session.queue() == saved);
        CHECK(state.state_ == arch::LocalPlaybackState::Playing);
        CHECK(device.stops_ == 0);
        REQUIRE(sqlite3_exec(db.get(), "DROP TRIGGER block_clear", nullptr, nullptr, nullptr) == SQLITE_OK);
    }
    clear->click();
    REQUIRE(dialog());
    QPushButton* accept{};
    for (auto* button : dialog()->findChildren<QPushButton*>())
        if (button->text() == dialog()->primaryButtonText())
            accept = button;
    REQUIRE(accept);
    accept->click();
    REQUIRE(wait_for(
        [&] { return !dialog() && session.queue().empty() && state.state_ == arch::LocalPlaybackState::Idle; }));
    CHECK_FALSE(state.queue_.playbackItem_);
    CHECK_FALSE(state.lyricsSelection_);
    CHECK(title->text() == QStringLiteral("No track playing"));
    CHECK_FALSE(clear->isVisible());
    CHECK(device.starts_ == 1);
    REQUIRE(wait_for([&] { return device.stops_ == 1; }));
    REQUIRE(shell.shutdown());
    const auto probe{open_queue_probe(directory)};
    CHECK_FALSE(has_queue_row(probe.get(), "SELECT 1 FROM queue_items"));
    CHECK_FALSE(has_queue_row(probe.get(), "SELECT 1 FROM queue_resume_checkpoint"));
}

#ifdef TONEFERRY_TEST_WRAP_UUID
TEST_CASE("RAL-QUEUE-03 a committed removal survives a successor UUID failure", "[desktop-queue-navigation]")
{
    using enum arch::LocalPlaybackState;
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const std::filesystem::path directory{profile.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const auto nextPath{directory / "queued.flac"};
    REQUIRE(std::filesystem::copy_file(TONE_FERRY_SAMPLE, nextPath));
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    REQUIRE(session.start());
    REQUIRE(session.open_file(TONE_FERRY_SAMPLE, "First"));
    REQUIRE(wait_for([&] { return session.poll().state_ == Playing; }));
    REQUIRE(session.queue_file(nextPath, "Next", tone_ferry::core::application::QueueInsertion::Append));
    REQUIRE(wait_for([&] { return session.poll().queue_.canNext_; }));
    const auto rows{session.queue()};
    REQUIRE(rows.size() == 2);
    auto       state{session.poll()};
    const auto revision{state.queue_.revision_};
    REQUIRE(revision);
    REQUIRE(session.remove_queued(rows.front().id_));
    {
        /* en: The write already has its request ID. Fail the successor in the commit callback and retain
         * the first completed poll because it consumes the queue error.
         * zh_CN: 写入已有请求标识。在提交回调中让后继项标识生成失败，保留首次完成的轮询结果，
         * 因为轮询会取走队列错误。 */
        const QScopedValueRollback<bool> inject{failNextUuid, true};
        state = session.poll();
        REQUIRE(wait_for([&] {
            if (state.queue_.pending_)
                state = session.poll();
            return !state.queue_.pending_;
        }));
        REQUIRE_FALSE(failNextUuid);
    }
    REQUIRE(state.queue_.error_);
    CHECK(state.queue_.error_->code_ == domain::ErrorCode::Internal);
    CHECK(state.queue_.error_->messageKey_ == "player.id_unavailable");
    CHECK(state.queue_.revision_ == *revision + 1);
    CHECK(state.queue_.playbackItem_ == rows.back().id_);
    REQUIRE(session.queue().size() == 1);
    CHECK(session.queue().front().current_);
    CHECK(session.queue().front().id_ == rows.back().id_);
    const auto db{open_queue_probe(directory)};
    const auto query{"SELECT 1 FROM queue_state WHERE queue_id='local' AND current_item_id='" +
                     rows.back().id_.value().to_string() +
                     "' AND (SELECT count(*) FROM queue_items WHERE queue_id='local')=1"};
    CHECK(has_queue_row(db.get(), query.c_str()));
    REQUIRE(wait_for([&] { return session.poll().state_ == Stopped && device.stops_ == 1; }));
    CHECK(device.starts_ == 1);
    REQUIRE(session.resume());
    REQUIRE(wait_for([&] { return session.poll().state_ == Playing && device.starts_ == 2; }));
    CHECK(session.poll().queue_.playbackItem_ == rows.back().id_);
    REQUIRE(session.shutdown());
}
#endif

TEST_CASE("RAL-RACE-06 failed queue commits leave the active playback and committed view unchanged",
          "[desktop-queue-navigation]")
{
    using enum arch::LocalPlaybackState;
    const QTemporaryDir         profile;
    const std::filesystem::path directory{profile.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const auto nextPath{directory / "queued.flac"};
    REQUIRE(std::filesystem::copy_file(TONE_FERRY_SAMPLE, nextPath));
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    REQUIRE(session.start());
    REQUIRE(session.open_file(TONE_FERRY_SAMPLE, "First"));
    REQUIRE(wait_for([&] { return session.poll().state_ == Playing; }));
    REQUIRE(session.queue_file(nextPath, "Next", tone_ferry::core::application::QueueInsertion::Append));
    REQUIRE(wait_for([&] { return session.poll().queue_.canNext_; }));
    const auto committed{session.queue()};
    const auto revision{session.poll().queue_.revision_};
    REQUIRE(revision);
    const auto db{open_queue_probe(directory)};
    const bool conflict{GENERATE(false, true)};
    CAPTURE(conflict);
    REQUIRE(sqlite3_exec(db.get(), "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK);
    REQUIRE(session.next());
    REQUIRE(session.poll().queue_.pending_);
    CHECK(session.queue() == committed);
    CHECK(device.starts_ == 1);
    CHECK(device.stopAttempts_ == 0);
    /* en: Release the writer only after the competing revision or failure trigger becomes visible.
       zh_CN: 让竞争修订或失败触发器随事务提交可见，再放行等待中的写入。 */
    const auto injection{conflict ? "UPDATE queue_state SET revision=revision+1 WHERE queue_id='local'"
                                  : "CREATE TRIGGER block_next BEFORE UPDATE OF current_item_id ON queue_state "
                                    "BEGIN SELECT RAISE(ABORT,'blocked'); END"};
    REQUIRE(sqlite3_exec(db.get(), injection, nullptr, nullptr, nullptr) == SQLITE_OK);
    REQUIRE(sqlite3_exec(db.get(), "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK);
    auto state{session.poll()};
    REQUIRE(wait_for([&] {
        if (state.queue_.pending_)
            state = session.poll();
        return !state.queue_.pending_;
    }));
    REQUIRE(state.queue_.error_);
    CHECK(state.queue_.error_->code_ == (conflict ? domain::ErrorCode::Conflict : domain::ErrorCode::StorageFailure));
    if (conflict)
        CHECK(state.queue_.error_->messageKey_ == "queue.conflictRefreshed");
    const auto expected{*revision + (conflict ? 1 : 0)};
    CHECK(state.queue_.revision_ == expected);
    const auto query{"SELECT 1 FROM queue_state WHERE queue_id='local' AND revision=" + std::to_string(expected) +
                     " AND current_item_id=(SELECT item_id FROM queue_items WHERE position=0 AND queue_id='local')"};
    CHECK(has_queue_row(db.get(), query.c_str()));
    CHECK(session.poll().state_ == Playing);
    CHECK(session.queue() == committed);
    CHECK(device.starts_ == 1);
    CHECK(device.stopAttempts_ == 0);
    REQUIRE(session.stop());
    REQUIRE(session.shutdown());
}

TEST_CASE("a queuing edit keeps play intent when an estimated tail settles first", "[desktop-queue-navigation]")
{
    using enum arch::LocalPlaybackState;
    const QTemporaryDir         profile;
    const std::filesystem::path directory{profile.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const auto nextPath{directory / "queued.flac"};
    REQUIRE(std::filesystem::copy_file(TONE_FERRY_SAMPLE, nextPath));
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    device.manualDrain_     = true;
    device.estimatedTiming_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    REQUIRE(session.start());
    REQUIRE(session.open_file(TONE_FERRY_SAMPLE, "First"));
    REQUIRE(wait_for([&] { return session.poll().state_ == Playing; }));
    REQUIRE(session.queue_file(nextPath, "Next", tone_ferry::core::application::QueueInsertion::Append));
    REQUIRE(wait_for([&] { return session.poll().queue_.canNext_; }));
    auto                  db{open_queue_probe(directory)};
    constexpr std::size_t kTrackWithTail{134'400};
    REQUIRE(wait_for([&] { return device.frames_ == kTrackWithTail; }));
    REQUIRE(sqlite3_exec(db.get(), "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK);
    const auto             queued{session.queue()};
    const std::string_view scenario{GENERATE("next", "remove", "stop before commit")};
    CAPTURE(scenario);
    REQUIRE((scenario == "remove" ? session.remove_queued(queued.front().id_) : session.next()));
    device.consume_ = kTrackWithTail;
    REQUIRE(wait_for([&] {
        const auto playback{session.poll()};
        return playback.state_ != Playing && playback.queue_.pending_ && device.stops_ == 1;
    }));
    if (scenario == "stop before commit")
        REQUIRE(session.stop());
    REQUIRE(sqlite3_exec(db.get(), "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK);
    REQUIRE(wait_for([&] { return !session.poll().queue_.pending_; }));
    CHECK(session.queue().back().current_);
    if (scenario == "stop before commit")
    {
        CHECK(session.poll().state_ == Stopped);
        CHECK(device.starts_ == 1);
    }
    else
    {
        REQUIRE(session.poll().state_ != Stopped);
        REQUIRE(wait_for([&] { return session.poll().state_ == Playing; }));
        CHECK(device.starts_ == 2);
        REQUIRE(session.stop());
    }
    REQUIRE(session.shutdown());
}

TEST_CASE("disabling the provider fences a queued play receipt before it can open media", "[desktop-queue-navigation]")
{
    const QTemporaryDir profile;
    const auto          directory{std::filesystem::path{profile.path().toStdString()}};
    const auto          lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const fixture::FixtureKey  key{1};
    auto                       output{std::make_unique<RecordingOutput>()};
    const auto&                device{*output};
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    auto* list{window->findChild<fluent::collections::ListView*>("localPlaybackQueue")};
    auto* add{window->findChild<QPushButton*>(QStringLiteral("addLocalToQueue"))};
    auto* play{window->findChild<QPushButton*>(QStringLiteral("playQueuedItem"))};
    auto* toggle{window->findChild<QPushButton*>(QStringLiteral("settingsLocalProvider"))};
    REQUIRE((list && add && play && toggle));
    REQUIRE(select_file(*add, QString::fromUtf8(TONE_FERRY_SAMPLE)));
    REQUIRE(wait_for([&] { return list->model()->rowCount() == 1 && play->isEnabled(); }));
    auto db{open_queue_probe(directory)};
    REQUIRE(sqlite3_exec(db.get(), "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK);
    play->click();
    toggle->click();
    /* en: Both the preceding selection and the durable disable need the Database lane.
     * Do not wait for either receipt with the write lock held. The epoch must still fence playback.
     * zh_CN: 先前选曲和持久停用都需要数据库执行域，持写锁时不等待回执，音源代次仍须阻止旧选曲起播。 */
    CHECK_FALSE(toggle->isEnabled());
    CHECK_FALSE(add->isEnabled());
    CHECK(device.starts_ == 0);
    REQUIRE(sqlite3_exec(db.get(), "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK);
    REQUIRE(wait_for([&] { return toggle->isEnabled() && toggle->text() == QStringLiteral("Enable local source"); }));
    const bool reenable{GENERATE(false, true)};
    if (reenable)
    {
        toggle->click();
        REQUIRE(
            wait_for([&] { return toggle->isEnabled() && toggle->text() == QStringLiteral("Disable local source"); }));
    }
    REQUIRE(
        wait_for([&] { return list->model()->index(0, 0).data().toString().startsWith(QStringLiteral("Current: ")); }));
    CHECK(add->isEnabled() == reenable);
    CHECK(session.poll().state_ == arch::LocalPlaybackState::Stopped);
    CHECK(device.starts_ == 0);
    CHECK(device.writes_ == 0);
    REQUIRE(shell.shutdown());
}

TEST_CASE("paused EOF can reopen a verified local file for seek and can stop without a pipeline",
          "[desktop-queue-navigation]")
{
    using enum arch::LocalPlaybackState;
    const QTemporaryDir         profile;
    const std::filesystem::path directory{profile.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    std::promise<void>        released;
    device.stopGate_    = released.get_future().share();
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    REQUIRE(session.start());
    REQUIRE(session.open_file(TONE_FERRY_SAMPLE, "Local"));
    REQUIRE(wait_for([&] { return session.poll().state_ == Playing && device.frames_ == 134'400; }));
    device.consume_ = 134'400;
    REQUIRE(wait_for([&] { return device.stopAttempts_ == 1; }));
    REQUIRE(session.pause());
    released.set_value();
    REQUIRE(wait_for([&] {
        const auto state{session.poll()};
        return state.state_ == Paused && state.positionMs_ == 1800;
    }));
    const auto writes{device.writes_.load()};
    if (GENERATE(false, true))
    {
        REQUIRE(session.seek(700));
        REQUIRE(wait_for([&] {
            const auto state{session.poll()};
            return state.state_ == Paused && state.positionMs_ == 700 && device.starts_ == 2;
        }));
        CHECK(device.writes_ == writes);
    }
    REQUIRE(session.stop());
    REQUIRE(wait_for([&] { return session.poll().state_ == Stopped; }));
    CHECK(device.writes_ == writes);
    REQUIRE(session.shutdown());
}

TEST_CASE("desktop disables playback after stop failure closes the output")
{
    REQUIRE(run(false, true));
}

TEST_CASE("desktop restores the saved current item without starting output", "[desktop-queue-restore]")
{
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const auto directory{std::filesystem::path{profile.path().toStdString()}};
    const auto lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const fixture::FixtureKey key{1};
    const auto                reopen{
        [&](arch::LocalPlaybackState expected, std::uint32_t positionMs = 0, std::uint32_t durationMs = 0) {
            auto                       output{std::make_unique<RecordingOutput>()};
            const auto&                device{*output};
            arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_,
                                               std::move(output), directory};
            REQUIRE(session.start());
            const auto snapshot{session.poll()};
            CHECK(snapshot.state_ == expected);
            CHECK(snapshot.positionMs_ == positionMs);
            CHECK(snapshot.durationMs_ == durationMs);
            if (!positionMs)
                CHECK_FALSE(session.resume_restored());
            REQUIRE(session.shutdown());
            CHECK(device.starts_ == 0);
            CHECK(device.writes_ == 0);
        }};

    reopen(arch::LocalPlaybackState::Idle);

    sqlite3*   raw{};
    const auto opened{sqlite3_open_v2((directory / "toneferry.db").c_str(), &raw, SQLITE_OPEN_READWRITE, nullptr)};
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db{raw, sqlite3_close};
    REQUIRE(opened == SQLITE_OK);
    REQUIRE(sqlite3_exec(raw,
                         "PRAGMA foreign_keys=ON; BEGIN;"
                         "INSERT INTO tracks(track_id,title,version_json,created_at,updated_at) "
                         "VALUES('00000000-0000-4000-8000-000000000001','Saved','{}',0,0);"
                         "INSERT INTO queue_state(queue_id,repeat_mode,shuffle,volume,muted,updated_at) "
                         "VALUES('local','off',0,1.0,0,0);"
                         "INSERT INTO queue_items(item_id,queue_id,track_id,origin,position,added_at) "
                         "VALUES('00000000-0000-4000-8000-000000000002','local',"
                         "'00000000-0000-4000-8000-000000000001','local',0,0); COMMIT;",
                         nullptr, nullptr, nullptr) == SQLITE_OK);
    reopen(arch::LocalPlaybackState::Idle);

    REQUIRE(
        sqlite3_exec(raw,
                     "UPDATE queue_state SET current_item_id=(SELECT item_id FROM queue_items WHERE queue_id='local'),"
                     "revision=1 WHERE queue_id='local'",
                     nullptr, nullptr, nullptr) == SQLITE_OK);
    reopen(arch::LocalPlaybackState::Paused);

    const auto exec{
        [raw](const char* sql) { REQUIRE(sqlite3_exec(raw, sql, nullptr, nullptr, nullptr) == SQLITE_OK); }};
    exec("BEGIN;"
         "INSERT INTO track_sources(source_id,track_id,provider_id,stable_id,quality_json,match_json,capabilities_json,"
         "availability,revision,updated_at) SELECT '00000000-0000-4000-8000-000000000003',track_id,"
         "'toneferry.local-file','saved','{}','{}','{}','available',0,0 FROM tracks;"
         "INSERT INTO queue_resume_checkpoint(queue_id,item_id,track_id,source_id,media_version_id,extent,position_ms) "
         "SELECT queue_id,item_id,track_id,'00000000-0000-4000-8000-000000000003',"
         "'00000000-0000-4000-8000-000000000004','full',8000 FROM queue_items; COMMIT;");
    reopen(arch::LocalPlaybackState::Paused, 8000);
    exec("UPDATE queue_resume_checkpoint SET extent='preview',preview_end_ms=10000,"
         "variant_id='00000000-0000-4000-8000-000000000005'");
    reopen(arch::LocalPlaybackState::Paused, 8000, 10000);

    exec("UPDATE queue_resume_checkpoint SET variant_id='bad-variant'");
    reopen(arch::LocalPlaybackState::Paused);
    exec("UPDATE queue_resume_checkpoint SET variant_id=NULL,media_version_id='bad-version'");
    reopen(arch::LocalPlaybackState::Paused);
    exec("BEGIN;"
         "UPDATE queue_resume_checkpoint SET media_version_id='00000000-0000-4000-8000-000000000004';"
         "INSERT INTO tracks(track_id,title,version_json,created_at,updated_at) "
         "VALUES('00000000-0000-4000-8000-000000000006','Other','{}',0,0);"
         "UPDATE track_sources SET track_id='00000000-0000-4000-8000-000000000006'; COMMIT;");
    reopen(arch::LocalPlaybackState::Paused);
    exec("UPDATE queue_resume_checkpoint SET track_id='00000000-0000-4000-8000-000000000006'");
    reopen(arch::LocalPlaybackState::Paused);

    exec("BEGIN; UPDATE queue_resume_checkpoint SET track_id=(SELECT track_id FROM queue_items);"
         "UPDATE track_sources SET track_id=(SELECT track_id FROM queue_items); COMMIT;");
    reopen(arch::LocalPlaybackState::Paused, 8000, 10000);

    auto                       output{std::make_unique<RecordingOutput>()};
    auto*                      device{output.get()};
    arch::LocalPlaybackSession stopped{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    REQUIRE(stopped.start());
    CHECK(stopped.poll().state_ == arch::LocalPlaybackState::Paused);
    REQUIRE(stopped.stop());
    CHECK(stopped.poll().state_ == arch::LocalPlaybackState::Stopped);
    CHECK(device->starts_ == 0);
    CHECK(device->writes_ == 0);
    REQUIRE(stopped.shutdown());
}

TEST_CASE("ordinary local selection restores a verified position without seeded rows", "[desktop-restored-play]")
{
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const auto directory{std::filesystem::path{profile.path().toStdString()}};
    const auto lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const fixture::FixtureKey key{1};
    {
        auto  output{std::make_unique<RecordingOutput>()};
        auto& device{*output};
        device.manualDrain_ = true;
        arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                           directory};
        REQUIRE(session.start());
        REQUIRE(session.open_file(TONE_FERRY_SAMPLE, "User-selected FLAC"));
        REQUIRE(wait_for(
            [&] { return session.poll().state_ == arch::LocalPlaybackState::Playing && device.frames_ >= 4800; }));
        device.consume_ = 4800;
        REQUIRE(wait_for([&] { return session.poll().positionMs_ == 100; }));
        REQUIRE(session.shutdown());
    }

    auto                       output{std::make_unique<RecordingOutput>()};
    auto&                      device{*output};
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    REQUIRE(session.start());
    const auto restored{session.poll()};
    REQUIRE(restored.state_ == arch::LocalPlaybackState::Paused);
    CHECK(restored.positionMs_ == 100);
    CHECK(device.starts_ == 0);
    CHECK(device.writes_ == 0);
    SECTION("the reopened selection resumes from the measured offset")
    {
        REQUIRE(session.resume_restored());
        REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Finished; }));
        CHECK(device.frames_ == 81'600 + 48'000);
    }
    SECTION("failed or superseded selections preserve the previous queue and offset")
    {
        sqlite3*   raw{};
        const auto opened{sqlite3_open_v2((directory / "toneferry.db").c_str(), &raw, SQLITE_OPEN_READWRITE, nullptr)};
        const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db{raw, sqlite3_close};
        REQUIRE(opened == SQLITE_OK);
        const auto sql{[raw](const char* statement) {
            REQUIRE(sqlite3_exec(raw, statement, nullptr, nullptr, nullptr) == SQLITE_OK);
        }};
        SECTION("decode fails before the first frame")
        {
            const auto invalid{directory / "invalid.flac"};
            std::ofstream{invalid} << "Not a FLAC file";
            REQUIRE(session.open_file(invalid, "Corrupt file"));
            REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Failed; }));
            CHECK(device.frames_ == 0);
        }
        SECTION("the database rejects the insertion")
        {
            sql("CREATE TRIGGER reject_item BEFORE INSERT ON queue_items BEGIN SELECT RAISE(ABORT,'fixture'); END");
            REQUIRE(session.open_file(TONE_FERRY_SAMPLE, "Unsaved selection"));
            REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Failed; }));
            CHECK(session.poll().messageKey_ == "queue.write");
            sql("DROP TRIGGER reject_item");
        }
        SECTION("a later sample selection cancels the blocked insert")
        {
            device.blockFromFrame_ = 0;
            device.block_          = true;
            REQUIRE(session.open_file(TONE_FERRY_SAMPLE, "Superseded selection"));
            REQUIRE(wait_for([&] {
                static_cast<void>(session.poll());
                return device.writes_ > 0;
            }));
            sql("BEGIN IMMEDIATE");
            device.block_ = false;
            REQUIRE(wait_for([&] {
                static_cast<void>(session.poll());
                return device.frames_ > 0;
            }));
            CHECK(session.poll().state_ == arch::LocalPlaybackState::Opening);
            REQUIRE(session.open_file(TONE_FERRY_SAMPLE, "Sample", arch::LocalFileLifetime::TemporarySample));
            sql("COMMIT");
            REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Finished; }));
        }
        REQUIRE(session.shutdown());
        arch::LocalPlaybackSession reopened{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_,
                                            std::make_unique<RecordingOutput>(), directory};
        REQUIRE(reopened.start());
        CHECK(reopened.poll().state_ == arch::LocalPlaybackState::Paused);
        CHECK(reopened.poll().positionMs_ == 100);
        REQUIRE(reopened.shutdown());
    }
    REQUIRE(session.shutdown());
}

TEST_CASE("a local FLAC without a seekable duration restores only the selection", "[desktop-restored-play]")
{
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const auto directory{std::filesystem::path{profile.path().toStdString()}};
    const auto lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const auto path{directory / "no-duration.flac"};
    REQUIRE(std::filesystem::copy_file(TONE_FERRY_SAMPLE, path));
    {
        /* en: Leave the sample rate and PCM intact, but mark the STREAMINFO sample count unknown.
         * zh_CN: 保留采样率和 PCM，将 STREAMINFO 中的样本总数标为未知。 */
        constexpr auto kSampleCountOffset{21};
        std::fstream   file{path, std::ios::binary | std::ios::in | std::ios::out};
        REQUIRE(file.seekg(kSampleCountOffset));
        const auto sharedByte{file.get()};
        REQUIRE(sharedByte != std::char_traits<char>::eof());
        REQUIRE(file.seekp(kSampleCountOffset));
        const std::array count{static_cast<char>(sharedByte & 0xF0), '\0', '\0', '\0', '\0'};
        REQUIRE(file.write(count.data(), count.size()));
    }
    const fixture::FixtureKey key{1};
    {
        auto  output{std::make_unique<RecordingOutput>()};
        auto& device{*output};
        device.manualDrain_ = true;
        arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                           directory};
        REQUIRE(session.start());
        REQUIRE(session.open_file(path, "No duration"));
        REQUIRE(wait_for(
            [&] { return session.poll().state_ == arch::LocalPlaybackState::Playing && device.frames_ >= 4800; }));
        CHECK(session.poll().durationMs_ == 0);
        device.consume_ = 4800;
        REQUIRE(wait_for([&] { return session.poll().positionMs_ == 100; }));
        REQUIRE(session.shutdown());
    }
    arch::LocalPlaybackSession reopened{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_,
                                        std::make_unique<RecordingOutput>(), directory};
    REQUIRE(reopened.start());
    CHECK(reopened.poll().state_ == arch::LocalPlaybackState::Paused);
    CHECK(reopened.poll().positionMs_ == 0);
    CHECK_FALSE(reopened.resume_restored());
    REQUIRE(reopened.shutdown());
}

TEST_CASE("desktop explicitly starts a saved local item only after revalidation",
          "[desktop-restored-play][desktop-revalidate]")
{
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const auto directory{std::filesystem::path{profile.path().toStdString()}};
    const auto lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const auto file{directory / "selected.flac"};
    REQUIRE(std::filesystem::copy_file(TONE_FERRY_SAMPLE, file));
    const fixture::FixtureKey key{1};
    {
        auto                       output{std::make_unique<RecordingOutput>()};
        arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                           directory};
        REQUIRE(session.start());
        REQUIRE(session.open_file(file, "Saved"));
        REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Finished; }));
        REQUIRE(session.shutdown());
    }

    const auto  db{open_queue_probe(directory)};
    auto* const raw{db.get()};
    const auto  exec{
        [raw](const char* sql) { REQUIRE(sqlite3_exec(raw, sql, nullptr, nullptr, nullptr) == SQLITE_OK); }};
    exec("PRAGMA foreign_keys=ON;"
         "INSERT INTO queue_resume_checkpoint(queue_id,item_id,track_id,source_id,media_version_id,extent,position_ms) "
         "SELECT queue_id,item_id,track_id,selected_source_id,'9f04a8fb-3c3a-8838-8572-8a5507948cd2','full',500 "
         "FROM queue_items;");
    const auto savedPosition{GENERATE(std::uint32_t{500}, std::uint32_t{1800})};
    if (savedPosition == 1800)
        exec("UPDATE queue_resume_checkpoint SET position_ms=1800");

    auto                       output{std::make_unique<RecordingOutput>()};
    auto&                      device{*output};
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    tone_ferry::ui::desktop::PlaybackViewModel playback{session};
    tone_ferry::ui::desktop::LocalPlayback     shell{session, playback, {}};
    REQUIRE(shell.start());
    const auto snapshot{session.poll()};
    REQUIRE(snapshot.state_ == arch::LocalPlaybackState::Paused);
    CHECK(snapshot.positionMs_ == savedPosition);
    CHECK(device.starts_ == 0);
    CHECK(device.writes_ == 0);
    auto* window{playback_window()};
    REQUIRE(window);
    auto* replay{window->findChild<QPushButton*>(QStringLiteral("pausePlayback"))};
    REQUIRE(replay);
    REQUIRE(replay->isEnabled());
    CHECK(replay->text() == QStringLiteral("Play from start"));
    auto* homeAction{window->findChild<QPushButton*>(QStringLiteral("homePrimaryAction"))};
    REQUIRE(homeAction);
    CHECK(homeAction->isVisible());
    CHECK(homeAction->text() == QStringLiteral("Continue last playback"));
    auto* detail{window->findChild<QLabel*>(QStringLiteral("homeHeroDetail"))};
    REQUIRE(detail);
    CHECK(detail->text() == (savedPosition == 1800 ? QStringLiteral("Local source · Resume at 0:01")
                                                   : QStringLiteral("Local source · Resume at 0:00")));
    auto* resume{window->findChild<QPushButton*>(QStringLiteral("resumeSavedPlayback"))};
    REQUIRE(resume);
    REQUIRE(resume->isVisible());
    REQUIRE(resume->isEnabled());

    auto       expectedStoredPosition{savedPosition};
    bool       shutdownChecked{};
    const auto storedPosition{[raw] {
        sqlite3_stmt* statement{};
        const auto    prepared{
            sqlite3_prepare_v2(raw, "SELECT position_ms FROM queue_resume_checkpoint", -1, &statement, nullptr)};
        const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> row{statement, sqlite3_finalize};
        REQUIRE(prepared == SQLITE_OK);
        const auto stepped{sqlite3_step(statement)};
        REQUIRE((stepped == SQLITE_ROW || stepped == SQLITE_DONE));
        return static_cast<std::uint32_t>(stepped == SQLITE_ROW ? sqlite3_column_int64(statement, 0) : 0);
    }};
    if (savedPosition == 1800)
    {
        resume->click();
        REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Finished; }));
        CHECK(device.writes_ == 0);
        REQUIRE(shell.shutdown());
        CHECK(storedPosition() == 0);
        return;
    }

    SECTION("a disabled source does not offer the dormant saved selection")
    {
        auto* toggle{window->findChild<QPushButton*>(QStringLiteral("settingsLocalProvider"))};
        REQUIRE(toggle);
        toggle->click();
        REQUIRE(
            wait_for([&] { return toggle->isEnabled() && toggle->text() == QStringLiteral("Enable local source"); }));
        CHECK_FALSE(replay->isEnabled());
        CHECK_FALSE(resume->isEnabled());
        toggle->click();
        REQUIRE(wait_for([&] { return toggle->isEnabled() && replay->isEnabled() && resume->isEnabled(); }));
        CHECK(replay->text() == QStringLiteral("Play from start"));
        CHECK(device.writes_ == 0);
    }
    SECTION("a media key resumes the checkpoint without leaving the old replay action active")
    {
        auto* status{window->findChild<QLabel*>("playbackStatus")};
        REQUIRE(status);
        device.blockFromFrame_ = 0;
        device.block_          = true;
        REQUIRE(session.resume());
        shell.media_command_accepted(false);
        REQUIRE(wait_for([&] {
            return device.writes_ > 0 && playback.state().snapshot_.state_ == arch::LocalPlaybackState::Opening;
        }));
        CHECK_FALSE(resume->isVisible());
        CHECK_FALSE(replay->isEnabled());
        CHECK(status->text() == QStringLiteral("Opening audio…"));
        device.block_ = false;
        REQUIRE(wait_for([&] { return playback.state().snapshot_.state_ == arch::LocalPlaybackState::Finished; }));
        CHECK(device.starts_ == 1);
        CHECK(device.frames_ == 62'400 + 48'000);
        expectedStoredPosition = 0;
    }
    SECTION("playing from the start ignores the saved offset")
    {
        replay->click();
        REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Finished; }));
        CHECK(device.starts_ == 1);
        CHECK(device.frames_ == 86'400 + 48'000);
    }
    SECTION("a matching version resumes at the saved offset")
    {
        resume->setFocus();
        QTest::keyClick(resume, Qt::Key_Space);
        REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Finished; }));
        CHECK(device.starts_ == 1);
        CHECK(device.frames_ == 62'400 + 48'000);
        REQUIRE(wait_for([&] {
            static_cast<void>(session.poll());
            return storedPosition() == 0;
        }));
        expectedStoredPosition = 0;
    }
    SECTION("callback consumption alone saves the final position without clearing it")
    {
        device.estimatedTiming_ = true;
        resume->click();
        REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Finished; }));
        expectedStoredPosition = 1800;
    }
    SECTION("shutdown consumes a finished output even before its owner receives completion")
    {
        device.manualDrain_ = true;
        std::promise<void> releaseStop;
        device.stopGate_ = releaseStop.get_future().share();
        resume->click();
        REQUIRE(wait_for([&] {
            return session.poll().state_ == arch::LocalPlaybackState::Playing && device.frames_ == 62'400 + 48'000;
        }));
        device.consume_ = device.frames_.load();
        REQUIRE(wait_for([&] { return device.stopAttempts_ == 1; }));
        releaseStop.set_value();
        REQUIRE(shell.shutdown());
        shutdownChecked        = true;
        expectedStoredPosition = 0;
    }
    SECTION("pause racing with confirmed EOF preserves the end until continuation")
    {
        device.manualDrain_ = true;
        std::promise<void> releaseStop;
        device.stopGate_ = releaseStop.get_future().share();
        resume->click();
        REQUIRE(wait_for([&] {
            return session.poll().state_ == arch::LocalPlaybackState::Playing && device.frames_ == 62'400 + 48'000;
        }));
        device.consume_ = device.frames_.load();
        REQUIRE(wait_for([&] { return device.stopAttempts_ == 1; }));
        REQUIRE(session.pause());
        const bool rejectClear{GENERATE(false, true)};
        if (rejectClear)
            exec("BEGIN IMMEDIATE; CREATE TRIGGER reject_clear BEFORE DELETE ON queue_resume_checkpoint "
                 "BEGIN SELECT RAISE(ABORT,'fixture'); END");
        releaseStop.set_value();
        REQUIRE(wait_for([&] {
            const auto state{session.poll()};
            return state.state_ == arch::LocalPlaybackState::Paused && state.positionMs_ == 1800;
        }));
        if (!rejectClear)
            REQUIRE(wait_for([&] {
                static_cast<void>(session.poll());
                return storedPosition() == 1800;
            }));
        REQUIRE((rejectClear ? session.resume_restored() : session.resume()));
        REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Finished; }));
        if (rejectClear)
        {
            /* en: A successful old save ACK cannot erase the staged clear that must be retried at shutdown.
             * zh_CN: 旧位置保存成功的回执不能抹掉关停时须重试的清除操作。 */
            exec("COMMIT");
            const auto scaleSaved{std::make_shared<std::optional<bool>>()};
            REQUIRE(session.set_font_scale(125, [scaleSaved](auto result) { *scaleSaved = result.has_value(); }));
            REQUIRE(wait_for([&] {
                static_cast<void>(session.poll());
                return scaleSaved->has_value();
            }));
            CHECK(**scaleSaved);
            CHECK(storedPosition() == 1800);
            exec("DROP TRIGGER reject_clear");
        }
        CHECK(device.starts_ == 1);
        expectedStoredPosition = 0;
    }
    SECTION("replacement during initial resolution does not rewrite the saved offset")
    {
        resume->click();
        REQUIRE(session.open_file(TONE_FERRY_SAMPLE, "Replacement", arch::LocalFileLifetime::TemporarySample));
        REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Finished; }));
        CHECK(storedPosition() == 500);
    }
    SECTION("opening another file saves the outgoing item's last sampled position")
    {
        device.manualDrain_ = true;
        resume->click();
        REQUIRE(wait_for(
            [&] { return session.poll().state_ == arch::LocalPlaybackState::Playing && device.frames_ >= 4800; }));
        device.consume_ = 4800;
        REQUIRE(wait_for([&] { return session.poll().positionMs_ == 600; }));
        CHECK(storedPosition() == 500);
        const auto replacement{std::filesystem::path{TONE_FERRY_SEEK_FIXTURES} / "last_sample.flac"};
        REQUIRE(session.open_file(replacement, "Next", arch::LocalFileLifetime::TemporarySample));
        REQUIRE(wait_for(
            [&] { return session.poll().state_ == arch::LocalPlaybackState::Playing && device.starts_ == 2; }));
        CHECK(session.poll().positionMs_ == 0);
        expectedStoredPosition = 600;
    }
    SECTION("the next seek requires a fresh attempt on the same version")
    {
        device.manualDrain_ = true;
        device.block_       = true;
        resume->click();
        REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Playing; }));
        REQUIRE(session.seek(900));
        REQUIRE(wait_for([&] { return device.starts_ == 2; }));
        CHECK(storedPosition() == 500);
        const auto before{device.frames_.load()};
        device.block_ = false;
        REQUIRE(wait_for([&] {
            return session.poll().state_ == arch::LocalPlaybackState::Playing && storedPosition() == 900 &&
                   device.frames_ == before + 43'200 + 48'000;
        }));
        CHECK(device.frames_ - before == 43'200 + 48'000);
        expectedStoredPosition = 900;
        REQUIRE(session.stop());
    }
    SECTION("playing checkpoints on the two-second interval and pause saves without waiting for it")
    {
        device.manualDrain_ = true;
        resume->click();
        REQUIRE(wait_for(
            [&] { return session.poll().state_ == arch::LocalPlaybackState::Playing && device.frames_ >= 9600; }));
        device.consume_ = 4800;
        REQUIRE(wait_for([&] { return session.poll().positionMs_ == 600; }));
        CHECK(storedPosition() == 500);
        REQUIRE(wait_for([&] {
            static_cast<void>(session.poll());
            return storedPosition() == 600;
        }));
        device.consume_ = 4800;
        REQUIRE(wait_for([&] { return session.poll().positionMs_ == 700; }));
        REQUIRE(session.pause());
        REQUIRE(wait_for(
            [&] { return session.poll().state_ == arch::LocalPlaybackState::Paused && storedPosition() == 700; }));
        CHECK(device.starts_ == 1);
        expectedStoredPosition = 700;
        REQUIRE(session.stop());
    }
    SECTION("a queued pause write cannot survive a superseding seek")
    {
        device.manualDrain_ = true;
        resume->click();
        REQUIRE(wait_for(
            [&] { return session.poll().state_ == arch::LocalPlaybackState::Playing && device.frames_ >= 4800; }));
        device.consume_ = 4800;
        REQUIRE(wait_for([&] { return session.poll().positionMs_ == 600; }));
        exec("BEGIN IMMEDIATE");
        REQUIRE(session.pause());
        REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Paused; }));
        REQUIRE(session.seek(900));
        exec("COMMIT");
        REQUIRE(
            wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Paused && device.starts_ == 2; }));
        CHECK(storedPosition() == 500);
        REQUIRE(session.stop());
    }
    SECTION("changed bytes with the same file identity never receive the offset")
    {
        change_flac_version(file);
        resume->click();
        REQUIRE(
            wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Failed && replay->isEnabled(); }));
        CHECK(session.poll().messageKey_ == "player.restore_media_mismatch");
        CHECK(device.starts_ == 0);
        CHECK(device.writes_ == 0);
        CHECK(replay->hasFocus());
        replay->click();
        REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Finished; }));
        CHECK(device.frames_ == 86'400 + 48'000);
    }
    SECTION("revoking the grant after startup prevents output")
    {
        exec("UPDATE local_assets SET authorization_state='revoked_pending'");
        resume->click();
        REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Failed; }));
        CHECK(session.poll().messageKey_ == "local_media.asset_not_active");
        CHECK(device.starts_ == 0);
        CHECK(device.writes_ == 0);
    }
    SECTION("shutdown saves verified progress without overwriting on failure")
    {
        shutdownChecked     = true;
        device.manualDrain_ = true;
        resume->click();
        REQUIRE(wait_for(
            [&] { return session.poll().state_ == arch::LocalPlaybackState::Playing && device.frames_ >= 4800; }));
        device.consume_ = 4800;
        SECTION("writes the latest consumed frames rather than queued PCM")
        {
            REQUIRE(shell.shutdown());
            expectedStoredPosition = 600;
        }
        SECTION("a write failure is reported and preserves the previous position")
        {
            exec("CREATE TRIGGER reject_checkpoint BEFORE UPDATE ON queue_resume_checkpoint "
                 "BEGIN SELECT RAISE(ABORT,'fixture'); END");
            const auto stopped{shell.shutdown()};
            REQUIRE_FALSE(stopped);
            CHECK(stopped.error().messageKey_ == "queue.write");
            exec("DROP TRIGGER reject_checkpoint");
        }
        SECTION("a newer queue revision rejects the old playback's final write")
        {
            exec("UPDATE queue_state SET revision=revision+1");
            const auto stopped{shell.shutdown()};
            REQUIRE_FALSE(stopped);
            CHECK(stopped.error().code_ == domain::ErrorCode::Conflict);
        }

        auto                       fresh{std::make_unique<RecordingOutput>()};
        const auto&                reopenedDevice{*fresh};
        arch::LocalPlaybackSession reopened{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(fresh),
                                            directory};
        REQUIRE(reopened.start());
        const auto restored{reopened.poll()};
        CHECK(restored.state_ == arch::LocalPlaybackState::Paused);
        CHECK(restored.positionMs_ == expectedStoredPosition);
        CHECK(reopenedDevice.starts_ == 0);
        REQUIRE(reopened.shutdown());
    }
    SECTION("changing the source owner after startup prevents output")
    {
        exec("UPDATE track_sources SET provider_id='fixture.other'");
        replay->click();
        REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Failed; }));
        CHECK(session.poll().messageKey_ == "local_playback.saved_source_unavailable");
        CHECK(device.starts_ == 0);
        CHECK(device.writes_ == 0);
    }
    SECTION("replacing the selected path after startup prevents output")
    {
        std::filesystem::rename(file, directory / "original.flac");
        REQUIRE(std::filesystem::copy_file(TONE_FERRY_SAMPLE, file));
        replay->click();
        REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Failed; }));
        CHECK(session.poll().messageKey_ == "local_media.file_identity_changed");
        CHECK(device.starts_ == 0);
        CHECK(device.writes_ == 0);
    }
    if (!shutdownChecked)
        REQUIRE(shell.shutdown());
    CHECK(storedPosition() == expectedStoredPosition);
    sqlite3_stmt* rawRow{};
    const auto    prepared{sqlite3_prepare_v2(raw,
                                              "SELECT (SELECT count(*) FROM local_assets), "
                                              "current_item_id=(SELECT item_id FROM queue_items WHERE position=0) "
                                              "FROM queue_state WHERE queue_id='local'",
                                              -1, &rawRow, nullptr)};
    const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> row{rawRow, sqlite3_finalize};
    REQUIRE(prepared == SQLITE_OK);
    REQUIRE(sqlite3_step(rawRow) == SQLITE_ROW);
    CHECK(sqlite3_column_int(rawRow, 0) == 1);
    CHECK(sqlite3_column_int(rawRow, 1) == 1);
}

TEST_CASE("settings completion cannot reenter shutdown or close admission")
{
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const auto directory{std::filesystem::path{profile.path().toStdString()}};
    const auto lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const fixture::FixtureKey  key{1};
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_,
                                       std::make_unique<RecordingOutput>(), directory};
    REQUIRE(session.start());
    bool delivered{};
    bool committed{};
    bool busy{};
    REQUIRE(session.set_font_scale(125, [&](auto result) {
        delivered = true;
        committed = result.has_value();
        auto stopped{session.shutdown()};
        busy = !stopped && stopped.error().code_ == domain::ErrorCode::Busy;
    }));
    REQUIRE(wait_for([&] {
        static_cast<void>(session.poll());
        return delivered;
    }));
    CHECK(committed);
    CHECK(busy);
    CHECK(session.font_scale() == 125);
    REQUIRE(session.shutdown());
}

TEST_CASE("second desktop exits before creating a database")
{
    const QTemporaryDir home;
    REQUIRE(home.isValid());
    const auto profile{std::filesystem::path{home.path().toStdString()} / "toneferry"};
    const auto primary{arch::InstanceLock::acquire(profile)};
    REQUIRE(primary);
    QProcess second;
    auto     environment{QProcessEnvironment::systemEnvironment()};
    environment.insert(QStringLiteral("XDG_DATA_HOME"), home.path());
    environment.insert(QStringLiteral("DBUS_SESSION_BUS_ADDRESS"), QStringLiteral("unix:path=/dev/null"));
    second.setProcessEnvironment(environment);
    second.start(QStringLiteral(TONE_FERRY_DESKTOP_BINARY), {});
    REQUIRE(second.waitForFinished(5000));
    REQUIRE(second.exitStatus() == QProcess::NormalExit);
    REQUIRE(second.exitCode() != 0);
    CHECK(second.readAllStandardError().contains("instanceLock.busy"));
    CHECK_FALSE(std::filesystem::exists(profile / "toneferry.db"));
}

void check_queue_restart(const std::filesystem::path& selected)
{
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const std::filesystem::path directory{profile.path().toStdString()};
    REQUIRE(std::filesystem::copy_file(selected, directory / "selected.flac"));
    for (const auto* name : {"first.flac", "next.flac"})
        REQUIRE(std::filesystem::copy_file(TONE_FERRY_SAMPLE, directory / name));
    const auto start{[&](QProcess& process, const QString& phase) {
        auto env{QProcessEnvironment::systemEnvironment()};
        env.insert(QStringLiteral("TONEFERRY_QUEUE_PROFILE"), profile.path());
        env.insert(QStringLiteral("TONEFERRY_QUEUE_PHASE"), phase);
        process.setProcessEnvironment(env);
        process.setProcessChannelMode(QProcess::MergedChannels);
        process.start(QCoreApplication::applicationFilePath(), {QStringLiteral("local queue restart child")});
        REQUIRE(process.waitForStarted(5000));
    }};
    const auto restart{[&](const QString& phase) {
        QProcess child;
        start(child, phase);
        const bool finished{child.waitForFinished(7000)};
        INFO(phase.toStdString());
        INFO(child.readAll().toStdString());
        REQUIRE(finished);
        REQUIRE(child.exitStatus() == QProcess::NormalExit);
        REQUIRE(child.exitCode() == 0);
    }};
    const bool cleanExit{GENERATE(true, false)};
    CAPTURE(cleanExit);
    if (cleanExit)
    {
        restart(QStringLiteral("save"));
        restart(QStringLiteral("navigate"));
        return;
    }

    QProcess writer;
    start(writer, QStringLiteral("write"));
    QByteArray reported;
    REQUIRE(wait_for([&] {
        reported += writer.readAll();
        return reported.contains("local checkpoint committed\n") || writer.state() == QProcess::NotRunning;
    }));
    {
        INFO(reported.toStdString());
        REQUIRE(reported.contains("local checkpoint committed\n"));
    }
    writer.kill();
    REQUIRE(writer.waitForFinished(5000));
    REQUIRE(writer.exitStatus() == QProcess::CrashExit);
    REQUIRE(QFileInfo{profile.filePath(QStringLiteral("toneferry.db-wal"))}.size() > 0);

    /* en: The first restart must read the crashed writer's WAL, without a prior probe checkpointing it.
     * zh_CN: 首次重启须读取崩溃写进程的 WAL，不能由探针先执行检查点。 */
    restart(QStringLiteral("resume"));
    change_flac_version(directory / "selected.flac");
    restart(QStringLiteral("changed"));

    const auto probe{open_queue_probe(directory)};
    REQUIRE(sqlite3_exec(probe.get(), "UPDATE local_assets SET authorization_state='revoked_pending'", nullptr, nullptr,
                         nullptr) == SQLITE_OK);
    restart(QStringLiteral("revoked"));
    REQUIRE(has_queue_row(probe.get(), "SELECT 1 FROM queue_resume_checkpoint WHERE position_ms=100"));
    REQUIRE(sqlite3_exec(probe.get(),
                         "PRAGMA foreign_keys=OFF; UPDATE queue_state SET "
                         "current_item_id='00000000-0000-4000-8000-000000000000' WHERE queue_id='local'",
                         nullptr, nullptr, nullptr) == SQLITE_OK);
    restart(QStringLiteral("idle"));
    CHECK(has_queue_row(probe.get(), "SELECT 1 FROM queue_state WHERE queue_id='local' AND revision=5 "
                                     "AND current_item_id IS NULL AND (SELECT count(*) FROM queue_items)=3 "
                                     "AND NOT EXISTS(SELECT 1 FROM queue_resume_checkpoint)"));
    restart(QStringLiteral("idle"));
}

TEST_CASE("QUEUE-01 DB-03 DB-14 DB-15 recover the local queue across desktop processes", "[desktop-queue-restart]")
{
    check_queue_restart(TONE_FERRY_SAMPLE);
}

TEST_CASE("RAL-DB-01 restores G after clean shutdown and process termination", "[.][ral-db-01]")
{
    const std::filesystem::path root{qgetenv("TONEFERRY_RAL_DATASET").toStdString()};
    REQUIRE_FALSE(root.empty());
    check_queue_restart(root / "audio/flac/filesamples-sample1.flac");
}

TEST_CASE("local queue restart child", "[.][queue-restart-child]")
{
    const std::filesystem::path directory{qgetenv("TONEFERRY_QUEUE_PROFILE").toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const auto                phase{qgetenv("TONEFERRY_QUEUE_PHASE")};
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    const auto                 started{session.start()};
    if (!started)
        FAIL(started.error().messageKey_);
    /* en: Preserve the committed identities outside SQLite before killing the writer. The restart
       must recover those same rows even when titles and positions alone would match a rebuilt queue.
       zh_CN: 终止写进程前在 SQLite 外保存已提交的身份。重启须恢复原行，不能只靠标题和位置判断。 */
    const auto snapshotPath{directory / "committed.txt"};
    const auto identities = [&] {
        const auto revision{session.poll().queue_.revision_};
        REQUIRE(revision);
        std::string result{std::to_string(*revision)};
        for (const auto& row : session.queue())
            result += "|" + row.id_.value().to_string();
        return result;
    };
    if (phase == "write" || phase == "save")
    {
        using enum tone_ferry::core::application::QueueInsertion;
        REQUIRE(session.queue_file(directory / "first.flac", "First", Append));
        REQUIRE(wait_for([&] { return !session.poll().queue_.pending_ && session.queue().size() == 1; }));
        REQUIRE(session.open_file(directory / "selected.flac", "Saved"));
        REQUIRE(wait_for(
            [&] { return session.poll().state_ == arch::LocalPlaybackState::Playing && device.frames_ >= 4800; }));
        device.consume_ = 4800;
        const auto probe{open_queue_probe(directory)};
        REQUIRE(wait_for([&] {
            return session.poll().state_ == arch::LocalPlaybackState::Playing &&
                   has_queue_row(probe.get(), "SELECT 1 FROM queue_resume_checkpoint WHERE position_ms=100");
        }));
        REQUIRE(session.update_options({.repeat_ = domain::RepeatMode::One, .shuffle_ = true, .volume_ = 0.375F}));
        REQUIRE(wait_for([&] { return session.poll().options_.shuffle_ && device.gain_ == 0.375F; }));
        /* en: Shuffle pins Saved ahead of First; inserting Next now makes list and traversal orders distinct.
         * zh_CN: 随机模式将 Saved 排在 First 之前；此时插入 Next 使列表与播放顺序确定不同。 */
        REQUIRE(session.queue_file(directory / "next.flac", "Next", Next));
        REQUIRE(wait_for([&] { return !session.poll().queue_.pending_ && session.queue().size() == 3; }));
        REQUIRE(session.update_options({.volume_ = 0.0F, .muted_ = true}));
        REQUIRE(wait_for([&] { return session.poll().options_.muted_ && device.gain_ == 0.0F; }));
        const auto savedTrack{session.saved_track()};
        REQUIRE(savedTrack);
        REQUIRE(session.set_local_favorite(*savedTrack, true, [](auto&&) noexcept {}));
        REQUIRE(wait_for([&] {
            static_cast<void>(session.poll());
            return has_queue_row(probe.get(), "SELECT 1 FROM favorites");
        }));
        {
            std::ofstream saved{snapshotPath};
            REQUIRE(saved << identities());
            saved.close();
            REQUIRE(saved);
        }
        if (phase == "save")
        {
            REQUIRE(session.shutdown());
            return;
        }
        /* en: Leave a newer write uncommitted in the crashed process; only its prior commit may survive.
         * zh_CN: 崩溃进程中保留一笔未提交的新写入，重启只能读到前一次提交。 */
        REQUIRE(sqlite3_exec(probe.get(),
                             "BEGIN IMMEDIATE; UPDATE queue_resume_checkpoint SET position_ms=200;"
                             "DELETE FROM favorites; UPDATE queue_state SET revision=revision+1, "
                             "volume=0.75, muted=0, last_nonzero_volume=0.75, repeat_mode='off' WHERE queue_id='local'",
                             nullptr, nullptr, nullptr) == SQLITE_OK);
        REQUIRE(sqlite3_db_cacheflush(probe.get()) == SQLITE_OK);
        std::cout << "local checkpoint committed\n" << std::flush;
        std::this_thread::sleep_for(8s);
        FAIL("writer was not killed");
    }
    const auto restored{session.poll()};
    CHECK(restored.options_.shuffle_);
    CHECK(restored.options_.repeat_ == domain::RepeatMode::One);
    CHECK(restored.options_.volume_ == 0.0F);
    CHECK(restored.options_.lastNonzeroVolume_ == 0.375F);
    CHECK(restored.options_.muted_);
    const auto persisted = open_queue_probe(directory);
    if (phase == "resume" || phase == "navigate")
    {
        std::ifstream saved{snapshotPath};
        std::string   expected;
        REQUIRE(std::getline(saved, expected));
        CHECK(identities() == expected);
        CHECK(has_queue_row(
            persisted.get(),
            "SELECT 1 FROM queue_state s JOIN queue_resume_checkpoint c "
            "ON s.queue_id=c.queue_id AND s.current_item_id=c.item_id JOIN favorites f ON f.track_id=c.track_id "
            "WHERE s.queue_id='local' AND c.position_ms=100 AND s.volume=0 AND s.muted=1 "
            "AND s.last_nonzero_volume=0.375 AND s.repeat_mode='one' AND s.shuffle=1"));
    }
    REQUIRE(
        has_queue_row(persisted.get(), "SELECT 1 FROM favorites JOIN queue_items USING(track_id) WHERE position=1"));
    REQUIRE(has_queue_row(persisted.get(), "SELECT 1 FROM queue_items WHERE position=0 AND shuffle_rank=2"));
    REQUIRE(has_queue_row(persisted.get(), "SELECT 1 FROM queue_items WHERE position=1 AND shuffle_rank=0"));
    REQUIRE(has_queue_row(persisted.get(), "SELECT 1 FROM queue_items WHERE position=2 AND shuffle_rank=1"));
    const auto rows{session.queue()};
    REQUIRE(rows.size() == 3);
    CHECK(rows[0].title_ == "First");
    CHECK(rows[1].title_ == "Saved");
    CHECK(rows[2].title_ == "Next");
    CHECK(device.starts_ == 0);
    CHECK(device.writes_ == 0);
    if (phase == "idle")
    {
        CHECK(restored.state_ == arch::LocalPlaybackState::Idle);
        CHECK(restored.positionMs_ == 0);
        CHECK_FALSE(session.resume_restored());
    }
    else
    {
        REQUIRE(restored.state_ == arch::LocalPlaybackState::Paused);
        CHECK(restored.positionMs_ == 100);
        REQUIRE(rows[1].current_);
        REQUIRE(session.resume_restored());
        if (phase == "resume" || phase == "navigate")
        {
            REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Playing; }));
            CHECK(session.poll().positionMs_ == 100);
            CHECK(device.starts_ == 1);
            CHECK(device.frames_ > 0);
            CHECK(device.startGain_ == 0.0F);
            REQUIRE(session.update_options({.muted_ = false}));
            REQUIRE(wait_for([&] { return session.poll().options_.volume_ == 0.375F && device.gain_ == 0.375F; }));
            if (phase == "navigate")
            {
                for (const auto target : {rows[2].id_, rows[0].id_})
                {
                    REQUIRE(session.next());
                    REQUIRE(wait_for([&] { return !session.poll().queue_.pending_; }));
                    REQUIRE(session.poll().queue_.playbackItem_ == target);
                    REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Playing; }));
                }
            }
            REQUIRE(session.update_options({.volume_ = 0.0F, .muted_ = true}));
            REQUIRE(wait_for([&] { return session.poll().options_.muted_ && device.gain_ == 0.0F; }));
        }
        else
        {
            REQUIRE((phase == "changed" || phase == "revoked"));
            REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Failed; }));
            CHECK(session.poll().messageKey_ ==
                  (phase == "changed" ? "player.restore_media_mismatch" : "local_media.asset_not_active"));
            CHECK(device.starts_ == 0);
            CHECK(device.writes_ == 0);
        }
    }
    REQUIRE(session.shutdown());
}

TEST_CASE("desktop recent tracks survive fifty repeats across routes and privacy changes", "[desktop-local-library]")
{
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const std::filesystem::path directory{profile.path().toStdString()};
    const fixture::FixtureKey   key{1};
    auto                        output{std::make_unique<RecordingOutput>()};
    auto&                       device{*output};
    arch::LocalPlaybackSession  session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                        directory};
    desktop::PlaybackViewModel  playback{session};
    desktop::LocalPlayback      shell{session, playback, {}};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    auto* pages{window->findChild<QTabWidget*>("localRoutes")};
    auto* home{window->findChild<fluent::collections::ListView*>("homeRecentPlays")};
    auto* library{window->findChild<fluent::collections::ListView*>("localRecentPlays")};
    auto* record{window->findChild<QCheckBox*>("recordPlayHistory")};
    auto* search{window->findChild<QLineEdit*>("desktopSearch")};
    REQUIRE((pages && home && library && record && search));
    auto* suggestions{search->property("suggestionModel").value<QAbstractItemModel*>()};
    REQUIRE(suggestions);

    /* en: Seed history only. Neither the queue nor favorites can supply the older suggestion.
       zh_CN: 只预置历史，确保较早的建议不可能来自队列或收藏。 */
    const auto db{open_queue_probe(directory)};
    REQUIRE(sqlite3_exec(db.get(), R"sql(
        INSERT INTO tracks(track_id,title,version_json,created_at,updated_at) VALUES
          ('00000000-0000-4000-8000-000000000001','Earlier','{}',0,0),
          ('00000000-0000-4000-8000-000000000002','Repeated','{}',0,0);
        WITH RECURSIVE seq(n) AS (SELECT 0 UNION ALL SELECT n+1 FROM seq WHERE n<50)
        INSERT INTO play_history(history_id,track_id,started_at,listened_ms,completion,result)
        SELECT 'history-'||n,track_id,n,0,0,'started' FROM seq JOIN tracks
        ON title=CASE WHEN n=0 THEN 'Earlier' ELSE 'Repeated' END;
    )sql",
                         nullptr, nullptr, nullptr) == SQLITE_OK);

    const auto checkRows{[](const auto& view) {
        REQUIRE(view.isVisible());
        REQUIRE(view.model()->rowCount() == 2);
        CHECK(view.model()->index(0, 0).data().toString() == QStringLiteral("Repeated"));
        CHECK(view.model()->index(1, 0).data().toString() == QStringLiteral("Earlier"));
    }};
    pages->setCurrentIndex(2);
    REQUIRE(wait_for([&] { return record->isVisible() && record->isEnabled(); }));
    checkRows(*library);
    search->setFocus();
    QTest::keyClicks(search, "Earlier");
    REQUIRE(wait_for([&] { return suggestions->rowCount() == 1; }));
    CHECK(suggestions->index(0, 0).data().toString().contains(QStringLiteral("Recent plays 2")));
    QTest::keyClick(search, Qt::Key_Escape);
    library->setSelectedIndex(1);
    REQUIRE(library->selectionModel()->hasSelection());
    record->click();
    REQUIRE(wait_for([&] { return record->isEnabled() && !record->isChecked(); }));
    CHECK_FALSE(library->isVisible());
    CHECK_FALSE(library->selectionModel()->hasSelection());
    CHECK(suggestions->rowCount() == 0);
    record->click();
    REQUIRE(wait_for([&] { return record->isEnabled() && record->isChecked(); }));
    checkRows(*library);
    CHECK_FALSE(library->selectionModel()->hasSelection());
    CHECK_FALSE(library->currentIndex().isValid());
    pages->setCurrentIndex(0);
    REQUIRE(wait_for([&] { return home->isVisible(); }));
    checkRows(*home);
    CHECK(has_queue_row(db.get(), "SELECT 1 WHERE (SELECT count(*) FROM play_history)=51"));
    CHECK(device.starts_ == 0);
    REQUIRE(shell.shutdown());
}

TEST_CASE("recent plays keep the reading track across library receipts", "[desktop-local-library]")
{
    const bool onLibrary{GENERATE(false, true)};
    CAPTURE(onLibrary);
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const std::filesystem::path directory{profile.path().toStdString()};
    const fixture::FixtureKey   key{1};
    auto                        output{std::make_unique<RecordingOutput>()};
    auto&                       device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, {}};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    auto* pages{window->findChild<QTabWidget*>("localRoutes")};
    auto* favorite{window->findChild<QPushButton*>("favoritePlayback")};
    auto* view{window->findChild<fluent::collections::ListView*>(onLibrary ? "localRecentPlays" : "homeRecentPlays")};
    auto* search{window->findChild<QLineEdit*>("desktopSearch")};
    REQUIRE((pages && favorite && view && search));
    REQUIRE(session.open_file(TONE_FERRY_SAMPLE, "Same"));
    shell.media_command_accepted(false);
    REQUIRE(wait_for([&] {
        return playback.state().snapshot_.state_ == arch::LocalPlaybackState::Playing && favorite->isEnabled() &&
               device.starts_ == 1;
    }));
    REQUIRE(session.pause());
    REQUIRE(wait_for([&] { return playback.state().snapshot_.state_ == arch::LocalPlaybackState::Paused; }));
    const auto playing{playback.state().snapshot_.queue_.playbackItem_};
    REQUIRE(playing);

    /* en: Use a second ID with identical text. A favorite receipt refreshes both the track order
       and the favorite button without changing which queue item is playing.
       zh_CN: 另一个曲目标识使用相同标题。收藏回执同时刷新曲目顺序和收藏按钮，不改变正在播放的队列项。 */
    const auto db{open_queue_probe(directory)};
    const auto execute{
        [&](const char* sql) { REQUIRE(sqlite3_exec(db.get(), sql, nullptr, nullptr, nullptr) == SQLITE_OK); }};
    execute(R"sql(
        INSERT INTO tracks(track_id,title,version_json,created_at,updated_at)
        SELECT '00000000-0000-4000-8000-000000000001',title,'{}',0,0 FROM tracks;
        INSERT INTO play_history(history_id,track_id,started_at,listened_ms,completion,result)
        VALUES('earlier','00000000-0000-4000-8000-000000000001',0,0,0,'started');
    )sql");
    pages->setCurrentIndex(1);
    pages->setCurrentIndex(onLibrary ? 2 : 0);
    REQUIRE(wait_for([&] { return view->isVisible() && view->model()->rowCount() == 2 && favorite->isEnabled(); }));
    REQUIRE(view->model()->index(0, 0).data() == view->model()->index(1, 0).data());
    window->activateWindow();
    view->setFocus(Qt::TabFocusReason);
    REQUIRE(wait_for([&] { return view->hasFocus(); }));
    QTest::keyClick(view, Qt::Key_Down);
    REQUIRE(view->currentIndex().row() == 1);
    const auto refresh{[&] {
        const bool wasFavorite{favorite->isChecked()};
        favorite->click();
        REQUIRE(wait_for([&] { return favorite->isEnabled() && favorite->isChecked() != wasFavorite; }));
        CHECK(playback.state().snapshot_.queue_.playbackItem_ == playing);
        CHECK(device.starts_ == 1);
    }};
    const auto checkSelection{[&](int row) {
        CHECK(view->currentIndex().row() == row);
        CHECK(view->selectionModel()->selectedRows() == QModelIndexList{view->model()->index(row, 0)});
        auto* accessible{QAccessible::queryAccessibleInterface(view)};
        REQUIRE(accessible);
        auto* item{accessible->child(row)};
        REQUIRE(item);
        CHECK(item->text(QAccessible::Name) == view->currentIndex().data().toString());
        CHECK(item->state().selected);
    }};
    QSignalSpy resets{view->model(), &QAbstractItemModel::modelReset};
    refresh();
    CHECK(resets.isEmpty());
    checkSelection(1);
    CHECK(view->hasFocus());

    execute(
        "UPDATE play_history SET started_at=(SELECT MAX(started_at)+1 FROM play_history) WHERE history_id='earlier'");
    refresh();
    checkSelection(0);
    CHECK(view->hasFocus());

    search->setFocus();
    REQUIRE(search->hasFocus());
    resets.clear();
    execute("UPDATE tracks SET title='Renamed' WHERE track_id='00000000-0000-4000-8000-000000000001'");
    refresh();
    CHECK(search->hasFocus());
    checkSelection(0);
    CHECK(view->currentIndex().data().toString() == QStringLiteral("Renamed"));
    CHECK(resets.isEmpty());
    execute("UPDATE play_history SET started_at=0 WHERE history_id='earlier'");
    refresh();
    CHECK(search->hasFocus());
    checkSelection(1);

    view->setFocus(Qt::TabFocusReason);
    REQUIRE(view->hasFocus());
    execute("DELETE FROM play_history WHERE history_id='earlier'");
    refresh();
    REQUIRE(view->model()->rowCount() == 1);
    CHECK_FALSE(view->selectionModel()->hasSelection());
    CHECK_FALSE(view->currentIndex().isValid());
    if (onLibrary)
    {
        auto* record{window->findChild<QCheckBox*>("recordPlayHistory")};
        REQUIRE(record);
        CHECK(record->hasFocus());
    }
    else
        CHECK(view->hasFocus());
    /* en: Destroy the window with a focused list and its local focus colors still active.
       zh_CN: 在列表仍持有焦点、局部焦点颜色仍生效时销毁窗口。 */
    view->setFocus(Qt::TabFocusReason);
    REQUIRE(view->hasFocus());
    REQUIRE_FALSE(view->themeOverrides().isEmpty());
    REQUIRE(shell.shutdown());
}

TEST_CASE("desktop recent plays expose both keyboard rows without changing playback", "[desktop-local-library]")
{
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const auto directory{std::filesystem::path{profile.path().toStdString()}};
    const auto lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    auto* home{window->findChild<fluent::collections::ListView*>("homeRecentPlays")};
    auto* library{window->findChild<fluent::collections::ListView*>("localRecentPlays")};
    auto* openLibrary{window->findChild<QPushButton*>("openLocalLibrary")};
    REQUIRE((home && library && openLibrary));
    /* en: Only the suffix distinguishes the tracks. Keep the shared prefix wider than either
       viewport and compare accessible names against the files, independent of model truncation.
       zh_CN: 仅后缀能区分各首歌。公共前缀宽于两个视口，用原文件名独立核对无障碍名称，防止模型也被截断。 */
    window->resize(960, 600);
    const auto  prefix{QStringLiteral("ToneFerry concert recording - ").repeated(7)};
    QStringList sources{QStringLiteral(TONE_FERRY_SAMPLE),
                        QStringLiteral(TONE_FERRY_SEEK_FIXTURES "/keyboard_seek.flac")};
    if (qEnvironmentVariableIsSet("TONEFERRY_TEST_LONG_HISTORY"))
        sources.append({QStringLiteral(TONE_FERRY_SEEK_FIXTURES "/last_sample.flac"),
                        QStringLiteral(TONE_FERRY_SEEK_FIXTURES "/between_samples.flac"),
                        QStringLiteral(TONE_FERRY_SEEK_FIXTURES "/offline_local.flac")});
    const int   total{static_cast<int>(sources.size())};
    QStringList names;
    auto*       workspaceQueue{window->findChild<fluent::collections::ListView*>("localPlaybackQueue")};
    auto*       stageQueue{window->findChild<fluent::collections::ListView*>("fullscreenQueueList")};
    REQUIRE((workspaceQueue && stageQueue));
    REQUIRE(workspaceQueue->model() == stageQueue->model());
    REQUIRE(workspaceQueue->selectionModel() != stageQueue->selectionModel());
    QSignalSpy                     resets{workspaceQueue->model(), &QAbstractItemModel::modelReset};
    std::array<QAccessible::Id, 2> firstItems{};
    /* en: Prepare real history without modal dialogs whose delayed focus events could interrupt
       keyboard navigation. Wait for each receipt before opening the next track.
       zh_CN: 逐曲等候回执以准备真实历史，避免模态对话框的迟到焦点事件打断键盘导航。 */
    for (int count{1}; count <= total; ++count)
    {
        CAPTURE(count);
        names.append(prefix + QStringLiteral("0%1.flac").arg(count));
        const auto path{profile.filePath(names.back())};
        REQUIRE(QFile::copy(sources.at(count - 1), path));
        REQUIRE(session.open_file(path.toStdString(), names.back().toStdString()));
        shell.media_command_accepted(false);
        REQUIRE(wait_for([&] { return device.starts_ == static_cast<unsigned>(count); }));
        REQUIRE(wait_for([&] { return home->model()->rowCount() == count; }));
        /* en: Opening the next file changes the current label but keeps the first queue
           item selected. Orca must still be able to resolve its original object in each view.
           zh_CN: 打开下一首只改变播放标记，首个队列项仍被选中。Orca 在两处都应能查询原来的行对象。 */
        for (const auto& [slot, queue] : std::views::enumerate(std::array{workspaceQueue, stageQueue}))
        {
            CAPTURE(queue->objectName().toStdString());
            auto* list{QAccessible::queryAccessibleInterface(queue)};
            REQUIRE(list);
            REQUIRE(list->childCount() == count);
            auto* first{list->child(0)};
            REQUIRE(first);
            const auto id{QAccessible::uniqueId(first)};
            if (count == 1)
                firstItems[slot] = id;
            CHECK(id == firstItems[slot]);
            CHECK(first->text(QAccessible::Name) ==
                  (count == 1 ? QStringLiteral("Current: ") : QString{}) + names.front());
            CHECK(first->state().selected);
        }
    }
    CHECK(resets.isEmpty());
    if (qEnvironmentVariableIsSet("TONEFERRY_TEST_ORCA"))
        for (auto id : firstItems)
            std::cout << "queue-first-id=" << id << '\n';
    const bool probingAccessibility{qEnvironmentVariableIsSet("TONEFERRY_TEST_ATSPI_PROBE")};
    if (probingAccessibility)
    {
        /* en: The recording sink never drains. Pause before external probes can trigger a stall alert.
           zh_CN: 录制替身不会排空，先暂停以免等待外部探针时触发播放超时提示。 */
        REQUIRE(session.pause());
        REQUIRE(wait_for([&] { return playback.state().snapshot_.state_ == arch::LocalPlaybackState::Paused; }));
    }
    window->activateWindow();
    REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
    const auto item{playback.state().snapshot_.queue_.playbackItem_};
    const auto leavePage{[](fluent::collections::ListView& view, const auto& navigate) {
        auto* list{QAccessible::queryAccessibleInterface(&view)};
        REQUIRE(list);
        auto* selected{list->child(view.currentIndex().row())};
        REQUIRE(selected);
        const auto id{QAccessible::uniqueId(selected)};
        navigate();
        /* en: A reader can still query the previous focus while processing the route change.
           The old item must remain addressable without revealing a title or selection.
           zh_CN: 读屏软件处理切页事件时仍可能查询原焦点。旧行应可查询，但不得暴露标题或选择状态。 */
        CHECK_FALSE(view.isVisible());
        CHECK_FALSE(view.currentIndex().isValid());
        CHECK_FALSE(view.selectionModel()->hasSelection());
        auto* previous{QAccessible::accessibleInterface(id)};
        REQUIRE(previous);
        REQUIRE(previous->isValid());
        CHECK(previous->state().invisible);
        CHECK_FALSE(previous->state().selected);
        CHECK(previous->text(QAccessible::Name).isEmpty());
        for (int row{}; row < view.model()->rowCount(); ++row)
            CHECK(view.model()->index(row, 0).data().toString().isEmpty());
    }};
    const auto readPage{[&](fluent::collections::ListView* view) {
        CAPTURE(view->objectName().toStdString());
        REQUIRE(wait_for([&] { return view->isVisible() && view->model()->rowCount() == total; }));
        CHECK_FALSE(view->hasFocus());
        CHECK_FALSE(view->selectionModel()->hasSelection());
        auto* accessible{QAccessible::queryAccessibleInterface(view)};
        REQUIRE(accessible);
        CHECK(accessible->text(QAccessible::Name) == QStringLiteral("Recent plays"));
        REQUIRE(accessible->childCount() == total);
        std::vector<QAccessible::Id> ids;
        for (int row{}; row < total; ++row)
        {
            CAPTURE(row);
            CHECK_FALSE(view->isRowHidden(row));
            const auto& title{names.at(total - row - 1)};
            CHECK(view->model()->index(row, 0).data().toString() == title);
            auto* entry{accessible->child(row)};
            REQUIRE(entry);
            CHECK(entry->text(QAccessible::Name).toStdString() == title.toStdString());
            ids.push_back(QAccessible::uniqueId(entry));
        }
        view->setFocus(Qt::TabFocusReason);
        REQUIRE(wait_for([&] { return view->hasFocus(); }));
        CHECK(view->themeColors().strokeDefault == view->themeColors().strokeFocusOuter);
        CAPTURE(view->currentIndex().row());
        REQUIRE(view->currentIndex() == view->model()->index(0, 0));
        CHECK(view->selectionModel()->isSelected(view->currentIndex()));
        /* en: The first two rows must fit vertically before navigation. Scrolling to the second item
           afterwards would mask an initial undercount by screen readers.
           zh_CN: 导航前，最前面两行必须在垂直方向完整可见。滚动到第二行后再检查会掩盖读屏初始少报。 */
        for (int row : {0, 1})
        {
            CAPTURE(view->objectName().toStdString(), row);
            const QAbstractItemView& list{*view};
            const auto               bounds{list.visualRect(list.model()->index(row, 0))};
            CHECK(bounds.isValid());
            CHECK(bounds.top() >= 0);
            CHECK(bounds.bottom() < view->viewport()->height());
        }
        REQUIRE(view->viewport()->width() > 0);
        REQUIRE(view->fontMetrics().horizontalAdvance(prefix) > view->viewport()->width());
        REQUIRE(view->model()->index(0, 0).data() != view->model()->index(1, 0).data());
        const auto navigate{[&](Qt::Key keyCode, int row) {
            QTest::keyClick(view, keyCode);
            /* en: An active screen reader may forward the key asynchronously over AT-SPI.
               zh_CN: 读屏软件启用时，按键可能经 AT-SPI 异步转发。 */
            REQUIRE(wait_for([&] { return view->currentIndex() == view->model()->index(row, 0); }));
            auto* entry{accessible->child(row)};
            REQUIRE(entry);
            const auto title{view->currentIndex().data().toString()};
            REQUIRE(names.contains(title));
            CHECK(entry->text(QAccessible::Name) == title);
            if (const auto probe{qEnvironmentVariable("TONEFERRY_TEST_ATSPI_PROBE")}; !probe.isEmpty())
            {
                QProcess reader;
                reader.setProcessChannelMode(QProcess::ForwardedChannels);
                reader.start(probe, {QString::number(QCoreApplication::applicationPid()), title, QString::number(row)});
                REQUIRE(reader.waitForStarted());
                /* en: Keep serving accessibility requests while the external reader checks the row.
                   zh_CN: 外部读屏进程核对行信息期间，界面线程须继续响应无障碍查询。 */
                QSignalSpy finished{&reader, &QProcess::finished};
                if (reader.state() != QProcess::NotRunning)
                    REQUIRE(finished.wait(7s));
                REQUIRE(reader.exitStatus() == QProcess::NormalExit);
                REQUIRE(reader.exitCode() == 0);
            }
            CHECK(entry->state().selected);
            CHECK(view->selectionModel()->isSelected(view->currentIndex()));
            CAPTURE(view->objectName().toStdString(), row, window->isActiveWindow(), window->focusWidget() == view);
            CHECK(view->hasFocus());
        }};
        navigate(Qt::Key_Home, 0);
        navigate(Qt::Key_Down, 1);
        /* en: Orca can forward Tab asynchronously too. Send Shift+Tab only once another
           control in the active window has actually received focus.
           zh_CN: Orca 也可能异步转发 Tab。等活动窗口中的其他控件真正获焦后再发送 Shift+Tab。 */
        QTest::keyClick(view, Qt::Key_Tab);
        REQUIRE(wait_for([&] {
            auto* focus{window->focusWidget()};
            return focus && focus != view && focus->hasFocus();
        }));
        auto* next{window->focusWidget()};
        CHECK(view->themeOverrides().isEmpty());
        QTest::keyClick(next, Qt::Key_Tab, Qt::ShiftModifier);
        REQUIRE(wait_for([&] { return view->hasFocus(); }));
        CHECK(view->themeColors().strokeDefault == view->themeColors().strokeFocusOuter);
        CHECK(view->currentIndex() == view->model()->index(1, 0));
        CHECK(view->selectionModel()->isSelected(view->currentIndex()));
        navigate(Qt::Key_Up, 0);
        if (total > 2)
            navigate(Qt::Key_End, total - 1);
        CHECK(playback.state().snapshot_.queue_.playbackItem_ == item);
        if (probingAccessibility)
            CHECK(playback.state().snapshot_.state_ == arch::LocalPlaybackState::Paused);
        CHECK(device.starts_ == static_cast<unsigned>(total));
        return ids;
    }};
    auto*      pages{window->findChild<QTabWidget*>("localRoutes")};
    REQUIRE(pages);
    const auto homeIds{readPage(home)};
    QSignalSpy homeRemoved{home->model(), &QAbstractItemModel::rowsRemoved};
    leavePage(*home, [&] { openLibrary->click(); });
    const auto libraryIds{readPage(library)};
    QSignalSpy libraryRemoved{library->model(), &QAbstractItemModel::rowsRemoved};
    /* en: Revisit both lists before closing the window. An unchanged history must not
       retire the reader's cached rows while the new snapshot is still pending.
       zh_CN: 关窗前重新访问两个列表。历史未变时，不能在等候新快照期间使读屏缓存的行失效。 */
    leavePage(*library, [&] { pages->setCurrentIndex(0); });
    const auto returnedHome{readPage(home)};
    CHECK(returnedHome == homeIds);
    leavePage(*home, [&] { openLibrary->click(); });
    const auto returnedLibrary{readPage(library)};
    CHECK(returnedLibrary == libraryIds);
    CHECK(homeRemoved.isEmpty());
    CHECK(libraryRemoved.isEmpty());
    if (const auto log{qEnvironmentVariable("TONEFERRY_TEST_ORCA_LOG")}; !log.isEmpty())
        std::cout << "before-shutdown-bytes=" << QFileInfo{log}.size() << '\n';
    REQUIRE(shell.shutdown());
}

TEST_CASE("desktop routes share playback and reselect an unavailable favorite without starting audio",
          "[desktop-local-library]")
{
    using enum arch::LocalPlaybackState;
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const std::filesystem::path directory{profile.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const auto original{directory / "original.flac"};
    const auto moved{directory / "moved.flac"};
    REQUIRE(std::filesystem::copy_file(TONE_FERRY_SAMPLE, original));
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory};
    bool                       routesSettled{};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    const auto widget{[&]<typename T>(std::type_identity<T>, const char* name) {
        auto* child{window->findChild<T*>(QString::fromLatin1(name))};
        REQUIRE(child);
        return child;
    }};
    const auto button{[&](const char* name) { return widget(std::type_identity<QPushButton>{}, name); }};
    auto*      pages{widget(std::type_identity<QTabWidget>{}, "localRoutes")};
    auto*      homeAction{button("homePrimaryAction")};
    auto*      viewQueue{button("homeViewQueue")};
    CHECK(viewQueue->isHidden());
    CHECK_FALSE(homeAction->isVisible());
    CHECK_FALSE(window->findChild<QPushButton*>("playSample"));
    CHECK(button("openLocalFile")->property("toneferryAccent").toBool());
    REQUIRE(pages->isTabVisible(1));
    pages->setCurrentIndex(1);
    REQUIRE(select_file(*button("addLocalToQueue"), QString::fromStdString(original.string())));
    REQUIRE(wait_for([&] { return session.queue().size() == 1; }));
    pages->setCurrentIndex(0);
    REQUIRE(homeAction->isVisible());
    CHECK(homeAction->text() == QStringLiteral("Open queue"));
    if (const auto path{qEnvironmentVariable("TONEFERRY_TEST_MOTION_CAPTURE")}; !path.isEmpty())
    {
        auto* slide{
            window->findChild<QFrame*>("workspaceNavigation")->findChild<QAbstractAnimation*>("routeSelectionMotion")};
        if (slide)
            slide->setCurrentTime(slide->duration());
        REQUIRE(window->grab().save(path + QStringLiteral("-queued.png")));
    }
    CHECK(homeAction->property("toneferryAccent").toBool());
    CHECK_FALSE(button("openLocalFile")->property("toneferryAccent").toBool());
    homeAction->click();
    REQUIRE(pages->currentIndex() == 1);
    CHECK(device.writes_ == 0);
    button("playQueuedItem")->click();
    const auto& state{playback.state().snapshot_};
    REQUIRE(wait_for([&] { return state.state_ == Playing; }));
    const auto item{state.queue_.playbackItem_};
    const auto db{open_queue_probe(directory)};
    auto*      list{widget(std::type_identity<QListWidget>{}, "localFavorites")};
    auto*      favorite{button("addLocalFavorite")};
    auto*      enqueue{button("enqueueLocalFavorite")};
    auto*      play{button("playLocalFavorite")};
    auto*      replace{button("reselectLocalFavorite")};
    auto*      history{widget(std::type_identity<QCheckBox>{}, "recordPlayHistory")};
    auto*      recent{widget(std::type_identity<fluent::collections::ListView>{}, "homeRecentPlays")};
    pages->setCurrentIndex(2);
    REQUIRE(wait_for([&] { return favorite->isEnabled(); }));
    auto* search{widget(std::type_identity<QLineEdit>{}, "desktopSearch")};
    auto* suggestions{search->property("suggestionModel").value<QAbstractItemModel*>()};
    REQUIRE(suggestions);
    QTest::keyClicks(search, "original");
    REQUIRE(wait_for([&] { return suggestions->rowCount() > 0; }));
    const auto hasFavorite{[&] {
        for (int i{}; i < suggestions->rowCount(); ++i)
            if (suggestions->index(i, 0).data().toString().contains(QStringLiteral("Favorites")))
                return true;
        return false;
    }};
    CHECK_FALSE(hasFavorite());
    auto* rail{widget(std::type_identity<QFrame>{}, "workspaceNavigation")};
    auto* slide{rail->findChild<QAbstractAnimation*>("routeSelectionMotion")};
    REQUIRE(slide);
    if (slide->state() == QAbstractAnimation::Running)
        slide->setCurrentTime(slide->duration());
    auto*      fade{widget(std::type_identity<QAbstractAnimation>{}, "libraryFavoritesFade")};
    QSignalSpy transitions{fade, &QAbstractAnimation::stateChanged};
    const bool disabled{GENERATE(false, true)};
    auto&      policy{fluent::MotionPolicy::instance()};
    if (disabled)
        policy.setMode(fluent::MotionPolicy::Mode::Disabled);
    window->activateWindow();
    REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
    favorite->setFocus();
    REQUIRE(window->focusWidget() == favorite);
    favorite->click();
    REQUIRE(wait_for([&] { return list->count() == 1 && history->isEnabled(); }));
    CHECK(hasFavorite());
    CHECK_FALSE(favorite->isEnabled());
    CHECK(window->focusWidget() == history);
    if (disabled)
    {
        CHECK(transitions.isEmpty());
        REQUIRE(list->viewport()->graphicsEffect());
        CHECK_FALSE(list->viewport()->graphicsEffect()->isEnabled());
        policy.setMode(fluent::MotionPolicy::Mode::Full);
        REQUIRE(shell.shutdown());
        return;
    }
    REQUIRE(fade->state() == QAbstractAnimation::Running);
    CHECK(fade->duration() == 150);
    fade->setCurrentTime(75);
    auto* opacity{qobject_cast<QGraphicsOpacityEffect*>(list->viewport()->graphicsEffect())};
    REQUIRE(opacity);
    CHECK(opacity->isEnabled());
    CHECK(opacity->opacity() > 0.);
    CHECK(opacity->opacity() < 1.);
    if (const auto path{qEnvironmentVariable("TONEFERRY_TEST_LIBRARY_CAPTURE")}; !path.isEmpty())
        REQUIRE(window->grab().save(path + QStringLiteral("-first.png")));
    pages->setCurrentIndex(0);
    CHECK(fade->state() == QAbstractAnimation::Stopped);
    CHECK_FALSE(opacity->isEnabled());
    REQUIRE(wait_for([&] { return recent->isVisible() && recent->model()->rowCount() == 1; }));
    const auto checkRecent{[&](QAbstractItemView& view) {
        if (slide->state() == QAbstractAnimation::Running)
            slide->setCurrentTime(slide->duration());
        REQUIRE(view.model()->rowCount() == 1);
        const auto row{view.visualRect(view.model()->index(0, 0)).center()};
        auto*      viewport{view.viewport()};
        REQUIRE(viewport->rect().contains(row));
        /* en: Selection must never start playback. zh_CN: 选中不得触发播放。 */
        view.setFocus(Qt::TabFocusReason);
        REQUIRE(view.hasFocus());
        QTest::keyClick(&view, Qt::Key_Home);
        REQUIRE(view.currentIndex() == view.model()->index(0, 0));
        QTest::keyClick(&view, Qt::Key_Return);
        CHECK(view.selectionModel()->isSelected(view.currentIndex()));
        CHECK(state.queue_.playbackItem_ == item);
        CHECK(device.starts_ == 1);
        QTest::keyClick(&view, Qt::Key_Tab);
        auto* next{window->focusWidget()};
        REQUIRE(next);
        REQUIRE(next != &view);
        QTest::keyClick(next, Qt::Key_Tab, Qt::ShiftModifier);
        REQUIRE(view.hasFocus());
        CHECK(view.selectionModel()->isSelected(view.currentIndex()));
        QTest::mouseMove(viewport, row);
        QTest::mousePress(viewport, Qt::LeftButton, Qt::NoModifier, row);
        QTest::mouseRelease(viewport, Qt::LeftButton, Qt::NoModifier, QPoint{-2, -2});
        CHECK(view.selectionModel()->isSelected(view.currentIndex()));
        QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier, row);
        QTest::mouseMove(viewport, QPoint{-2, -2});
        CHECK(view.selectionModel()->isSelected(view.currentIndex()));
        CHECK(window->focusWidget() == &view);
        CHECK(device.starts_ == 1);
        if (const auto path{qEnvironmentVariable("TONEFERRY_TEST_RECENT_CAPTURE")}; !path.isEmpty())
            REQUIRE(window->grab().save(path + view.objectName() + ".png"));
    }};
    checkRecent(*recent);
    CHECK(homeAction->isHidden());
    CHECK(button("openLocalFile")->property("toneferryAccent").toBool());
    REQUIRE(viewQueue->isVisible());
    QTest::keyClick(recent, Qt::Key_Tab, Qt::ShiftModifier);
    REQUIRE(viewQueue->hasFocus());
    QTest::keyClick(viewQueue, Qt::Key_Space);
    REQUIRE(pages->currentIndex() == 1);
    CHECK(state.queue_.playbackItem_ == item);
    CHECK(device.starts_ == 1);
    pages->setCurrentIndex(2);
    REQUIRE(wait_for([&] { return list->count() == 1 && history->isEnabled(); }));
    CHECK(transitions.count() == 2);
    checkRecent(*widget(std::type_identity<fluent::collections::ListView>{}, "localRecentPlays"));
    history->click();
    REQUIRE(wait_for([&] { return history->isEnabled() && !history->isChecked(); }));
    CHECK(transitions.count() == 2);
    CHECK(suggestions->rowCount() == 0);

    /* en: Block the Database lane before two route reads, then leave Favorites before its receipt.
     * zh_CN: 在两次路由读取前阻塞 Database 域，并在收藏页回执前切离。 */
    REQUIRE(sqlite3_exec(db.get(), "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK);
    const auto unlock{[&] { return sqlite3_exec(db.get(), "ROLLBACK", nullptr, nullptr, nullptr); }};
    const auto pending{session.set_font_scale(125, [](auto) {})};
    pages->setCurrentIndex(0);
    pages->setCurrentIndex(2);
    pages->setCurrentIndex(1);
    REQUIRE(unlock() == SQLITE_OK);
    REQUIRE(pending);
    pages->setCurrentIndex(0);
    auto* progress{widget(std::type_identity<QSlider>{}, "playbackProgress")};
    progress->setFocus();
    REQUIRE(window->focusWidget() == progress);
    REQUIRE(session.load_local_library([&](auto&& result) noexcept { routesSettled = result.has_value(); }));
    REQUIRE(wait_for([&] { return routesSettled && session.font_scale() == 125; }));
    CHECK(pages->currentIndex() == 0);
    CHECK(window->focusWidget() == progress);
    CHECK_FALSE(recent->isVisible());
    CHECK_FALSE(viewQueue->isVisible());
    CHECK(list->count() == 0);
    CHECK(state.queue_.playbackItem_ == item);
    CHECK(state.state_ == Playing);
    CHECK(device.starts_ == 1);

    pages->setCurrentIndex(2);
    REQUIRE(wait_for([&] { return list->count() == 1; }));
    list->setCurrentRow(0);
    REQUIRE(enqueue->isEnabled());
    enqueue->click();
    REQUIRE(wait_for([&] { return session.queue().size() == 2 && !state.queue_.pending_; }));
    CHECK(state.queue_.playbackItem_ == item);
    CHECK(device.starts_ == 1);
    REQUIRE(has_queue_row(db.get(), "SELECT 1 WHERE (SELECT count(DISTINCT track_id) FROM queue_items)=1"));
    button("stopPlayback")->click();
    REQUIRE(wait_for([&] { return state.state_ == Stopped && replace->isEnabled(); }));
    std::filesystem::rename(original, moved);
    play->click();
    const auto* feedback{widget(std::type_identity<QLabel>{}, "queueStatus")};
    REQUIRE(wait_for([&] { return feedback->text().contains(QStringLiteral("replacement file")); }));
    CHECK(list->count() == 1);
    CHECK(session.queue().size() == 2);
    CHECK(device.starts_ == 1);
    REQUIRE(select_file(*replace, {}));
    CHECK_FALSE(state.queue_.pending_);
    CHECK(has_queue_row(db.get(), "SELECT 1 WHERE (SELECT count(*) FROM track_sources)=1"));
    REQUIRE(select_file(*replace, QString::fromStdString(moved.string())));
    REQUIRE(wait_for([&] {
        return has_queue_row(db.get(), "SELECT 1 WHERE (SELECT count(*) FROM track_sources)=2") &&
               !state.queue_.pending_;
    }));
    CHECK(device.starts_ == 1);
    CHECK(list->count() == 1);
    CHECK(state.queue_.playbackItem_ == item);
    CHECK(has_queue_row(db.get(), "SELECT 1 WHERE (SELECT count(DISTINCT selected_source_id) FROM queue_items)=1"));
    play->click();
    REQUIRE(wait_for([&] { return state.state_ == Playing && device.starts_ == 2; }));
    CHECK(state.queue_.playbackItem_ != item);
    CHECK(has_queue_row(db.get(),
                        "SELECT 1 WHERE (SELECT count(*) FROM tracks)=1 AND (SELECT count(*) FROM queue_items)=3"));
    REQUIRE(shell.shutdown());
}

void run_library_phases(const QTemporaryDir& directory, std::initializer_list<QString> phases)
{
    REQUIRE(directory.isValid());
    for (const auto& phase : phases)
    {
        QProcess child;
        auto     env{QProcessEnvironment::systemEnvironment()};
        env.insert(QStringLiteral("TONEFERRY_LIBRARY_PROFILE"), directory.path());
        env.insert(QStringLiteral("TONEFERRY_LIBRARY_PHASE"), phase);
        child.setProcessEnvironment(env);
        child.setProcessChannelMode(QProcess::MergedChannels);
        child.start(QCoreApplication::applicationFilePath(), {QStringLiteral("[local-library-child]")});
        const bool finished{child.waitForFinished(10000)};
        INFO(phase.toStdString());
        INFO(child.readAll().toStdString());
        REQUIRE(finished);
        REQUIRE(child.exitStatus() == QProcess::NormalExit);
        REQUIRE(child.exitCode() == 0);
    }
}

TEST_CASE("desktop library restores favorites and applies playback history privacy", "[desktop-local-library]")
{
    const QTemporaryDir directory;
    run_library_phases(directory, {QStringLiteral("write"), QStringLiteral("reopen"), QStringLiteral("shutdown")});
}

TEST_CASE("RAL-DB-03 history follows playback and favorite removal survives restart", "[.][ral-db-03]")
{
    const std::filesystem::path root{qgetenv("TONEFERRY_RAL_DATASET").toStdString()};
    REQUIRE_FALSE(root.empty());
    const QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const std::filesystem::path profile{directory.path().toStdString()};
    REQUIRE(std::filesystem::copy_file(root / "audio/flac/samplelib-3s.flac", profile / "A.flac"));
    REQUIRE(std::filesystem::copy_file(root / "audio/flac/samplelib-6s.flac", profile / "B.flac"));
    run_library_phases(directory, {QStringLiteral("history-play"), QStringLiteral("history-remove"),
                                   QStringLiteral("history-private")});
}

TEST_CASE("local library restart child", "[.][local-library-child]")
{
    const std::filesystem::path profile{qgetenv("TONEFERRY_LIBRARY_PROFILE").toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(profile)};
    REQUIRE(lock);
    const auto                phase{qgetenv("TONEFERRY_LIBRARY_PHASE")};
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    const bool                historyScenario{phase.startsWith("history-")};
    device.manualDrain_ = historyScenario;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       profile};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    if (phase == "shutdown")
    {
        device.manualDrain_    = true;
        device.blockFromFrame_ = 0;
        device.block_          = true;
        REQUIRE(session.play_restored_from_start());
        REQUIRE(wait_for([&] {
            static_cast<void>(session.poll());
            return device.writes_ > 0;
        }));
        const auto db{open_queue_probe(profile)};
        REQUIRE(sqlite3_exec(db.get(), "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK);
        REQUIRE(session.set_font_scale(125, [](auto) {}));
        device.block_ = false;
        REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Playing; }));
        REQUIRE_FALSE(has_queue_row(db.get(), "SELECT 1 FROM play_history"));
        /* en: Hold the competing writer until audio observes shutdown and the queued history task is cancelled.
         * zh_CN: 持有竞争写锁，直到音频收到关停请求，排队的历史任务已被取消。 */
        int          unlockCode{};
        std::jthread unlock{[&](std::stop_token stop) {
            while (!device.stopAttempts_ && !stop.stop_requested())
                std::this_thread::sleep_for(2ms);
            unlockCode = sqlite3_exec(db.get(), "ROLLBACK", nullptr, nullptr, nullptr);
        }};
        const auto   stopped{shell.shutdown()};
        unlock.request_stop();
        unlock.join();
        REQUIRE(stopped);
        REQUIRE(unlockCode == SQLITE_OK);
        CHECK(has_queue_row(db.get(), "SELECT 1 WHERE (SELECT count(*) FROM play_history)=1"));
        return;
    }
    auto* window{playback_window()};
    REQUIRE(window);
    auto* pages{window->findChild<QTabWidget*>(QStringLiteral("localRoutes"))};
    REQUIRE(pages);
    auto* library{window->findChild<QWidget*>(QStringLiteral("localFavoritesPage"))};
    REQUIRE(library);
    auto* openLibrary{window->findChild<QPushButton*>(QStringLiteral("openLocalLibrary"))};
    auto* openFile{window->findChild<QPushButton*>(QStringLiteral("openLocalFile"))};
    auto* playSample{window->findChild<QAction*>(QStringLiteral("temporarySample"))};
    auto* addFavorite{library->findChild<QPushButton*>(QStringLiteral("addLocalFavorite"))};
    auto* removeFavorite{library->findChild<QPushButton*>(QStringLiteral("removeLocalFavorite"))};
    auto* favorites{library->findChild<QListWidget*>(QStringLiteral("localFavorites"))};
    auto* heading{library->findChild<fluent::textfields::Label*>("favoritesHeading")};
    auto* empty{library->findChild<fluent::textfields::Label*>("favoritesEmpty")};
    auto* hint{library->findChild<fluent::textfields::Label*>("favoritesHint")};
    REQUIRE((heading && empty && hint));
    auto* recent{library->findChild<fluent::collections::ListView*>(QStringLiteral("localRecentPlays"))};
    auto* record{library->findChild<QCheckBox*>(QStringLiteral("recordPlayHistory"))};
    auto* clear{library->findChild<QPushButton*>(QStringLiteral("clearPlayHistory"))};
    REQUIRE((openLibrary && openFile && playSample && addFavorite && removeFavorite && favorites && recent && record &&
             clear));

    if (historyScenario)
    {
        using enum arch::LocalPlaybackState;
        auto* home{window->findChild<fluent::collections::ListView*>("homeRecentPlays")};
        REQUIRE(home);
        const auto  db{open_queue_probe(profile)};
        const auto& state{playback.state().snapshot_};
        const auto  showLibrary = [&] {
            openLibrary->click();
            REQUIRE(wait_for([&] { return library->isVisible() && record->isEnabled(); }));
        };
        const auto historyCount = [&](int count) {
            const auto sql{"SELECT 1 WHERE (SELECT count(*) FROM play_history)=" + std::to_string(count)};
            CHECK(has_queue_row(db.get(), sql.c_str()));
        };
        if (phase == "history-play")
        {
            using enum tone_ferry::core::application::QueueInsertion;
            const auto enqueue = [&](const char* name, std::size_t size) {
                REQUIRE(session.queue_file(profile / name, name, Append));
                shell.media_command_accepted(false);
                REQUIRE(wait_for([&] { return !state.queue_.pending_ && session.queue().size() == size; }));
            };
            enqueue("A.flac", 1);
            historyCount(0);
            CHECK(device.starts_ == 0);
            CHECK(home->model()->rowCount() == 0);
            enqueue("B.flac", 2);
            const auto rows{session.queue()};
            /* en: Reuse the same A queue identity. Each real start must add a history row,
               while an enqueue alone must not count as a play.
               zh_CN: 两次播放复用同一个 A 队列项。每次实际起播须新增历史，单纯入队不计作播放。 */
            int count{};
            for (const auto index : {0, 1, 0})
            {
                REQUIRE(session.play_queued(rows[index].id_));
                shell.media_command_accepted(false);
                ++count;
                REQUIRE(wait_for([&] {
                    return state.state_ == Playing && state.queue_.playbackItem_ == rows[index].id_ &&
                           home->model()->rowCount() == std::min(count, 2) &&
                           home->model()->index(0, 0).data().toString() == QString::fromStdString(rows[index].title_);
                }));
                CHECK(home->model()->index(0, 0).data().toString() == QString::fromStdString(rows[index].title_));
                historyCount(count);
            }
            CHECK(device.starts_ == 3);
            showLibrary();
            REQUIRE(addFavorite->isEnabled());
            addFavorite->click();
            REQUIRE(wait_for([&] { return favorites->count() == 1 && record->isEnabled(); }));
            CHECK(favorites->item(0)->text() == QStringLiteral("A.flac"));
        }
        else
        {
            REQUIRE(state.state_ == Paused);
            CHECK(device.starts_ == 0);
            REQUIRE(wait_for([&] { return home->isVisible() && home->model()->rowCount() == 2; }));
            CHECK(home->model()->index(0, 0).data().toString() == QStringLiteral("A.flac"));
            CHECK(home->model()->index(1, 0).data().toString() == QStringLiteral("B.flac"));

            showLibrary();
            REQUIRE(record->isChecked());
            if (phase == "history-remove")
            {
                REQUIRE(favorites->count() == 1);
                REQUIRE(favorites->item(0)->text() == QStringLiteral("A.flac"));
                favorites->setCurrentRow(0);
                REQUIRE(removeFavorite->isEnabled());
                removeFavorite->click();
                REQUIRE(wait_for([&] { return favorites->count() == 0 && record->isEnabled(); }));
            }
            else
            {
                REQUIRE(favorites->count() == 0);
                CHECK_FALSE(has_queue_row(db.get(), "SELECT 1 FROM favorites"));
                QTest::keyClick(record, Qt::Key_Space);
                REQUIRE(wait_for([&] { return record->isEnabled() && !record->isChecked(); }));
                pages->setCurrentIndex(0);
                REQUIRE(wait_for([&] { return home->model()->rowCount() == 0 && !home->isVisible(); }));
                REQUIRE(session.play_restored_from_start());
                shell.media_command_accepted(false);
                REQUIRE(wait_for([&] { return state.state_ == Playing && device.starts_ == 1; }));
                CHECK_FALSE(home->isVisible());
                CHECK(home->model()->rowCount() == 0);
            }
        }
        REQUIRE(shell.shutdown());
        historyCount(3);
        return;
    }

    if (phase == "write")
    {
        playSample->trigger();
        REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Finished; }));
        QTest::mouseClick(openLibrary, Qt::LeftButton);
        REQUIRE(wait_for([&] { return library->isVisible() && record->isEnabled(); }));
        CHECK(recent->model()->rowCount() == 0);
        CHECK_FALSE(addFavorite->isEnabled());
        CHECK(heading->text().contains(QStringLiteral("(0)")));
        CHECK(empty->isVisible());
        CHECK(hint->isVisible());
        CHECK_FALSE(favorites->isVisible());
        CHECK_FALSE(removeFavorite->isVisible());
        pages->setCurrentIndex(0);

        REQUIRE(select_file(*openFile, QString::fromUtf8(TONE_FERRY_SAMPLE)));
        REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Finished; }));
        QTest::mouseClick(openLibrary, Qt::LeftButton);
        REQUIRE(wait_for([&] { return library->isVisible() && addFavorite->isEnabled(); }));
        REQUIRE(recent->model()->rowCount() == 1);
        CHECK(empty->isVisible());
        CHECK_FALSE(hint->isVisible());
        QTest::mouseClick(addFavorite, Qt::LeftButton);
        REQUIRE(wait_for([&] { return favorites->count() == 1 && record->isEnabled(); }));
        CHECK(heading->text().contains(QStringLiteral("(1)")));
        CHECK_FALSE(empty->isVisible());
        CHECK(favorites->isVisible());
        CHECK(removeFavorite->isVisible());
        CHECK(favorites->item(0)->text() == recent->model()->index(0, 0).data().toString());
        CHECK_FALSE(addFavorite->isEnabled());
        REQUIRE(record->isChecked());
        QTest::keyClick(record, Qt::Key_Space);
        REQUIRE(wait_for([&] { return record->isEnabled() && !record->isChecked(); }));
        CHECK_FALSE(recent->isVisible());
    }
    else
    {
        CHECK(session.poll().state_ == arch::LocalPlaybackState::Paused);
        CHECK(device.starts_ == 0);
        QTest::mouseClick(openLibrary, Qt::LeftButton);
        REQUIRE(wait_for([&] { return library->isVisible() && record->isEnabled(); }));
        REQUIRE(favorites->count() == 1);
        CHECK_FALSE(record->isChecked());
        pages->setCurrentIndex(0);
        REQUIRE(session.play_restored_from_start());
        REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Finished; }));
        QTest::mouseClick(openLibrary, Qt::LeftButton);
        REQUIRE(wait_for([&] { return library->isVisible() && record->isEnabled(); }));
        CHECK(recent->model()->rowCount() == 1);

        favorites->setCurrentRow(0);
        REQUIRE(removeFavorite->isEnabled());
        QTest::mouseClick(clear, Qt::LeftButton);
        using Dialog = fluent::dialogs_flyouts::ContentDialog;
        auto* confirmation{window->findChild<Dialog*>("historyConfirmation")};
        REQUIRE(confirmation);
        REQUIRE(confirmation->defaultButton() == Dialog::Close);
        REQUIRE(wait_for([&] { return confirmation->isVisible() && confirmation->focusWidget(); }));
        auto* cancel{qobject_cast<QPushButton*>(confirmation->focusWidget())};
        REQUIRE(cancel);
        REQUIRE(cancel->text() == confirmation->closeButtonText());
        QTest::keyClick(cancel, Qt::Key_Return);
        REQUIRE(wait_for([&] { return !window->findChild<Dialog*>("historyConfirmation"); }));
        CHECK(recent->model()->rowCount() == 1);
        QTest::mouseClick(clear, Qt::LeftButton);
        confirmation = window->findChild<Dialog*>("historyConfirmation");
        REQUIRE(confirmation);
        QTest::keyClick(confirmation, Qt::Key_Escape);
        REQUIRE(wait_for([&] { return !window->findChild<Dialog*>("historyConfirmation"); }));
        CHECK(recent->model()->rowCount() == 1);
        QTest::mouseClick(clear, Qt::LeftButton);
        confirmation = window->findChild<Dialog*>("historyConfirmation");
        REQUIRE(confirmation);
        clear->click();
        REQUIRE(window->findChildren<Dialog*>("historyConfirmation").size() == 1);
        QPushButton* accept{};
        for (auto* button : confirmation->findChildren<QPushButton*>())
            if (button->text() == confirmation->primaryButtonText())
                accept = button;
        REQUIRE(accept);
        REQUIRE(wait_for([&] { return accept->isVisible() && accept->isEnabled(); }));
        QTest::mouseClick(accept, Qt::LeftButton);
        REQUIRE(wait_for([&] { return !clear->isEnabled() && record->isEnabled(); }));
        CHECK(recent->model()->rowCount() == 0);
        REQUIRE(favorites->count() == 1);
        CHECK(favorites->currentRow() == 0);
        REQUIRE(removeFavorite->isEnabled());
        QTest::mouseClick(removeFavorite, Qt::LeftButton);
        REQUIRE(wait_for([&] { return favorites->count() == 0 && record->isEnabled(); }));
        CHECK(empty->isVisible());
        CHECK(favorites->currentRow() == -1);
        CHECK_FALSE(removeFavorite->isVisible());
        const auto db{open_queue_probe(profile)};
        CHECK(has_queue_row(db.get(), "SELECT 1 FROM queue_state WHERE current_item_id IS NOT NULL"));
        QTest::keyClick(record, Qt::Key_Space);
        REQUIRE(wait_for([&] { return record->isEnabled() && record->isChecked(); }));
    }
    REQUIRE(shell.shutdown());
}

TEST_CASE("desktop global font size survives restart but lyrics size resets", "[desktop-settings]")
{
    const QTemporaryDir directory;
    REQUIRE(directory.isValid());
    for (const auto& phase : {QStringLiteral("write"), QStringLiteral("audio-open-failure"), QStringLiteral("reopen")})
    {
        QProcess child;
        auto     env{QProcessEnvironment::systemEnvironment()};
        env.insert(QStringLiteral("TONEFERRY_SCALE_PROFILE"), directory.path());
        env.insert(QStringLiteral("TONEFERRY_SCALE_PHASE"), phase);
        child.setProcessEnvironment(env);
        child.setProcessChannelMode(QProcess::MergedChannels);
        child.start(QCoreApplication::applicationFilePath(), {QStringLiteral("font scale persistence child")});
        REQUIRE(child.waitForFinished(5000));
        INFO(child.readAll().toStdString());
        REQUIRE(child.exitStatus() == QProcess::NormalExit);
        REQUIRE(child.exitCode() == 0);
    }
}

TEST_CASE("font scale persistence child", "[.][settings-child]")
{
    const auto profile{std::filesystem::path{qgetenv("TONEFERRY_SCALE_PROFILE").toStdString()}};
    const auto lock{arch::InstanceLock::acquire(profile)};
    REQUIRE(lock);
    const auto                phase{qgetenv("TONEFERRY_SCALE_PHASE")};
    const bool                restart{phase == "reopen"};
    const fixture::FixtureKey key{1};
    {
        auto output{std::make_unique<audio::test::MockAudioOutput>(1024, std::vector<std::size_t>{})};
        if (phase == "audio-open-failure")
            output->set_devices({});
        arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                           profile};
        desktop::PlaybackViewModel playback{session};
        desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
        auto*                      window{playback_window()};
        REQUIRE(window);
        const auto original{window->font()};
        REQUIRE_FALSE(session.font_scale().has_value());
        const auto started{shell.start()};
        auto*      combo{window->findChild<QComboBox*>(QStringLiteral("settingsFontScale"))};
        auto*      sample{window->findChild<QPushButton*>(QStringLiteral("openLocalFile"))};
        REQUIRE(combo);
        REQUIRE(sample);
        if (phase == "audio-open-failure")
        {
            REQUIRE_FALSE(started);
            REQUIRE(started.error().code_ == domain::ErrorCode::AudioDeviceUnavailable);
            const auto* status{window->findChild<QLabel*>(QStringLiteral("playbackStatus"))};
            REQUIRE(status);
            REQUIRE(status->isVisible());
            CHECK(status->text().contains(QStringLiteral("Audio output is unavailable")));
            if (original.pixelSize() > 0)
                CHECK(status->font().pixelSize() == original.pixelSize() * 2);
            else
                CHECK(qFuzzyCompare(status->font().pointSizeF(), original.pointSizeF() * 2));
            CHECK(combo->isEnabled());
            CHECK(session.font_scale() == 200);
            const auto edit{session.set_font_scale(100, [](auto) {})};
            REQUIRE_FALSE(edit);
            CHECK(edit.error().code_ == domain::ErrorCode::InvalidState);
            REQUIRE(shell.shutdown());
            CHECK_FALSE(session.font_scale().has_value());
            return;
        }
        REQUIRE(started);
        window->findChild<QTabWidget*>("localRoutes")
            ->setCurrentWidget(window->findChild<QWidget*>("localSettingsPage"));
        REQUIRE(combo->isVisible());
        REQUIRE(combo->isEnabled());
        CHECK((combo->focusPolicy() & Qt::TabFocus) != 0);
        CHECK_FALSE(combo->accessibleName().isEmpty());
        REQUIRE(combo->count() == 5);
        for (int index{}; index < combo->count(); ++index)
        {
            CHECK(combo->itemText(index) == QStringLiteral("%1%").arg(100 + 25 * index));
        }
        const auto check_size = [&](int percent) {
            REQUIRE(combo->currentData().toInt() == percent);
            CHECK(qFuzzyCompare(fluent::ThemeRegistry::instance().fontScale(), percent / 100.0));
            if (original.pixelSize() > 0)
            {
                CHECK(sample->font().pixelSize() == qRound(original.pixelSize() * percent / 100.0));
            }
            else
            {
                CHECK(qFuzzyCompare(sample->font().pointSizeF(), original.pointSizeF() * percent / 100.0));
            }
        };
        check_size(restart ? 200 : 100);
        auto* lyricsSize{window->findChild<QComboBox*>(QStringLiteral("fullscreenLyricsSize"))};
        REQUIRE(lyricsSize);
        CHECK(lyricsSize->currentText() == QStringLiteral("Medium"));
        using Theme = domain::AppearanceTheme;
        auto* theme{window->findChild<QPushButton*>(QStringLiteral("desktopTheme"))};
        auto* menu{window->findChild<QMenu*>(QStringLiteral("themeMenu"))};
        REQUIRE(menu);
        REQUIRE(menu->actions().size() == 4);
        auto* choices{window->findChild<QButtonGroup*>(QStringLiteral("settingsThemeChoices"))};
        REQUIRE(theme);
        REQUIRE(choices);
        const auto check_theme{[&](Theme expected) {
            const auto appearance{session.appearance()};
            REQUIRE(appearance);
            CHECK(appearance->theme_ == expected);
            CHECK(menu->actions().at(static_cast<int>(expected))->isChecked());
            CHECK(choices->checkedId() == static_cast<int>(expected));
        }};
        check_theme(restart ? Theme::Dark : Theme::System);
        auto* accessibility{window->findChild<QWidget*>(QStringLiteral("settingsAccessibilityMode"))};
        REQUIRE(accessibility);
        CHECK(accessibility->property("isOn").toBool() == restart);
        using Motion = domain::ReducedMotion;
        auto* motion{window->findChild<fluent::basicinput::ToggleSwitch*>(QStringLiteral("settingsAnimations"))};
        auto* reduce{window->findChild<fluent::basicinput::Button*>(QStringLiteral("fullscreenReduceMotion"))};
        REQUIRE(motion);
        REQUIRE(reduce);
        const auto check_motion{[&](Motion expected) {
            REQUIRE(session.appearance());
            CHECK(session.appearance()->motion_ == expected);
            CHECK(motion->isOn() == (expected == Motion::Off));
            CHECK(reduce->isChecked() == (expected == Motion::On));
            if (expected != Motion::System)
                CHECK(
                    fluent::MotionPolicy::instance().mode() ==
                    (expected == Motion::On ? fluent::MotionPolicy::Mode::Disabled : fluent::MotionPolicy::Mode::Full));
        }};
        check_motion(Motion::Off);
        if (!restart)
        {
            window->activateWindow();
            combo->setFocus(Qt::TabFocusReason);
            REQUIRE(wait_for([&] { return combo->hasFocus(); }));
            for (const auto& [keyCode, percent] : {
                     std::pair{Qt::Key_Down, 125},
                     std::pair{Qt::Key_End,  200}
            })
            {
                QTest::keyClick(combo, keyCode);
                REQUIRE(wait_for([&] { return session.font_scale() == percent && combo->isEnabled(); }));
                check_size(percent);
                REQUIRE(combo->hasFocus());
            }
            lyricsSize->setCurrentIndex(2);
            REQUIRE(lyricsSize->currentText() == QStringLiteral("Large"));

            auto* pages{window->findChild<QTabWidget*>(QStringLiteral("localRoutes"))};
            auto* settings{window->findChild<QWidget*>(QStringLiteral("localSettingsPage"))};
            auto* expand{window->findChild<QPushButton*>(QStringLiteral("openFullscreenPlayback"))};
            auto* status{window->findChild<QLabel*>(QStringLiteral("playbackStatus"))};
            REQUIRE((pages && settings && expand && status));
            theme->setFocus();
            REQUIRE(wait_for([&] { return theme->hasFocus(); }));
            QTest::keyClick(theme, Qt::Key_Space);
            REQUIRE(wait_for([&] { return menu->isVisible(); }));
            QTest::keyClick(menu, Qt::Key_Down);
            QTest::keyClick(menu, Qt::Key_Return);
            REQUIRE_FALSE(menu->isVisible());
            check_theme(Theme::System);
            REQUIRE(wait_for([&] { return choices->checkedId() == static_cast<int>(Theme::Light); }));
            check_theme(Theme::Light);
            pages->setCurrentWidget(settings);
            auto* dark{choices->button(static_cast<int>(Theme::Dark))};
            REQUIRE(dark);
            REQUIRE(dark->isVisible());
            dark->click();
            check_theme(Theme::Light);
            REQUIRE(wait_for([&] { return menu->actions().at(static_cast<int>(Theme::Dark))->isChecked(); }));
            check_theme(Theme::Dark);
            REQUIRE(motion->isVisible());
            window->activateWindow();
            motion->setFocus();
            REQUIRE(wait_for([&] { return motion->hasFocus(); }));
            QTest::keyClick(motion, Qt::Key_Space);
            check_motion(Motion::Off);
            REQUIRE(wait_for([&] { return reduce->isChecked(); }));
            check_motion(Motion::On);
            expand->click();
            REQUIRE(reduce->isVisible());
            QTest::keyClick(reduce, Qt::Key_Space);
            check_motion(Motion::On);
            REQUIRE(wait_for([&] { return !reduce->isChecked(); }));
            check_motion(Motion::Off);

            /* en: Remove the injected trigger before restart to restore the expected schema.
             * zh_CN: 重启前移除注入的触发器，恢复预期的数据库结构。 */
            const auto db{open_queue_probe(profile)};
            REQUIRE(sqlite3_exec(db.get(),
                                 "CREATE TRIGGER reject_motion BEFORE UPDATE ON settings "
                                 "WHEN NEW.key='appearance.reduceMotion' BEGIN SELECT RAISE(ABORT,'test'); END;",
                                 nullptr, nullptr, nullptr) == SQLITE_OK);
            QTest::keyClick(reduce, Qt::Key_Space);
            REQUIRE(wait_for([&] { return status->text().contains(QStringLiteral("could not be saved")); }));
            check_motion(Motion::Off);

            /* en: Reject the second row of the appearance transaction after the theme row was written.
             * zh_CN: 在主题行写入后拒绝外观事务的第二行，验证重启时主题也已回滚。 */
            auto* back{window->findChild<QPushButton*>(QStringLiteral("closeFullscreenPlayback"))};
            auto* feedback{window->findChild<QLabel*>(QStringLiteral("settingsAppearanceStatus"))};
            auto* contrast{choices->button(static_cast<int>(Theme::HighContrast))};
            REQUIRE((back && feedback && contrast));
            back->click();
            REQUIRE(contrast->isVisible());
            motion->setFocus();
            QTest::keyClick(motion, Qt::Key_Space);
            CHECK_FALSE(motion->isEnabled());
            check_motion(Motion::Off);
            REQUIRE(wait_for([&] {
                return motion->isEnabled() && feedback->text().contains(QStringLiteral("could not be saved"));
            }));
            check_motion(Motion::Off);
            contrast->click();
            REQUIRE(feedback->text().contains(QStringLiteral("Saving")));
            check_theme(Theme::Dark);
            REQUIRE(wait_for([&] { return feedback->text().contains(QStringLiteral("could not be saved")); }));
            CHECK(feedback->isVisible());
            check_theme(Theme::Dark);
            check_motion(Motion::Off);
            accessibility->setFocus();
            QTest::keyClick(accessibility, Qt::Key_Space);
            REQUIRE(feedback->text().contains(QStringLiteral("Saving")));
            REQUIRE(wait_for([&] { return feedback->text().contains(QStringLiteral("could not be saved")); }));
            CHECK_FALSE(accessibility->property("isOn").toBool());
            REQUIRE(sqlite3_exec(db.get(), "DROP TRIGGER reject_motion", nullptr, nullptr, nullptr) == SQLITE_OK);
            QTest::keyClick(accessibility, Qt::Key_Space);
            REQUIRE(wait_for([&] { return accessibility->property("isOn").toBool(); }));
        }
        else
        {
            /* en: Close before the next event-loop turn; shutdown may deliver an accepted save inline.
             * zh_CN: 在下一轮事件循环前关窗；关停期间可能同步交付已受理的保存回调。
             */
            QTest::keyClick(combo, Qt::Key_Up);
            REQUIRE(window->close());
            QApplication::processEvents();
            CHECK_FALSE(combo->isEnabled());
        }
        REQUIRE(shell.shutdown());
    }
}

TEST_CASE("theme popup reopens on the chosen theme and returns focus on Escape", "[desktop-settings][theme-popup]")
{
    const QTemporaryDir directory;
    REQUIRE(directory.isValid());
    arch::LocalPlaybackSession session{
        TONE_FERRY_WORKER, {}, std::nullopt, std::make_unique<RecordingOutput>(), directory.path().toStdString()};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE_FALSE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    auto* skin{window->findChild<QPushButton*>("desktopTheme")};
    auto* menu{window->findChild<QMenu*>("themeMenu")};
    REQUIRE((skin && menu));
    REQUIRE(QTest::qWaitForWindowExposed(window));
    REQUIRE(QTest::qWaitForWindowFocused(window));
    skin->setFocus();
    QTest::keyClick(skin, Qt::Key_Space);
    REQUIRE(wait_for([&] { return menu->isVisible(); }));
    CHECK(menu->grab().toImage().pixelColor(menu->rect().center() * menu->devicePixelRatioF()).alpha() == 255);
    REQUIRE(menu->window() == window);
    REQUIRE(menu->isVisible());
    REQUIRE(menu->actions().size() == 4);
    CHECK(menu->activeAction() == menu->actions().first());
    QTest::keyClick(menu, Qt::Key_Down);
    QTest::keyClick(menu, Qt::Key_Return);
    REQUIRE(wait_for([&] { return !menu->isVisible(); }));
    REQUIRE(menu->actions().at(1)->isChecked());
    REQUIRE(QTest::qWaitForWindowFocused(window));
    QTest::keyClick(skin, Qt::Key_Space);
    REQUIRE(wait_for([&] { return menu->isVisible(); }));
    CHECK(menu->grab().toImage().pixelColor(menu->rect().center() * menu->devicePixelRatioF()).alpha() == 255);
    REQUIRE(menu->window() == window);
    REQUIRE(menu->isVisible());
    CHECK(menu->activeAction() == menu->actions().at(1));
    QTest::keyClick(menu, Qt::Key_Escape);
    REQUIRE_FALSE(menu->isVisible());
    CHECK(window->focusWidget() == skin);
    CHECK(menu->actions().at(1)->isChecked());
    QTest::mouseClick(window->windowHandle(), Qt::LeftButton, Qt::NoModifier,
                      skin->mapTo(window, skin->rect().center()));
    REQUIRE(menu->isVisible());
    const auto card{menu->mask().boundingRect()};
    REQUIRE(card.isValid());
    auto* tip{qobject_cast<fluent::dialogs_flyouts::TeachingTip*>(menu->parentWidget()->parentWidget())};
    REQUIRE(tip);
    CHECK(tip->isTailVisible());
    CHECK(tip->target() == skin);
    const auto centered{[&] {
        const auto anchorX{skin->mapTo(window, skin->rect().center()).x()};
        return menu->isVisible() && std::abs(menu->mapTo(window, card.center()).x() - anchorX) <= 1;
    }};
    CHECK(centered());
    window->resize(960, 600);
    REQUIRE(wait_for(centered));
    QTest::mouseClick(window->windowHandle(), Qt::LeftButton, Qt::NoModifier, window->rect().center());
    CHECK_FALSE(menu->isVisible());
    CHECK(menu->actions().at(1)->isChecked());
    auto* search{window->findChild<QLineEdit*>("desktopSearch")};
    REQUIRE(search);
    skin->setFocus();
    QTest::keyClick(skin, Qt::Key_Space);
    REQUIRE(menu->isVisible());
    QTest::keyClick(menu, Qt::Key_K, Qt::ControlModifier);
    CHECK(search->hasFocus());
    CHECK_FALSE(menu->isVisible());
    QTest::keyClicks(search, "test");
    CHECK(search->text() == QStringLiteral("test"));
    QTest::keyClick(search, Qt::Key_Escape);
    skin->setFocus();
    QTest::keyClick(skin, Qt::Key_Space);
    REQUIRE(menu->isVisible());
    QTest::mouseClick(window->windowHandle(), Qt::LeftButton, Qt::NoModifier,
                      search->mapTo(window, search->rect().center()));
    CHECK_FALSE(menu->isVisible());
    CHECK(search->hasFocus());
    CHECK(menu->actions().at(1)->isChecked());
    skin->setFocus();
    QTest::keyClick(skin, Qt::Key_Space);
    REQUIRE(menu->isVisible());
    auto* primary{window->findChild<QPushButton*>("homePrimaryAction")};
    REQUIRE(primary);
    REQUIRE(primary->isVisible());
    QSignalSpy commands{primary, &QPushButton::clicked};
    const auto point{primary->mapTo(window, primary->rect().center())};
    REQUIRE(window->childAt(point) == primary);
    QTest::mouseClick(window->windowHandle(), Qt::LeftButton, Qt::NoModifier, point);
    CHECK_FALSE(menu->isVisible());
    CHECK(commands.isEmpty());
    REQUIRE(shell.shutdown());
}

TEST_CASE("desktop Fluent title bar centers search and opens the theme menu", "[desktop-settings]")
{
    const QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const fixture::FixtureKey  key{1};
    auto                       output{std::make_unique<RecordingOutput>()};
    auto&                      device{*output};
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory.path().toStdString()};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    window->activateWindow();
    REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
    auto* search{window->findChild<QLineEdit*>(QStringLiteral("desktopSearch"))};
    auto* skin{window->findChild<QPushButton*>(QStringLiteral("desktopTheme"))};
    auto* menu{window->findChild<QMenu*>(QStringLiteral("themeMenu"))};
    auto* more{window->findChild<QPushButton*>(QStringLiteral("settingsAppMenu"))};
    REQUIRE((search && skin && menu && more));
    CHECK_FALSE(more->isVisible());
    const auto caption{[&](const QString& name) -> QPushButton* {
        for (auto* button : window->findChildren<QPushButton*>())
            if (button->isVisible() && button->accessibleName() == name)
                return button;
        return nullptr;
    }};
    REQUIRE(caption(QStringLiteral("Minimize")));
    REQUIRE(caption(QStringLiteral("Maximize")));
    REQUIRE(caption(QStringLiteral("Close")));
    if (QApplication::platformName() == QStringLiteral("offscreen"))
    {
        caption(QStringLiteral("Maximize"))->click();
        REQUIRE(wait_for([&] { return window->isMaximized() && caption(QStringLiteral("Restore")); }));
        caption(QStringLiteral("Restore"))->click();
        REQUIRE(wait_for([&] { return !window->isMaximized(); }));
        caption(QStringLiteral("Minimize"))->click();
        REQUIRE(wait_for([&] { return window->isMinimized(); }));
        window->showNormal();
        window->activateWindow();
        REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
    }
    for (int width : {960, 1280})
    {
        window->resize(width, 650);
        QApplication::processEvents();
        CHECK(std::abs(search->mapTo(window, search->rect().center()).x() - width / 2) <= 2);
        CHECK(search->isVisible());
        CHECK(search->width() == 440);
        CHECK(skin->isVisible());
    }
    QTest::mouseClick(skin, Qt::LeftButton);
    REQUIRE(wait_for([&] { return menu->isVisible(); }));
    REQUIRE(menu->actions().size() == 4);
    if (const auto path{qEnvironmentVariable("TONEFERRY_TEST_HEADER_CAPTURE")}; !path.isEmpty())
    {
        QTest::qWait(300);
        REQUIRE(window->grab().save(path + QStringLiteral("-window.png")));
        REQUIRE(menu->grab().save(path + QStringLiteral("-menu.png")));
    }
    QTest::keyClick(menu, Qt::Key_Escape);
    REQUIRE_FALSE(menu->isVisible());
    window->activateWindow();
    REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
    QFile tokens{QStringLiteral(":/toneferry/design/tokens/toneferry-tokens.json")};
    REQUIRE(tokens.open(QIODevice::ReadOnly));
    const auto design{QJsonDocument::fromJson(tokens.readAll()).object()};
    const auto themes{design.value("themes").toObject()};
    auto*      header{window->findChild<QFrame*>(QStringLiteral("shellHeader"))};
    auto*      player{window->findChild<QFrame*>(QStringLiteral("playbackControls"))};
    auto*      navigation{window->findChild<QFrame*>(QStringLiteral("workspaceNavigation"))};
    auto*      expand{window->findChild<QPushButton*>(QStringLiteral("openFullscreenPlayback"))};
    auto*      back{window->findChild<QPushButton*>(QStringLiteral("closeFullscreenPlayback"))};
    REQUIRE((header && player && navigation && expand && back));
    auto* divider{window->findChild<fluent::layout::Divider*>("titleBarDivider")};
    REQUIRE(divider);
    using Theme = domain::AppearanceTheme;
    auto* group{window->findChild<fluent::layout::SettingGroup*>()};
    REQUIRE(group);
    REQUIRE(group->count() == 2);
    CHECK(group->findChild<fluent::layout::Divider*>());
    auto* home{window->findChild<QWidget*>("homeContent")};
    REQUIRE(home);
    const auto cards{home->findChildren<fluent::layout::Card*>()};
    REQUIRE(cards.size() == 1);
    CHECK(cards.front()->findChild<QLabel*>("homeHeroTitle"));
    CHECK(cards.front()->findChild<QPushButton*>("openLocalFile"));
    for (const auto* id : {"settingsFontScale", "settingsAnimations", "settingsAccessibilityMode"})
    {
        auto* control{group->findChild<QWidget*>(QString::fromLatin1(id))};
        REQUIRE(control);
        CHECK_FALSE(control->accessibleName().isEmpty());
        CHECK(std::ranges::any_of(group->findChildren<QLabel*>(),
                                  [control](auto* label) { return label->buddy() == control; }));
    }
    /* en: Offscreen and WSLg may ignore a requested system scheme. Deliver the Qt notification
       directly without changing the host preference, then sample the composited window.
       zh_CN: 离屏和 WSLg 可能忽略系统配色请求。直接交付 Qt 通知，不修改宿主偏好，
       再对合成后的窗口采样。 */
    const auto notifyScheme{[](Qt::ColorScheme scheme) {
        REQUIRE(QMetaObject::invokeMethod(QApplication::styleHints(), "colorSchemeChanged", Qt::DirectConnection,
                                          Q_ARG(Qt::ColorScheme, scheme)));
    }};
    for (const auto scheme : {Qt::ColorScheme::Dark, Qt::ColorScheme::Light})
    {
        notifyScheme(scheme);
        const auto tokensForScheme{themes.value(scheme == Qt::ColorScheme::Dark ? "dark" : "light").toObject()};
        const auto frame{window->grab().toImage()};
        CHECK(frame.pixelColor(header->mapTo(window, QPoint{10, 20}) * frame.devicePixelRatio()) ==
              QColor{tokensForScheme.value("surface").toString()});
        REQUIRE(session.appearance());
        CHECK(session.appearance()->theme_ == Theme::System);
    }
    for (const auto& [mode, name] : {
             std::pair{Theme::Light,        "light"       },
             {Theme::Dark,         "dark"        },
             {Theme::HighContrast, "highContrast"}
    })
    {
        CAPTURE(name);
        menu->actions().at(static_cast<int>(mode))->trigger();
        REQUIRE(wait_for([&] {
            return session.appearance() && session.appearance()->theme_ == mode &&
                   menu->actions().at(static_cast<int>(mode))->isChecked();
        }));
        const auto colors{themes.value(QLatin1StringView{name}).toObject()};
        const auto surface{colors.value("surface").toString().toLower()};
        notifyScheme(mode == Theme::Light ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light);
        skin->click();
        REQUIRE(wait_for([&] { return menu->isVisible(); }));
        /* en: Check the actual menu fill away from text, shadow and the active row.
           zh_CN: 避开文字、阴影和当前选中行，测量菜单实际底色。 */
        const auto row{menu->actionGeometry(menu->actions().first())};
        const auto samplePoint{
            QPoint{menu->width() - menu->contentsMargins().right() - 10, row.center().y()}
        };
        REQUIRE(row.isValid());
        const auto matchesSurface{[&] {
            const auto popup{window->grab(QRect{menu->mapTo(window, QPoint{}), menu->size()}).toImage()};
            return popup.pixelColor(samplePoint * popup.devicePixelRatio()) == QColor{surface};
        }};
        CHECK(QTest::qWaitFor(matchesSurface, 500));
        const int inset{menu->contentsMargins().left()};
        if (inset > 0)
        {
            /* en: QWidget::grab ignores the window mask. Render with clipping to test the visible popup.
               zh_CN: QWidget::grab 忽略窗口遮罩，按遮罩渲染以检查实际可见区域。 */
            QImage image{menu->size(), QImage::Format_ARGB32_Premultiplied};
            image.fill(Qt::transparent);
            menu->render(&image, menu->mask().boundingRect().topLeft(), {},
                         QWidget::DrawWindowBackground | QWidget::DrawChildren);
            if (const auto path{qEnvironmentVariable("TONEFERRY_TEST_HEADER_CAPTURE")}; !path.isEmpty())
                REQUIRE(image.save(path + QStringLiteral("-menu-%1.png").arg(name)));
            const auto card{menu->rect().adjusted(inset, inset, -inset, -inset)};
            /* en: Only the tip paints the outer rim. The menu shadow must stay outside the clip.
               zh_CN: 外沿仅由提示卡绘制，菜单自身阴影必须被裁掉。 */
            CHECK(menu->mask().boundingRect() == card.adjusted(2, 2, -2, -2));
            CHECK(image.pixelColor(samplePoint) == QColor{surface});
            for (auto* action : menu->actions())
                CHECK(menu->mask().contains(menu->actionGeometry(action).center()));
            CHECK(image.pixelColor(QPoint{card.center().x(), card.bottom() + 2}).alpha() == 0);
        }
        QTest::keyClick(menu, Qt::Key_Escape);
        /* en: Fluent widgets share base classes with native controls. Only explicit fallbacks
           should receive the window's type-specific style rules.
           zh_CN: Fluent 控件与原生控件共享基类，窗口中的类型样式只能命中明确保留的回退控件。 */
        for (const auto* id : {"desktopBrand", "settingsFontScale", "settingsAnimations", "fullscreenLyricsSize",
                               "playbackShuffle", "playbackRepeat", "localPlaybackQueue", "fullscreenQueueList"})
        {
            CAPTURE(id);
            auto* control{window->findChild<QWidget*>(QString::fromLatin1(id))};
            REQUIRE(control);
            control->ensurePolished();
            CHECK_FALSE(control->testAttribute(Qt::WA_StyleSheetTarget));
        }
        auto image{window->grab().toImage()};
        if (const auto path{qEnvironmentVariable("TONEFERRY_TEST_HEADER_CAPTURE")}; !path.isEmpty())
            REQUIRE(image.save(path + QStringLiteral("-%1.png").arg(QString::fromLatin1(name))));
        /* en: Sample empty insets in the composed window; individual widget grabs miss backdrop bleed.
           zh_CN: 在合成后的窗口内采样空白边距，单独截取控件会漏掉透出的窗口底色。 */
        const auto sample{[&](QWidget* widget, QPoint point) {
            return image.pixelColor(widget->mapTo(window, point) * image.devicePixelRatio()).name().toStdString();
        }};
        CHECK(sample(header, {10, 20}) == surface.toStdString());
        auto* minimize{caption(QStringLiteral("Minimize"))};
        REQUIRE(minimize);
        CHECK(sample(minimize, {6, 10}) == surface.toStdString());
        const auto border{colors.value("border").toString().toLower().toStdString()};
        const auto dividerY{divider->rect().center().y()};
        CHECK(sample(divider, {8, dividerY}) == border);
        auto* closeButton{caption(QStringLiteral("Close"))};
        REQUIRE(closeButton);
        const auto buttonX{closeButton->mapTo(window, closeButton->rect().center()).x()};
        const auto rightX{buttonX - divider->mapTo(window, QPoint{}).x()};
        REQUIRE(rightX < divider->width());
        CHECK(sample(divider, {rightX, dividerY}) == border);
        CHECK(sample(player, {8, 10}) == surface.toStdString());
        CHECK(sample(navigation, {8, 10}) == surface.toStdString());
        CHECK(sample(search, {search->width() / 2, 5}) ==
              colors.value("elevatedSurface").toString().toLower().toStdString());
        expand->click();
        REQUIRE(back->isVisible());
        CHECK_FALSE(divider->isVisible());
        QApplication::processEvents();
        image = window->grab().toImage();
        const auto stage{design.value("stage").toObject().value("background").toString().toLower()};
        auto*      panel{window->findChild<QWidget*>("fullscreenPlayback")};
        REQUIRE(panel);
        const auto background{colors.value("background").toString().toLower()};
        CHECK(sample(panel, {8, 10}) == (mode == Theme::Dark ? stage : background).toStdString());
        CHECK(sample(player, {8, 10}) == (mode == Theme::Dark ? stage : surface).toStdString());
        if (const auto path{qEnvironmentVariable("TONEFERRY_TEST_STAGE_THEME_CAPTURE")}; !path.isEmpty())
            REQUIRE(image.save(path + QStringLiteral("-%1.png").arg(QString::fromLatin1(name))));
        back->click();
        REQUIRE(skin->isVisible());
        image = window->grab().toImage();
        CHECK(sample(player, {8, 10}) == surface.toStdString());
        CHECK(session.appearance()->theme_ == mode);
    }
    notifyScheme(QApplication::styleHints()->colorScheme());
    window->activateWindow();
    REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
    QTest::keyClick(window, Qt::Key_Comma, Qt::ControlModifier);
    REQUIRE(more->isVisible());
    auto* choices{group->findChild<QButtonGroup*>("settingsThemeChoices")};
    REQUIRE(choices);
    REQUIRE(choices->buttons().size() == 4);
    auto* firstTile{choices->button(0)->parentWidget()};
    auto* lastTile{choices->button(3)->parentWidget()};
    choices->button(0)->setFocus();
    for (int width : {1400, 960, 1400})
    {
        CAPTURE(width);
        window->resize(width, 650);
        REQUIRE(wait_for([&] { return (firstTile->y() == lastTile->y()) == (width == 1400); }));
        CHECK(choices->button(0)->hasFocus());
    }
    auto* appMenu{window->findChild<QMenu*>("settingsApplicationMenu")};
    REQUIRE(appMenu);
    more->click();
    REQUIRE(appMenu->isVisible());
    CHECK(appMenu->actions().last()->text() == QStringLiteral("Quit"));
    CHECK(appMenu->window() == window);
    CHECK(appMenu->activeAction() == appMenu->actions().first());
    REQUIRE(appMenu->actions().size() == 4);
    QTest::mouseClick(window->windowHandle(), Qt::LeftButton, Qt::NoModifier,
                      appMenu->mapTo(window, appMenu->actionGeometry(appMenu->actions().at(1)).center()));
    CHECK_FALSE(appMenu->isVisible());
    using Dialog = fluent::dialogs_flyouts::ContentDialog;
    auto* about{window->findChild<Dialog*>()};
    REQUIRE(about);
    CHECK(about->title() == QStringLiteral("About ToneFerry"));
    QTest::keyClick(about, Qt::Key_Escape);
    REQUIRE(wait_for([&] { return !window->findChild<Dialog*>(); }));
    auto* add{window->findChild<QPushButton*>(QStringLiteral("addLocalToQueue"))};
    auto* list{window->findChild<fluent::collections::ListView*>("localPlaybackQueue")};
    REQUIRE((add && list));
    REQUIRE(select_file(*add, QString::fromUtf8(TONE_FERRY_SAMPLE)));
    REQUIRE(wait_for([&] { return list->model()->rowCount() == 1 && add->isEnabled(); }));
    window->activateWindow();
    REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
    QTest::keyClick(window, Qt::Key_K, Qt::ControlModifier);
    REQUIRE(search->hasFocus());
    QTest::keyClicks(search, "sample");
    auto* results{search->property("suggestionModel").value<QAbstractItemModel*>()};
    REQUIRE(results);
    REQUIRE(wait_for([&] { return results->rowCount() == 1; }));
    CHECK(results->index(0, 0).data().toString().contains(QStringLiteral("sample.flac")));
    CHECK(device.starts_ == 0);
    QTest::keyClick(search, Qt::Key_Down);
    QTest::keyClick(search, Qt::Key_Return);
    REQUIRE(wait_for([&] { return device.starts_ == 1; }));
    REQUIRE(caption(QStringLiteral("Close")));
    caption(QStringLiteral("Close"))->click();
    REQUIRE(wait_for([&] { return !window->isVisible(); }));
    REQUIRE(shell.shutdown());
}

std::vector<std::byte> signed_search_provider(const fixture::FixtureKey& key)
{
    std::ifstream     provider{TONE_FERRY_PROVIDER, std::ios::binary};
    const std::string code{std::istreambuf_iterator<char>{provider}, {}};
    return fixture::archive_bytes(fixture::sign_search_files(key, {
                                                                      {"index.js", code}
    }));
}

TEST_CASE("B3 submitted search selects only the authorized original source after restart",
          "[desktop-queue-navigation][local-search]")
{
    const QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const std::filesystem::path profile{directory.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(profile)};
    REQUIRE(lock);
    const fixture::FixtureKey key{1};
    {
        arch::LocalPlaybackSession seed{TONE_FERRY_WORKER, signed_search_provider(key), key.publicKey_,
                                        std::make_unique<RecordingOutput>(), profile};
        REQUIRE(seed.start());
        REQUIRE(
            seed.queue_file(TONE_FERRY_SAMPLE, "hidden.flac", tone_ferry::core::application::QueueInsertion::Append));
        REQUIRE(wait_for([&] { return !seed.poll().queue_.pending_ && seed.queue().size() == 1; }));
        REQUIRE(seed.remove_queued(seed.queue().front().id_));
        REQUIRE(wait_for([&] { return !seed.poll().queue_.pending_ && seed.queue().empty(); }));
        REQUIRE(seed.shutdown());
    }
    auto  output{std::make_unique<RecordingOutput>()};
    auto& device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_search_provider(key), key.publicKey_,
                                       std::move(output), profile};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    auto* search{window->findChild<QLineEdit*>("desktopSearch")};
    REQUIRE(search);
    auto* model{search->property("suggestionModel").value<QAbstractItemModel*>()};
    REQUIRE(model);
    window->activateWindow();
    search->setFocus();
    REQUIRE(wait_for([&] { return search->hasFocus(); }));
    QTest::keyClicks(search, "hidden");
    QTest::qWait(300);
    CHECK(model->rowCount() == 0);
    CHECK_FALSE(search->property("asyncSuggestionsEnabled").toBool());
    QTest::keyClick(search, Qt::Key_Return);
    REQUIRE(wait_for([&] { return model->rowCount() == 1 && search->property("isSuggestionListOpen").toBool(); }));
    CHECK(model->index(0, 0).data().toString().contains("hidden.flac"));
    CHECK_FALSE(model->index(0, 0).data().toString().contains('/'));
    CHECK(device.starts_ == 0);
    const auto previous{model->index(0, 0).data(Qt::UserRole).toString().toStdString()};
    SECTION("activation inserts a fresh item and starts playback")
    {
        QTest::keyClick(search, Qt::Key_Down);
        QTest::keyClick(search, Qt::Key_Return);
        REQUIRE(wait_for([&] { return device.starts_ == 1 && session.queue().size() == 1; }));
        CHECK(session.queue()[0].title_ == "hidden.flac");
        const auto db{open_queue_probe(profile)};
        CHECK(has_queue_row(db.get(), "SELECT count(*) FROM track_sources HAVING count(*)=1"));
    }
    SECTION("authorization revoked after search")
    {
        const auto db{open_queue_probe(profile)};
        REQUIRE(sqlite3_exec(db.get(), "UPDATE local_assets SET authorization_state='revoked_pending'", nullptr,
                             nullptr, nullptr) == SQLITE_OK);
        QTest::keyClick(search, Qt::Key_Down);
        QTest::keyClick(search, Qt::Key_Return);
        auto* status{window->findChild<QLabel*>("queueStatus")};
        REQUIRE(status);
        REQUIRE(wait_for([&] { return !status->text().isEmpty(); }));
        CHECK(status->text() == QStringLiteral("The saved source is unavailable. Choose the file again."));
        CHECK(device.starts_ == 0);
        CHECK(session.queue().empty());
    }
    SECTION("Escape invalidates the issued selection without replaying it")
    {
        QTest::keyClick(search, Qt::Key_Escape);
        CHECK_FALSE(search->property("isSuggestionListOpen").toBool());
        CHECK(model->rowCount() == 0);
        CHECK_FALSE(session.play_search_result(previous));
        CHECK(device.starts_ == 0);
    }
    SECTION("an empty search never reoffers the old result")
    {
        search->selectAll();
        QTest::keyClicks(search, "nothing");
        CHECK(model->rowCount() == 0);
        QTest::keyClick(search, Qt::Key_Return);
        REQUIRE(wait_for([&] {
            return search->property("isSuggestionListOpen").toBool() && search->property("loadState").toInt() == 2;
        }));
        CHECK(model->rowCount() == 0);
        CHECK_FALSE(session.play_search_result(previous));
        QTest::keyClick(search, Qt::Key_Escape);
        CHECK_FALSE(search->property("isSuggestionListOpen").toBool());
        CHECK(device.starts_ == 0);
    }
    REQUIRE(shell.shutdown());
}

TEST_CASE("B3 a legacy provider keeps playback available after rejecting a submitted query",
          "[desktop-queue-navigation][local-search]")
{
    const QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const std::filesystem::path profile{directory.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(profile)};
    REQUIRE(lock);
    const fixture::FixtureKey  key{1};
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_,
                                       std::make_unique<RecordingOutput>(), profile};
    REQUIRE(session.start());
    std::optional<domain::Result<arch::LocalSearchPage>> result;
    REQUIRE(session.search_local("sample", false, [&](auto page) noexcept { result.emplace(std::move(page)); }));
    REQUIRE(wait_for([&] {
        static_cast<void>(session.poll());
        return result.has_value();
    }));
    REQUIRE_FALSE(*result);
    CHECK(result->error().code_ == domain::ErrorCode::Unsupported);
    REQUIRE(session.open_file(TONE_FERRY_SAMPLE, "sample.flac"));
    REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Playing; }));
    REQUIRE(session.shutdown());
}

TEST_CASE("B3 Fluent search actions load more and retry from the keyboard",
          "[desktop-queue-navigation][local-search][search-actions]")
{
    const QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const std::filesystem::path profile{directory.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(profile)};
    REQUIRE(lock);
    const fixture::FixtureKey key{1};
    {
        arch::LocalPlaybackSession seed{TONE_FERRY_WORKER, signed_search_provider(key), key.publicKey_,
                                        std::make_unique<RecordingOutput>(), profile};
        REQUIRE(seed.start());
        REQUIRE(seed.open_file(TONE_FERRY_SAMPLE, "sample.flac", arch::LocalFileLifetime::UserSelection, {},
                               std::vector<std::filesystem::path>(20, TONE_FERRY_SAMPLE)));
        REQUIRE(wait_for([&] { return !seed.poll().queue_.pending_ && seed.queue().size() == 21; }));
        REQUIRE(seed.stop());
        REQUIRE(wait_for([&] { return seed.poll().state_ == arch::LocalPlaybackState::Stopped; }));
        REQUIRE(seed.shutdown());
    }
    auto  output{std::make_unique<RecordingOutput>()};
    auto& device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_search_provider(key), key.publicKey_,
                                       std::move(output), profile};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    auto* search{window->findChild<fluent::textfields::AutoSuggestBox*>("desktopSearch")};
    REQUIRE(search);
    auto* model{search->suggestionModel()};
    REQUIRE(model);
    const auto starts{device.starts_.load()};
    const auto db{open_queue_probe(profile)};
    REQUIRE(sqlite3_exec(db.get(), "UPDATE tracks SET album_title='needle'", nullptr, nullptr, nullptr) == SQLITE_OK);
    window->activateWindow();
    search->setFocus();
    REQUIRE(wait_for([&] { return search->hasFocus(); }));
    QSignalSpy requests{search, &fluent::textfields::AutoSuggestBox::suggestionsRequested};
    QSignalSpy cancelled{search, &fluent::textfields::AutoSuggestBox::suggestionRequestCanceled};
    using State = fluent::textfields::AutoSuggestBox::LoadState;
    const auto activate{[&](const QString& action) {
        if (search->hasFocus())
            QTest::keyClick(search, Qt::Key_Tab);
        auto* button{qobject_cast<fluent::basicinput::Button*>(QApplication::focusWidget())};
        REQUIRE(button);
        REQUIRE(button->text() == action);
        REQUIRE(button->isVisible());
        REQUIRE(button->isEnabled());
        QTest::keyClick(button, Qt::Key_Space);
    }};
    const auto transientFailure{[&](bool fail) {
        /* en: An invalid display label makes the real Host reject one page. Restore the data before
         * retrying without changing the search term, source ordering or authorization.
         * zh_CN: 非法显示标题使真实宿主拒绝该页。重试前恢复数据，不改关键词、来源顺序或授权。 */
        const auto* sql{
            fail ? "UPDATE tracks SET title='';UPDATE local_assets SET display_name=''"
                 : "UPDATE tracks SET title='sample.flac';UPDATE local_assets SET display_name='sample.flac'"};
        REQUIRE(sqlite3_exec(db.get(), sql, nullptr, nullptr, nullptr) == SQLITE_OK);
    }};
    enum class Scenario
    {
        FirstFailure,
        MoreFailure,
        MoreCancelled,
        Success
    };
    const auto scenario{
        GENERATE(Scenario::FirstFailure, Scenario::MoreFailure, Scenario::MoreCancelled, Scenario::Success)};
    CAPTURE(static_cast<int>(scenario));
    if (scenario == Scenario::FirstFailure)
        transientFailure(true);
    QTest::keyClicks(search, "needle");
    QTest::keyClick(search, Qt::Key_Return);
    if (scenario == Scenario::FirstFailure)
    {
        REQUIRE(wait_for([&] { return search->loadState() == State::Failed; }));
        CHECK(model->rowCount() == 0);
        transientFailure(false);
        activate(search->retryText());
    }
    REQUIRE(wait_for([&] { return search->loadState() == State::Ready && search->isSuggestionListOpen(); }));
    REQUIRE(model->rowCount() == 20);
    CHECK(search->hasMoreSuggestions());
    REQUIRE(requests.count() == (scenario == Scenario::FirstFailure ? 2 : 1));
    CHECK_FALSE(requests.back()[2].toBool());
    const auto first{model->index(0, 0).data(Qt::UserRole)};
    if (scenario == Scenario::MoreFailure)
        transientFailure(true);
    activate(search->loadMoreText());
    REQUIRE(requests.back()[2].toBool());
    if (scenario == Scenario::MoreCancelled)
    {
        REQUIRE(search->loadState() == State::Loading);
        REQUIRE(search->hasFocus());
        QTest::keyClick(search, Qt::Key_Escape);
        REQUIRE(cancelled.count() == 1);
        CHECK(cancelled.front()[0] == requests.back()[1]);
        CHECK_FALSE(search->isSuggestionListOpen());
        CHECK(search->hasFocus());
        CHECK(model->rowCount() == 0);
        CHECK_FALSE(session.play_search_result(first.toString().toStdString()));
        search->selectAll();
        QTest::keyClicks(search, "other");
        QTest::keyClick(search, Qt::Key_Return);
        REQUIRE(wait_for([&] { return search->loadState() == State::Ready && search->isSuggestionListOpen(); }));
        CHECK_FALSE(requests.back()[2].toBool());
        CHECK(model->rowCount() == 0);
    }
    else
    {
        if (scenario == Scenario::MoreFailure)
        {
            REQUIRE(wait_for([&] { return search->loadState() == State::Failed; }));
            CHECK(model->rowCount() == 20);
            CHECK(model->index(0, 0).data(Qt::UserRole) == first);
            transientFailure(false);
            activate(search->retryText());
            CHECK(requests.back()[2].toBool());
        }
        REQUIRE(wait_for([&] { return search->loadState() == State::Ready && model->rowCount() == 21; }));
        CHECK(search->hasFocus());
        CHECK(search->text() == QStringLiteral("needle"));
        CHECK(search->isSuggestionListOpen());
        CHECK_FALSE(search->hasMoreSuggestions());
        CHECK(model->index(0, 0).data(Qt::UserRole) == first);
        CHECK(model->index(20, 0).data(Qt::UserRole) != first);
    }
    CHECK(device.starts_ == starts);
    if (scenario == Scenario::Success)
    {
        for (int row{}; row < model->rowCount(); ++row)
            QTest::keyClick(search, Qt::Key_Down);
        REQUIRE(search->text() == model->index(20, 0).data().toString());
        QTest::keyClick(search, Qt::Key_Return);
        REQUIRE(wait_for([&] { return session.queue().size() == 22 && device.starts_ == starts + 1; }));
        CHECK(requests.count() == 2);
    }
    REQUIRE(shell.shutdown());
}

TEST_CASE("B3 newer requests replace pending queries and paginate current results",
          "[desktop-queue-navigation][local-search]")
{
    const QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const std::filesystem::path profile{directory.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(profile)};
    REQUIRE(lock);
    const fixture::FixtureKey key{1};
    const bool                failAppend{GENERATE(false, true)};
    CAPTURE(failAppend);
    auto archive{signed_search_provider(key)};
    if (failAppend)
    {
        /* en: Fail the second page after the host read. The next worker starts with a fresh counter.
           zh_CN: 第二页在宿主读取后失败。新 Worker 从零开始计数。 */
        std::ifstream          provider{TONE_FERRY_PROVIDER, std::ios::binary};
        std::string            code{std::istreambuf_iterator<char>{provider}, {}};
        const std::string_view query{"return ctx.localMedia.query(queryRef);"};
        const auto             pos{code.find(query)};
        REQUIRE(pos != code.npos);
        code.replace(pos, query.size(), R"(
            const page = await ctx.localMedia.query(queryRef);
            if (this.queried) throw Error('second page');
            this.queried = true;
            return page;)");
        archive = fixture::archive_bytes(fixture::sign_search_files(key, {
                                                                             {"index.js", code}
        }));
    }
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, std::move(archive), key.publicKey_,
                                       std::make_unique<RecordingOutput>(), profile};
    REQUIRE(session.start());
    REQUIRE(session.open_file(TONE_FERRY_SAMPLE, "sample.flac", arch::LocalFileLifetime::UserSelection, {},
                              std::vector<std::filesystem::path>(20, TONE_FERRY_SAMPLE)));
    REQUIRE(wait_for([&] { return !session.poll().queue_.pending_ && session.queue().size() == 21; }));
    REQUIRE(session.stop());
    REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Stopped; }));
    using Result = domain::Result<arch::LocalSearchPage>;
    std::optional<Result> cancelled;
    std::optional<Result> page;
    const auto            receive{[&](Result value) noexcept { page.emplace(std::move(value)); }};
    if (!failAppend)
        REQUIRE(
            session.search_local("absent", false, [&](Result value) noexcept { cancelled.emplace(std::move(value)); }));
    REQUIRE(session.search_local("sample", false, receive));
    REQUIRE(wait_for([&] {
        static_cast<void>(session.poll());
        return (failAppend || cancelled) && page;
    }));
    if (!failAppend)
    {
        REQUIRE_FALSE(*cancelled);
        CHECK(cancelled->error().code_ == domain::ErrorCode::Cancelled);
    }
    REQUIRE(*page);
    REQUIRE((*page)->rows_.size() == 20);
    REQUIRE((*page)->more_);
    const auto first{(*page)->rows_[0].key_};
    CHECK_FALSE(session.search_local("other", true, receive));
    page.reset();
    REQUIRE(session.search_local("sample", true, receive));
    REQUIRE(wait_for([&] {
        static_cast<void>(session.poll());
        return page.has_value();
    }));
    if (failAppend)
    {
        REQUIRE_FALSE(*page);
        CHECK(page->error().code_ == domain::ErrorCode::PluginFailure);
        const auto stale{session.play_search_result(first)};
        REQUIRE_FALSE(stale);
        CHECK(stale.error().code_ == domain::ErrorCode::NotFound);
        CHECK_FALSE(session.search_local("sample", true, receive));
        page.reset();
        REQUIRE(session.search_local("sample", false, receive));
        REQUIRE(wait_for([&] {
            static_cast<void>(session.poll());
            return page.has_value();
        }));
        REQUIRE(*page);
        REQUIRE((*page)->rows_.size() == 20);
        CHECK_FALSE(session.play_search_result(first));
        CHECK(session.queue().size() == 21);
        REQUIRE(session.shutdown());
        return;
    }
    REQUIRE(*page);
    REQUIRE((*page)->rows_.size() == 1);
    CHECK_FALSE((*page)->more_);
    CHECK_FALSE(session.search_local("sample", true, receive));
    session.cancel_local_search();
    CHECK_FALSE(session.play_search_result(first));
    CHECK_FALSE(session.play_search_result((*page)->rows_[0].key_));
    REQUIRE(session.shutdown());
}

TEST_CASE("desktop search refreshes unchanged input and selects distinct same-name queue items",
          "[desktop-suggestions]")
{
    bool chinese{};
#ifdef TONE_FERRY_ZH_CATALOG
    QTranslator translator;
#else
    /* en: Keep keyboard coverage on builds without Qt Linguist tools.
       zh_CN: 缺少 Qt Linguist 工具时仍覆盖中文键盘交互。 */
    class SearchTranslator final : public QTranslator
    {
    public:
        bool isEmpty() const override
        {
            return false;
        }

        QString translate(const char* context, const char* source, const char*, int) const override
        {
            if (qstrcmp(context, "LocalPlayback") == 0)
            {
                if (qstrcmp(source, "Search local music") == 0)
                    return QStringLiteral("搜索本地音乐");
                if (qstrcmp(source, "Queue") == 0)
                    return QStringLiteral("队列");
            }
            return {};
        }
    } translator;
#endif
    SECTION("Chinese search exposes the field name and distinct keyboard previews")
    {
#ifdef TONE_FERRY_ZH_CATALOG
        REQUIRE(translator.load(QLocale{QStringLiteral("zh_CN")}, QStringLiteral("toneferry"), QStringLiteral("_"),
                                QFileInfo{QStringLiteral(TONE_FERRY_ZH_CATALOG)}.absolutePath()));
#endif
        REQUIRE(QCoreApplication::installTranslator(&translator));
        chinese = true;
    }
    const QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       directory.path().toStdString()};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    auto* search{window->findChild<QLineEdit*>(QStringLiteral("desktopSearch"))};
    auto* add{window->findChild<QPushButton*>(QStringLiteral("addLocalToQueue"))};
    auto* remove{window->findChild<QPushButton*>(QStringLiteral("removeQueuedItem"))};
    auto* list{window->findChild<fluent::collections::ListView*>("localPlaybackQueue")};
    REQUIRE((search && add && remove && list));
#ifdef TONE_FERRY_ZH_CATALOG
    if (chinese)
    {
        auto* open{window->findChild<fluent::basicinput::Button*>("openLocalFile")};
        auto* heading{window->findChild<fluent::textfields::Label*>("homeHeroTitle")};
        REQUIRE((open && heading));
        CHECK(open->text() == QStringLiteral("打开文件…"));
        CHECK(heading->text() == QStringLiteral("听你喜欢的音乐"));
        auto* accessibility{window->findChild<QWidget*>("settingsAccessibilityMode")};
        auto* more{window->findChild<QPushButton*>("settingsAppMenu")};
        REQUIRE((accessibility && more));
        CHECK(accessibility->accessibleName() == QStringLiteral("无障碍模式"));
        CHECK(more->accessibleName() == QStringLiteral("应用菜单"));
        auto* appMenu{window->findChild<QMenu*>("settingsApplicationMenu")};
        REQUIRE(appMenu);
        REQUIRE(appMenu->actions().size() == 4);
        CHECK(appMenu->actions().at(1)->text() == QStringLiteral("关于 ToneFerry"));
        CHECK(appMenu->actions().last()->text() == QStringLiteral("退出"));
        CHECK(open->width() >= open->minimumSizeHint().width());
    }
#endif
    window->activateWindow();
    search->setFocus();
    REQUIRE(wait_for([&] { return search->hasFocus(); }));
    QTest::keyClicks(search, "SAME");
    auto* model{search->property("suggestionModel").value<QAbstractItemModel*>()};
    REQUIRE(model);
    const auto suggestions{[&] {
        QStringList labels;
        for (int i{}; i < model->rowCount(); ++i)
            labels.append(model->index(i, 0).data().toString());
        return labels;
    }};
    for (int i : {1, 2})
    {
        const auto folder{directory.filePath(QString::number(i))};
        REQUIRE(QDir{}.mkpath(folder));
        const auto path{folder + QStringLiteral("/same.flac")};
        REQUIRE(QFile::copy(QString::fromUtf8(TONE_FERRY_SAMPLE), path));
        CAPTURE(i);
        REQUIRE(select_file(*add, path, {}, true));
        window->activateWindow();
        REQUIRE(QTest::qWaitForWindowFocused(window));
        REQUIRE(wait_for([&] { return list->model()->rowCount() == i && add->isEnabled(); }));
        CHECK(search->text() == QStringLiteral("SAME"));
        REQUIRE(wait_for([&] { return suggestions().size() == i; }));
    }
    CHECK(suggestions().first() != suggestions().last());
    CHECK(device.starts_ == 0);
    const auto items{session.queue()};
    REQUIRE(items.size() == 2);
    window->activateWindow();
    search->setFocus();
    REQUIRE(wait_for([&] { return search->hasFocus(); }));
    search->selectAll();
    QTest::keyClicks(search, "SaMe");
    REQUIRE(wait_for([&] { return model->rowCount() == 2; }));
    QTest::keyClick(search, Qt::Key_Down);
    REQUIRE(search->property("isSuggestionListOpen").toBool());
    if (chinese)
    {
        auto* accessible{QAccessible::queryAccessibleInterface(search)};
        REQUIRE(accessible);
        CHECK(accessible->text(QAccessible::Name) == QStringLiteral("搜索本地音乐"));
#ifdef TONE_FERRY_ZH_CATALOG
        auto* title{window->findChild<QLabel*>("playbackTitle")};
        REQUIRE(title);
        CHECK(title->text() == QStringLiteral("尚未选择曲目"));
        CHECK(list->accessibleName() == QStringLiteral("播放队列"));
        CHECK(add->text() == QStringLiteral("添加到队列…"));
#endif
        REQUIRE(suggestions().size() == 2);
        for (int row : {0, 1})
        {
            if (row)
                QTest::keyClick(search, Qt::Key_Down);
            const auto label{suggestions().at(row)};
            CHECK(label.contains(QStringLiteral("队列 %1").arg(row + 1)));
            CHECK(accessible->text(QAccessible::Value) == label);
            CHECK(search->hasFocus());
        }
        CHECK(device.starts_ == 0);
    }
    auto* motion{search->findChild<QAbstractAnimation*>("searchSuggestionMotion")};
    REQUIRE(motion);
    CHECK(motion->duration() == 150);
    CHECK(motion->state() == QAbstractAnimation::Running);
    motion->setCurrentTime(75);
    if (const auto capture{qEnvironmentVariable("TONEFERRY_TEST_SEARCH_CAPTURE")}; !capture.isEmpty())
        REQUIRE(window->grab().save(capture + (chinese ? "-zh_CN-mid.png" : "-en-mid.png")));
    QTest::keyClick(search, Qt::Key_Escape);
    CHECK_FALSE(search->property("isSuggestionListOpen").toBool());
    CHECK(motion->duration() == 100);
    CHECK(model->rowCount() == 0);
    CHECK(search->text() == QStringLiteral("SaMe"));
    SECTION("dismissed matches stay closed across queue receipts until the next edit")
    {
        using Mode = fluent::MotionPolicy::Mode;
        auto& policy{fluent::MotionPolicy::instance()};
        policy.setMode(Mode::Disabled);
        CHECK(motion->state() == QAbstractAnimation::Stopped);
        list->setSelectedIndex(0);
        remove->click();
        REQUIRE(wait_for([&] { return list->model()->rowCount() == 1 && add->isEnabled(); }));
        CHECK_FALSE(search->property("isSuggestionListOpen").toBool());
        CHECK(model->rowCount() == 0);
        CHECK(search->text() == QStringLiteral("SaMe"));
        search->setFocus();
        QTest::keyClick(search, Qt::Key_Backspace);
        REQUIRE(wait_for([&] { return model->rowCount() == 1; }));
        QTest::keyClick(search, Qt::Key_Down);
        CHECK(search->property("isSuggestionListOpen").toBool());
        CHECK(model->rowCount() == 1);
        CHECK(motion->state() == QAbstractAnimation::Stopped);
        policy.setMode(Mode::Full);
        CHECK(device.starts_ == 0);
    }
    SECTION("a second Escape clears the query and permits a fresh selection")
    {
        motion->setCurrentTime(100);
        CHECK(search->text() == QStringLiteral("SaMe"));
        QTest::keyClick(search, Qt::Key_Escape);
        CHECK(search->text().isEmpty());
        CHECK(model->rowCount() == 0);
        CHECK(device.starts_ == 0);

        SECTION("Chinese composition replaces a suggestion preview without activating a result")
        {
            QTest::keyClicks(search, "same");
            REQUIRE(wait_for([&] { return model->rowCount() >= 2; }));
            QTest::keyClick(search, Qt::Key_Down);
            REQUIRE(search->property("isSuggestionListOpen").toBool());
            QInputMethodEvent preedit{QStringLiteral("yin"), {}};
            QApplication::sendEvent(search, &preedit);
            CHECK(search->text() == QStringLiteral("same"));
            CHECK_FALSE(search->property("isSuggestionListOpen").toBool());
            QTest::keyClick(search, Qt::Key_K, Qt::ControlModifier);
            CHECK_FALSE(search->hasSelectedText());
            SECTION("cancelling an updated composition restores the search shortcut")
            {
                QInputMethodEvent update{QStringLiteral("ying"), {}};
                QApplication::sendEvent(search, &update);
                QInputMethodEvent cancel;
                QApplication::sendEvent(search, &cancel);
                CHECK(search->hasFocus());
                CHECK(search->text() == QStringLiteral("same"));
                QTest::keyClick(search, Qt::Key_K, Qt::ControlModifier);
                CHECK(search->selectedText() == QStringLiteral("same"));
            }
            SECTION("committing appends the composed character")
            {
                QInputMethodEvent commit;
                commit.setCommitString(QStringLiteral("音"));
                QApplication::sendEvent(search, &commit);
                CHECK(search->text() == QStringLiteral("same音"));
                CHECK(model->rowCount() == 0);
                QTest::keyClick(search, Qt::Key_K, Qt::ControlModifier);
                CHECK(search->selectedText() == QStringLiteral("same音"));
            }
            CHECK(device.starts_ == 0);
        }
        SECTION("a queue receipt moves the previewed item before Enter")
        {
            search->selectAll();
            QTest::keyClicks(search, "same");
            REQUIRE(wait_for([&] { return model->rowCount() >= 2; }));
            list->setSelectedIndex(0);
            remove->click();
            QTest::keyClick(search, Qt::Key_Down);
            QTest::keyClick(search, Qt::Key_Down);
            REQUIRE(wait_for([&] { return list->model()->rowCount() == 1 && add->isEnabled(); }));
            REQUIRE(model->rowCount() == 1);
            CHECK(search->text() == suggestions().first());
            CHECK(device.starts_ == 0);
            QTest::keyClick(search, Qt::Key_Return);
            REQUIRE(wait_for([&] { return playback.state().snapshot_.queue_.playbackItem_ == items[1].id_; }));
        }
        SECTION("removing a preview must not select its successor")
        {
            search->selectAll();
            QTest::keyClicks(search, "same");
            REQUIRE(wait_for([&] { return model->rowCount() >= 2; }));
            list->setSelectedIndex(0);
            remove->click();
            QTest::keyClick(search, Qt::Key_Down);
            REQUIRE(wait_for([&] { return list->model()->rowCount() == 1 && add->isEnabled(); }));
            REQUIRE(model->rowCount() == 1);
            CHECK(search->text() == QStringLiteral("same"));
            QTest::keyClick(search, Qt::Key_Return);
            const auto afterEnter{session.poll()};
            CHECK(afterEnter.queue_.editable_);
            CHECK_FALSE(afterEnter.queue_.playbackItem_);
            CHECK(device.starts_ == 0);
        }
        SECTION("an unrelated removal keeps the first suggestion selected")
        {
            search->selectAll();
            QTest::keyClicks(search, "same");
            REQUIRE(wait_for([&] { return model->rowCount() >= 2; }));
            list->setSelectedIndex(1);
            remove->click();
            QTest::keyClick(search, Qt::Key_Down);
            REQUIRE(wait_for([&] { return list->model()->rowCount() == 1 && add->isEnabled(); }));
            REQUIRE(model->rowCount() == 1);
            CHECK(device.starts_ == 0);
            QTest::keyClick(search, Qt::Key_Return);
            REQUIRE(wait_for([&] { return playback.state().snapshot_.queue_.playbackItem_ == items[0].id_; }));
        }
        SECTION("both same-name entries play and editing remains live")
        {
            for (int row : {1, 0})
            {
                CAPTURE(row);
                window->activateWindow();
                search->setFocus();
                REQUIRE(wait_for([&] { return search->hasFocus(); }));
                search->selectAll();
                QTest::keyClicks(search, "same");
                REQUIRE(wait_for([&] { return model->rowCount() >= 2; }));
                for (int i{}; i <= row; ++i)
                    QTest::keyClick(search, Qt::Key_Down);
                if (const auto path{qEnvironmentVariable("TONEFERRY_TEST_SEARCH_CAPTURE")}; !path.isEmpty())
                {
                    REQUIRE(wait_for([&] { return search->property("isSuggestionListOpen").toBool(); }));
                    REQUIRE(wait_for([&] { return motion->state() == QAbstractAnimation::Stopped; }));
                    CAPTURE(window->isActiveWindow(), search->hasFocus(), model->rowCount());
                    REQUIRE(search->property("isSuggestionListOpen").toBool());
                    QAbstractItemView* popup{};
                    for (auto* view : window->findChildren<QAbstractItemView*>())
                        if (view->model() == model && view->isVisible())
                            popup = view;
                    REQUIRE(popup);
                    REQUIRE(popup->currentIndex() == model->index(row, 0));
                    REQUIRE(popup->grab().save(QStringLiteral("%1-selected-%2.png").arg(path).arg(row)));
                }
                REQUIRE(search->hasFocus());
                QTest::keyClick(search, Qt::Key_Return);
                const auto selected{[&] { return playback.state().snapshot_.queue_.playbackItem_ == items[row].id_; }};
                const bool ready{wait_for([&] { return selected() && add->isEnabled(); })};
                CAPTURE(selected(), add->isEnabled(), search->hasFocus(), device.starts_.load());
                REQUIRE(ready);
            }
            search->setFocus();
            search->selectAll();
            QTest::keyClicks(search, "same");
            REQUIRE(wait_for([&] { return model->rowCount() >= 2; }));
            list->setSelectedIndex(1);
            remove->click();
            REQUIRE(wait_for([&] { return list->model()->rowCount() == 1; }));
            CHECK(search->text() == QStringLiteral("same"));
            CHECK(suggestions().filter(QStringLiteral("Queue")).size() == 1);
        }
        REQUIRE(shell.shutdown());
    }
}

TEST_CASE("desktop settings scale Fluent text roles and restore the application font", "[desktop-settings]")
{
    auto&               registry{fluent::ThemeRegistry::instance()};
    const auto          previous{registry.fontScale()};
    const QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const fixture::FixtureKey  key{1};
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_,
                                       std::make_unique<RecordingOutput>(), directory.path().toStdString()};
    desktop::PlaybackViewModel playback{session};
    {
        desktop::LocalPlayback shell{session, playback, TONE_FERRY_SAMPLE};
        REQUIRE(shell.start());
        auto* window{playback_window()};
        REQUIRE(window);
        window->resize(960, 600);
        window->activateWindow();
        REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
        auto* pages{window->findChild<QTabWidget*>("localRoutes")};
        auto* settings{window->findChild<QWidget*>("localSettingsPage")};
        auto* scale{window->findChild<QComboBox*>("settingsFontScale")};
        auto* toggle{window->findChild<QWidget*>("settingsAccessibilityMode")};
        auto* animations{window->findChild<fluent::basicinput::ToggleSwitch*>("settingsAnimations")};
        auto* follow{window->findChild<QCheckBox*>("settingsFollowSystemMotion")};
        REQUIRE((animations && follow));
        auto* search{window->findChild<QLineEdit*>("desktopSearch")};
        auto* brand{window->findChild<QLabel*>("desktopBrand")};
        REQUIRE(brand);
        auto* skin{window->findChild<QPushButton*>("desktopTheme")};
        auto* menu{window->findChild<QMenu*>("themeMenu")};
        auto* more{window->findChild<QPushButton*>("settingsAppMenu")};
        auto* add{window->findChild<QPushButton*>("addLocalToQueue")};
        REQUIRE((pages && settings && scale && toggle && search && skin && menu && more && add));
        auto* appMenu{window->findChild<QMenu*>("settingsApplicationMenu")};
        auto* model{search->property("suggestionModel").value<QAbstractItemModel*>()};
        REQUIRE((appMenu && model));
        const auto path{directory.filePath(QStringLiteral("Été-音乐.flac"))};
        REQUIRE(QFile::copy(QString::fromUtf8(TONE_FERRY_SAMPLE), path));
        REQUIRE(select_file(*add, path));
        REQUIRE(wait_for([&] { return session.queue().size() == 1 && add->isEnabled(); }));
        pages->setCurrentWidget(settings);
        const auto capture{qEnvironmentVariable("TONEFERRY_TEST_FLUENT_FONT_CAPTURE")};
        int        pass{};
        for (int percent : {100, 125, 150, 175, 200, 100, 200})
        {
            CAPTURE(percent);
            /* en: The closing sweep repeats scales after a theme change. Keep both observations.
               zh_CN: 末轮换肤后重复验证字号，保留两轮画面。 */
            const auto frame{QStringLiteral("%1-%2-%3").arg(capture).arg(++pass).arg(percent)};
            window->activateWindow();
            scale->setFocus();
            REQUIRE(wait_for([&] { return scale->hasFocus(); }));
            if (session.font_scale() != percent)
            {
                const auto keyCode{percent == 100 ? Qt::Key_Home : percent == 200 ? Qt::Key_End : Qt::Key_Down};
                QTest::keyClick(scale, keyCode);
                REQUIRE(wait_for([&] { return session.font_scale() == percent && scale->isEnabled(); }));
            }
            REQUIRE(scale->hasFocus());
            CHECK(window->size() == QSize(960, 600));
            const auto expected{qRound(Typography::FontSize::Body * percent / 100.0)};
            CHECK(qFuzzyCompare(registry.fontScale(), percent / 100.0));
            for (const auto* name : {"settingsFontStatus", "settingsAppearanceStatus", "settingsSourceState"})
            {
                CAPTURE(name);
                auto* status{settings->findChild<fluent::textfields::Label*>(QString::fromLatin1(name))};
                REQUIRE(status);
                CHECK(status->wordWrap());
                CHECK(status->textFormat() == Qt::PlainText);
                CHECK(status->font().pixelSize() == expected);
            }
            CHECK(animations->font().pixelSize() == expected);
            CHECK(follow->font().pixelSize() == expected);
            CHECK(search->font().pixelSize() == expected);
            CHECK(brand->font().pixelSize() == expected);
            REQUIRE(QTest::qWaitFor(
                [&] {
                    return brand->width() >= brand->fontMetrics().horizontalAdvance(QStringLiteral("ToneFerry")) &&
                           brand->height() >= brand->fontMetrics().height();
                },
                500));
            if (percent == 100)
                CHECK(search->placeholderText() == QStringLiteral("Search songs, artists or albums"));
            if (percent == 200)
                CHECK(search->placeholderText() == QStringLiteral("Search music"));
            REQUIRE(QTest::qWaitFor(
                [&] {
                    return search->height() >= search->fontMetrics().height() &&
                           search->visibleRegion().boundingRect() == search->rect();
                },
                500));
            CHECK(std::abs(search->mapTo(window, search->rect().center()).x() - window->width() / 2) <= 2);
            toggle->setFocus();
            const bool toggleReady{QTest::qWaitFor(
                [&] {
                    return toggle->hasFocus() && toggle->visibleRegion().boundingRect() == toggle->rect() &&
                           toggle->height() >= toggle->fontMetrics().height() &&
                           toggle->width() >= toggle->sizeHint().width();
                },
                500)};
            CAPTURE(toggle->hasFocus(), toggle->visibleRegion().boundingRect().height(), toggle->height(),
                    toggle->fontMetrics().height(), toggle->width(), toggle->sizeHint().width());
            REQUIRE(toggleReady);
            CHECK(toggle->font().pixelSize() == expected);
            if (!capture.isEmpty())
                REQUIRE(window->grab().save(frame + QStringLiteral("-appearance.png")));
            for (auto* popup : {menu, appMenu})
            {
                (popup == menu ? skin : more)->click();
                REQUIRE(wait_for([&] { return popup->isVisible(); }));
                CHECK(popup->font().pixelSize() == expected);
                for (auto* action : popup->actions())
                {
                    if (action->isSeparator())
                        continue;
                    const auto rect{popup->actionGeometry(action)};
                    CHECK(rect.height() >= popup->fontMetrics().height());
                    CHECK(rect.width() >= popup->fontMetrics().horizontalAdvance(action->text()));
                }
                if (!capture.isEmpty() && popup == menu)
                {
                    QTest::qWait(220);
                    REQUIRE(menu->grab().save(frame + QStringLiteral("-menu.png")));
                }
                QTest::keyClick(popup, Qt::Key_Escape);
            }
            window->activateWindow();
            search->setFocus();
            REQUIRE(wait_for([&] { return search->hasFocus(); }));
            QTest::keyClicks(search, "flac");
            REQUIRE(wait_for([&] { return search->property("isSuggestionListOpen").toBool(); }));
            QAbstractItemView* suggestions{};
            for (auto* list : window->findChildren<QAbstractItemView*>())
                if (list->model() == model && list->isVisible())
                    suggestions = list;
            REQUIRE(suggestions);
            CHECK(suggestions->font().pixelSize() == expected);
            const auto row{suggestions->visualRect(model->index(0, 0))};
            CHECK(row.width() >= suggestions->fontMetrics().horizontalAdvance(model->index(0, 0).data().toString()));
            CHECK(row.height() >= suggestions->fontMetrics().boundingRect(QStringLiteral("Été-音乐.flac")).height());
            CHECK(suggestions->viewport()->rect().contains(row));
            if (!capture.isEmpty())
            {
                QTest::qWait(220);
                REQUIRE(suggestions->isVisible());
                REQUIRE(suggestions->viewport()->rect().contains(suggestions->visualRect(model->index(0, 0))));
                REQUIRE(window->grab().save(frame + QStringLiteral("-search.png")));
                REQUIRE(suggestions->grab().save(frame + QStringLiteral("-suggestions.png")));
            }
            QTest::keyClick(search, Qt::Key_Escape);
            QTest::keyClick(search, Qt::Key_Escape);
            if (percent == 175)
            {
                constexpr auto dark{domain::AppearanceTheme::Dark};
                menu->actions().at(static_cast<int>(dark))->trigger();
                REQUIRE(wait_for([&] {
                    return session.appearance() && session.appearance()->theme_ == dark && scale->isEnabled();
                }));
                CHECK(search->font().pixelSize() == expected);
                CHECK(brand->font().pixelSize() == expected);
                CHECK(toggle->font().pixelSize() == expected);
            }
        }
        /* en: Reproduce a late viewport contraction without moving focus a second time.
           zh_CN: 模拟视口延后收缩，期间不再次移动焦点。 */
        window->resize(960, 780);
        toggle->setFocus();
        const auto visible{
            [&] { return toggle->hasFocus() && toggle->visibleRegion().boundingRect() == toggle->rect(); }};
        REQUIRE(QTest::qWaitFor(visible, 500));
        window->resize(960, 600);
        REQUIRE(QTest::qWaitFor(visible, 500));
        REQUIRE(shell.shutdown());
    }
    CHECK(qFuzzyCompare(registry.fontScale(), previous));
}

TEST_CASE("desktop settings apply committed Fluent motion to menus switches and stage", "[desktop-settings]")
{
    using Mode   = fluent::MotionPolicy::Mode;
    using Motion = domain::ReducedMotion;
    auto&               policy{fluent::MotionPolicy::instance()};
    const auto          previous{policy.mode()};
    const QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const auto                profile{std::filesystem::path{directory.path().toStdString()}};
    const fixture::FixtureKey key{1};

    /* en: Use a window-local style hint rather than changing the desktop's accessibility settings.
       zh_CN: 用窗口局部样式模拟系统关闭动画，不修改用户桌面的无障碍偏好。 */
    class NoAnimations final : public QProxyStyle
    {
        int styleHint(StyleHint hint, const QStyleOption* option, const QWidget* widget,
                      QStyleHintReturn* data) const override
        {
            return hint == SH_Widget_Animation_Duration ? 0 : QProxyStyle::styleHint(hint, option, widget, data);
        }
    } noAnimations;

    Mode initialSystemMode{Mode::Full};
    for (bool restart : {false, true})
    {
        CAPTURE(restart);
        CHECK(policy.mode() == previous);
        arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_,
                                           std::make_unique<RecordingOutput>(), profile};
        desktop::PlaybackViewModel playback{session};
        desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
        REQUIRE(shell.start());
        auto* window{playback_window()};
        REQUIRE(window);
        window->activateWindow();
        REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
        auto* pages{window->findChild<QTabWidget*>("localRoutes")};
        auto* settings{window->findChild<QWidget*>("localSettingsPage")};
        auto* motion{window->findChild<fluent::basicinput::ToggleSwitch*>("settingsAnimations")};
        auto* reduce{window->findChild<fluent::basicinput::Button*>("fullscreenReduceMotion")};
        auto* expand{window->findChild<QPushButton*>("openFullscreenPlayback")};
        auto* back{window->findChild<QPushButton*>("closeFullscreenPlayback")};
        auto* idle{window->findChild<QTimer*>("fullscreenControlsIdle")};
        auto* skin{window->findChild<QPushButton*>("desktopTheme")};
        auto* menu{window->findChild<QMenu*>("themeMenu")};
        auto* toggle{window->findChild<QWidget*>("settingsAccessibilityMode")};
        REQUIRE((pages && settings && motion && reduce && expand && back && idle && skin && menu && toggle));
        const auto disabled{[&] {
            CHECK(policy.mode() == Mode::Disabled);
            CHECK(policy.resolvedDuration(150) == 0);
            CHECK_FALSE(policy.shouldAnimate(true, fluent::MotionPolicy::Kind::Continuous));
        }};
        auto*      follow{window->findChild<QCheckBox*>("settingsFollowSystemMotion")};
        REQUIRE(follow);
        pages->setCurrentWidget(settings);
        if (!restart)
        {
            REQUIRE(session.appearance()->motion_ == Motion::Off);
            CHECK_FALSE(follow->isChecked());
            CHECK(motion->isOn());
            CHECK(policy.mode() == Mode::Full);
            CHECK(policy.resolvedDuration(150) == 150);
            follow->click();
            REQUIRE(wait_for([&] { return session.appearance()->motion_ == Motion::System && motion->isEnabled(); }));
            const auto systemMode{policy.mode()};
            initialSystemMode = systemMode;
            expand->click();
            REQUIRE(back->isVisible());
            auto* controls{window->findChild<QFrame*>("playbackControls")};
            REQUIRE(controls);
            REQUIRE(controls->graphicsEffect());
            if (systemMode == Mode::Full)
            {
                REQUIRE(idle->isActive());
                REQUIRE(QMetaObject::invokeMethod(idle, "timeout"));
                CHECK(controls->graphicsEffect()->isEnabled());
            }
            window->setStyle(&noAnimations);
            disabled();
            CHECK_FALSE(motion->isOn());
            CHECK(reduce->isChecked());
            CHECK(follow->isChecked());
            CHECK_FALSE(idle->isActive());
            CHECK(controls->isVisible());
            CHECK_FALSE(controls->graphicsEffect()->isEnabled());
            CHECK(session.appearance()->motion_ == Motion::System);
            window->setStyle(nullptr);
            CHECK(policy.mode() == systemMode);
            back->click();
            if (!motion->isOn())
            {
                motion->setFocus();
                QTest::keyClick(motion, Qt::Key_Space);
                REQUIRE(wait_for([&] { return motion->isOn() && motion->isEnabled(); }));
            }
            motion->setFocus();
            QTest::keyClick(motion, Qt::Key_Space);
            CHECK(policy.mode() == Mode::Full);
            REQUIRE(wait_for([&] { return reduce->isChecked() && motion->isEnabled(); }));
        }
        REQUIRE(session.appearance()->motion_ == Motion::On);
        CHECK_FALSE(motion->isOn());
        CHECK_FALSE(follow->isChecked());
        disabled();
        expand->click();
        REQUIRE(back->isVisible());
        CHECK_FALSE(idle->isActive());
        back->click();
        if (restart)
        {
            const auto still{[](QWidget* widget) {
                for (auto* animation : widget->findChildren<QAbstractAnimation*>())
                    CHECK(animation->state() != QAbstractAnimation::Running);
            }};
            skin->click();
            REQUIRE(menu->isVisible());
            still(menu);
            QTest::keyClick(menu, Qt::Key_Escape);
            window->activateWindow();
            REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
            QTest::mouseClick(toggle, Qt::LeftButton);
            REQUIRE(wait_for([&] { return toggle->property("isOn").toBool() && toggle->isEnabled(); }));
            CHECK(toggle->property("knobPosition").toDouble() == 1.0);
            still(toggle);
            motion->setFocus();
            QTest::keyClick(motion, Qt::Key_Space);
            disabled();
            REQUIRE(wait_for([&] { return session.appearance()->motion_ == Motion::Off && motion->isEnabled(); }));
            CHECK(policy.mode() == Mode::Full);
            CHECK(motion->isOn());
            follow->click();
            REQUIRE(wait_for([&] { return session.appearance()->motion_ == Motion::System && motion->isEnabled(); }));
            CHECK(policy.mode() == initialSystemMode);
        }
        REQUIRE(shell.shutdown());
    }
    CHECK(policy.mode() == previous);
}

TEST_CASE("home opens diagnostics when the data directory is a file", "[desktop-settings][desktop-startup-ux]")
{
    const QTemporaryDir directory;
    REQUIRE(directory.isValid());
    QFile blocked{directory.filePath(QStringLiteral("not-a-directory"))};
    REQUIRE(blocked.open(QIODevice::WriteOnly));
    blocked.close();
    arch::LocalPlaybackSession session{
        TONE_FERRY_WORKER, {}, std::nullopt, std::make_unique<RecordingOutput>(), blocked.fileName().toStdString()};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    const auto                 started{shell.start()};
    REQUIRE_FALSE(started);
    REQUIRE(started.error().messageKey_.starts_with("database."));
    auto* window{playback_window()};
    REQUIRE(window);
    auto* primary{window->findChild<QPushButton*>("homePrimaryAction")};
    auto* storage{window->findChild<QLabel*>("diagnosticsStorageStatus")};
    auto* open{window->findChild<QPushButton*>("openLocalFile")};
    REQUIRE((primary && storage && open));
    REQUIRE(primary->isVisible());
    CHECK(primary->text() == QStringLiteral("View diagnostics"));
    primary->click();
    CHECK(storage->isVisible());
    CHECK_FALSE(open->isEnabled());
    REQUIRE(shell.shutdown());
}

TEST_CASE("desktop without a signed source previews themes from both mouse entry points",
          "[desktop-settings][desktop-startup-ux]")
{
    const QTemporaryDir directory;
    REQUIRE(directory.isValid());
    arch::LocalPlaybackSession session{
        TONE_FERRY_WORKER, {}, std::nullopt, std::make_unique<RecordingOutput>(), directory.path().toStdString()};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE_FALSE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    window->activateWindow();
    REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
    auto* nav{window->findChild<QFrame*>("workspaceNavigation")};
    auto* pages{window->findChild<QTabWidget*>("localRoutes")};
    auto* skin{window->findChild<QPushButton*>("desktopTheme")};
    auto* menu{window->findChild<QMenu*>("themeMenu")};
    auto* choices{window->findChild<QButtonGroup*>("settingsThemeChoices")};
    REQUIRE((nav && pages && skin && menu && choices));
    const auto click{[&](QWidget* target) {
        REQUIRE(target);
        CAPTURE(target->objectName().toStdString());
        REQUIRE(target->isVisible());
        REQUIRE(target->isEnabled());
        const auto point{target->mapTo(window, target->rect().center())};
        auto*      hit{window->childAt(point)};
        REQUIRE((hit == target || target->isAncestorOf(hit)));
        QTest::mouseClick(window->windowHandle(), Qt::LeftButton, Qt::NoModifier, point);
    }};
    auto*      primary{window->findChild<QPushButton*>("homePrimaryAction")};
    REQUIRE(primary);
    CHECK(primary->text() == QStringLiteral("View source settings"));
    auto* missingSource{window->findChild<QLabel*>("settingsSourceState")};
    REQUIRE(missingSource);
    CHECK(missingSource->text().contains(QStringLiteral("Repair")));
    auto* bar{window->findChild<QFrame*>("playbackControls")};
    REQUIRE(bar);
    for (const auto* id :
         {"previousPlayback", "pausePlayback", "nextPlayback", "stopPlayback", "playbackShuffle", "playbackRepeat",
          "playbackMuted", "playbackVolume", "playbackProgress", "openPlaybackQueue", "favoritePlayback"})
    {
        CAPTURE(id);
        auto* control{bar->findChild<QWidget*>(QString::fromLatin1(id))};
        REQUIRE(control);
        CHECK(control->isVisible());
        CHECK_FALSE(control->isEnabled());
        CHECK(control->visibleRegion().boundingRect() == control->rect());
    }
    for (const auto* id : {"openOutputSettings", "openFullscreenPlayback"})
    {
        auto* action{bar->findChild<QPushButton*>(QString::fromLatin1(id))};
        REQUIRE(action);
        CHECK(action->isVisible());
        CHECK(action->isEnabled());
    }
    if (const auto path{qEnvironmentVariable("TONEFERRY_TEST_NO_SOURCE_CAPTURE")}; !path.isEmpty())
        REQUIRE(bar->grab().save(path));
    click(bar->findChild<QPushButton*>("openFullscreenPlayback"));
    for (const auto* id : {"fullscreenFavorite", "fullscreenTrackSource", "fullscreenLyricsTiming"})
    {
        CAPTURE(id);
        auto* action{window->findChild<QPushButton*>(QString::fromLatin1(id))};
        REQUIRE(action);
        CHECK(action->isVisible());
        CHECK_FALSE(action->isEnabled());
    }
    auto* stage{window->findChild<QWidget*>("fullscreenPlayback")};
    REQUIRE(stage);
    QTest::mouseClick(stage, Qt::LeftButton, Qt::NoModifier, QPoint{10, 100});
    REQUIRE(stage->hasFocus());
    if (!QAccessible::isActive() && !window->property("accessibilityMode").toBool())
        CHECK_FALSE(stage->property("toneferryFocused").toBool());
    auto* leave{window->findChild<QPushButton*>("closeFullscreenPlayback")};
    REQUIRE(leave);
    leave->setFocus();
    QTest::keyClick(leave, Qt::Key_Backtab);
    REQUIRE(stage->hasFocus());
    CHECK(stage->property("toneferryFocused").toBool());
    leave->setFocus();
    if (const auto path{qEnvironmentVariable("TONEFERRY_TEST_EMPTY_STAGE_CAPTURE")}; !path.isEmpty())
        REQUIRE(window->grab().save(path));
    click(window->findChild<QPushButton*>("closeFullscreenPlayback"));
    click(primary);
    auto* source{window->findChild<QLabel*>("settingsSourceState")};
    REQUIRE(source);
    REQUIRE(wait_for([&] { return source->isVisible(); }));
    CHECK(source->text().contains(QStringLiteral("restart ToneFerry")));
    for (const auto& route : {QStringLiteral("Home"), QStringLiteral("Settings")})
        for (auto* button : nav->findChildren<QPushButton*>())
            if (button->accessibleName() == route)
                click(button);
    REQUIRE(wait_for([&] { return pages->currentIndex() == 3; }));
    const auto category{[&](const QString& name, const char* field) {
        for (auto* button : pages->currentWidget()->findChildren<QPushButton*>())
            if (button->property("toneferryRoute").toBool() && button->text() == name)
            {
                click(button);
                REQUIRE(button->isChecked());
                auto* rail{button->parentWidget()};
                auto* marker{rail->findChild<QFrame*>("routeSelectionIndicator")};
                auto* motion{rail->findChild<QAbstractAnimation*>("routeSelectionMotion")};
                REQUIRE(motion);
                if (motion->state() == QAbstractAnimation::Running)
                    motion->setCurrentTime(motion->duration());
                REQUIRE(marker);
                CHECK(marker->isVisible());
                CHECK(marker->size() == QSize(3, 20));
                CHECK(marker->x() == button->x() + 3);
                CHECK(std::abs(marker->geometry().center().y() - button->geometry().center().y()) <= 1);
                auto* target{pages->currentWidget()->findChild<QWidget*>(field)};
                REQUIRE(target);
                REQUIRE(target->isVisible());
                return;
            }
        FAIL("Missing settings category");
    }};
    category(QStringLiteral("Sources"), "settingsSourceState");
    category(QStringLiteral("Devices"), "settingsOpenedOutput");
    category(QStringLiteral("Diagnostics"), "diagnosticsStorageStatus");
    category(QStringLiteral("Appearance"), "settingsFontScale");
    auto* more{window->findChild<QPushButton*>("settingsAppMenu")};
    auto* appMenu{window->findChild<QMenu*>("settingsApplicationMenu")};
    REQUIRE((more && appMenu));
    more->setFocus();
    click(more);
    REQUIRE(appMenu->isVisible());
    REQUIRE(appMenu->window() == window);
    REQUIRE(appMenu->actions().size() == 4);
    CHECK_FALSE(appMenu->actions().first()->isEnabled());
    CHECK(appMenu->activeAction() == appMenu->actions().at(1));
    QTest::keyClick(appMenu, Qt::Key_Escape);
    CHECK_FALSE(appMenu->isVisible());
    CHECK(window->focusWidget() == more);
    click(more);
    REQUIRE(appMenu->isVisible());
    auto* search{window->findChild<QLineEdit*>("desktopSearch")};
    click(search);
    CHECK(search->hasFocus());
    CHECK_FALSE(appMenu->isVisible());
    more->setFocus();
    QTest::keyClick(more, Qt::Key_Space);
    REQUIRE(appMenu->isVisible());
    QTest::keyClick(appMenu, Qt::Key_K, Qt::ControlModifier);
    CHECK(search->hasFocus());
    CHECK_FALSE(appMenu->isVisible());
    auto* preview{window->findChild<QLabel*>("settingsAppearanceStatus")};
    auto* scale{window->findChild<QComboBox*>("settingsFontScale")};
    auto* accessibility{window->findChild<fluent::basicinput::ToggleSwitch*>("settingsAccessibilityMode")};
    REQUIRE((preview && scale && accessibility));
    CHECK(preview->isVisible());
    CHECK(scale->isEnabled());
    CHECK(accessibility->isEnabled());
    const auto savedScale{session.font_scale()};
    click(skin);
    REQUIRE(wait_for([&] { return menu->isVisible(); }));
    REQUIRE(menu->actions().size() == 4);
    auto* dark{menu->actions().at(2)};
    QTest::mouseClick(window->windowHandle(), Qt::LeftButton, Qt::NoModifier,
                      menu->mapTo(window, menu->actionGeometry(dark).center()));
    REQUIRE(wait_for([&] { return !menu->isVisible(); }));
    CHECK(dark->isChecked());
    CHECK(choices->checkedId() == 2);
    const auto darkBackground{window->palette().window().color()};
    click(choices->button(1));
    CHECK(choices->checkedId() == 1);
    CHECK(menu->actions().at(1)->isChecked());
    CHECK(window->palette().window().color().lightness() > darkBackground.lightness());
    CHECK(preview->text().contains(QStringLiteral("Preview only")));
    accessibility->setFocus();
    REQUIRE(wait_for([&] { return accessibility->hasFocus(); }));
    click(accessibility);
    CHECK(window->property("accessibilityMode").toBool());
    scale->setFocus();
    REQUIRE(wait_for([&] { return scale->hasFocus(); }));
    QTest::keyClick(scale, Qt::Key_End);
    CHECK(scale->currentData().toInt() == 200);
    CHECK(qFuzzyCompare(fluent::ThemeRegistry::instance().fontScale(), 2.0));
    QTest::keyClick(scale, Qt::Key_Home);
    CHECK(qFuzzyCompare(fluent::ThemeRegistry::instance().fontScale(), 1.0));
    CHECK(session.font_scale() == savedScale);
    CHECK(choices->checkedId() == 1);
    REQUIRE(session.appearance());
    CHECK_FALSE(session.appearance()->accessibilityMode_);
    CHECK(session.appearance()->theme_ == domain::AppearanceTheme::System);
    REQUIRE(shell.shutdown());
}

TEST_CASE("desktop settings gate all appearance controls until the shared save settles", "[desktop-settings]")
{
    const QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const fixture::FixtureKey  key{1};
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_,
                                       std::make_unique<RecordingOutput>(), directory.path().toStdString()};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    auto* pages{window->findChild<QTabWidget*>("localRoutes")};
    auto* settings{window->findChild<QWidget*>("localSettingsPage")};
    auto* toggle{window->findChild<QWidget*>("settingsAccessibilityMode")};
    auto* choices{window->findChild<QButtonGroup*>("settingsThemeChoices")};
    auto* menu{window->findChild<QMenu*>("themeMenu")};
    auto* skin{window->findChild<QPushButton*>("desktopTheme")};
    auto* motion{window->findChild<fluent::basicinput::ToggleSwitch*>("settingsAnimations")};
    auto* stageMotion{window->findChild<fluent::basicinput::Button*>("fullscreenReduceMotion")};
    auto* follow{window->findChild<QCheckBox*>("settingsFollowSystemMotion")};
    REQUIRE(follow);
    auto* scale{window->findChild<QComboBox*>("settingsFontScale")};
    REQUIRE((pages && settings && toggle && choices && menu && skin && motion && stageMotion && scale));
    pages->setCurrentWidget(settings);
    window->activateWindow();
    auto* dark{choices->button(static_cast<int>(domain::AppearanceTheme::Dark))};
    REQUIRE(dark);
    dark->setFocus();
    REQUIRE(wait_for([&] { return dark->hasFocus(); }));
    const auto check{[&](bool enabled) {
        CHECK(toggle->isEnabled() == enabled);
        CHECK(skin->isEnabled() == enabled);
        CHECK(motion->isEnabled() == enabled);
        CHECK(stageMotion->isEnabled() == enabled);
        CHECK(follow->isEnabled() == enabled);
        CHECK(scale->isEnabled() == enabled);
        for (auto* button : choices->buttons())
            CHECK(button->isEnabled() == enabled);
        for (auto* action : menu->actions())
            CHECK(action->isEnabled() == enabled);
    }};
    const auto db{open_queue_probe(directory.path().toStdString())};
    REQUIRE(sqlite3_exec(db.get(), "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK);
    dark->click();
    check(false);
    QTest::mouseClick(toggle, Qt::LeftButton);
    REQUIRE(sqlite3_exec(db.get(), "ROLLBACK", nullptr, nullptr, nullptr) == SQLITE_OK);
    REQUIRE(wait_for([&] { return session.appearance()->theme_ == domain::AppearanceTheme::Dark; }));
    check(true);
    CHECK_FALSE(toggle->property("isOn").toBool());
    CHECK_FALSE(session.appearance()->accessibilityMode_);
    scale->setFocus();
    QTest::keyClick(scale, Qt::Key_Down);
    check(false);
    REQUIRE(wait_for([&] { return session.font_scale() == 125 && scale->isEnabled(); }));
    check(true);
    CHECK(scale->hasFocus());
    toggle->setFocus();
    QTest::keyClick(toggle, Qt::Key_Space);
    check(false);
    REQUIRE(wait_for([&] { return session.appearance()->accessibilityMode_; }));
    check(true);
    CHECK(toggle->hasFocus());
    REQUIRE(sqlite3_exec(db.get(),
                         "CREATE TRIGGER reject_accessibility BEFORE UPDATE ON settings "
                         "WHEN NEW.key='appearance.accessibilityMode' BEGIN SELECT RAISE(ABORT,'test'); END;",
                         nullptr, nullptr, nullptr) == SQLITE_OK);
    QTest::keyClick(toggle, Qt::Key_Space);
    check(false);
    REQUIRE(wait_for([&] { return toggle->isEnabled(); }));
    check(true);
    CHECK(toggle->hasFocus());
    CHECK(toggle->property("isOn").toBool());
    CHECK(session.appearance()->accessibilityMode_);
    REQUIRE(sqlite3_exec(db.get(), "DROP TRIGGER reject_accessibility", nullptr, nullptr, nullptr) == SQLITE_OK);
    REQUIRE(shell.shutdown());
}

TEST_CASE("desktop settings enable navigation focus outlines only in accessibility mode", "[desktop-settings]")
{
    const QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const fixture::FixtureKey  key{1};
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_,
                                       std::make_unique<RecordingOutput>(), directory.path().toStdString()};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    window->activateWindow();
    REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
    window->resize(GENERATE(960, 1280), 720);
    QApplication::processEvents();
    auto* nav{window->findChild<QFrame*>(QStringLiteral("workspaceNavigation"))};
    REQUIRE(nav);
    const auto links{nav->findChildren<QPushButton*>()};
    const auto selected{std::ranges::find_if(links, [](const auto* link) { return link->isChecked(); })};
    REQUIRE(selected != links.end());
    auto* home{*selected};
    auto* expand{window->findChild<QPushButton*>(QStringLiteral("openFullscreenPlayback"))};
    auto* back{window->findChild<QPushButton*>(QStringLiteral("closeFullscreenPlayback"))};
    auto* timer{window->findChild<QTimer*>(QStringLiteral("fullscreenControlsIdle"))};
    REQUIRE((expand && back && timer));
    const auto edge{[&] {
        const auto image{home->grab().toImage()};
        return image.pixelColor(image.width() / 2, 0);
    }};
    home->clearFocus();
    const auto idle{edge()};
    QTest::mouseClick(home, Qt::LeftButton);
    CHECK(edge() == idle);
    REQUIRE(home->hasFocus());
    const auto clicked{home->grab().toImage()};
    QTest::keyClick(home, Qt::Key_Tab);
    auto* next{window->focusWidget()};
    REQUIRE((next && next != home && nav->isAncestorOf(next)));
    const auto keyboardFill{next->grab().toImage()};
    QTest::keyClick(next, Qt::Key_Tab, Qt::ShiftModifier);
    REQUIRE(home->hasFocus());
    CHECK(keyboardFill != next->grab().toImage());
    const auto tabbed{home->grab().toImage()};
    if (const auto path{qEnvironmentVariable("TONEFERRY_TEST_ACC_CAPTURE")}; !path.isEmpty())
    {
        REQUIRE(clicked.save(path + QStringLiteral("-click.png")));
        REQUIRE(tabbed.save(path + QStringLiteral("-tab.png")));
    }
    /* en: A native inner rectangle is invisible to a border-only sample. Compare the entire
       selected tile after a real keyboard round trip, including its icon and label.
       zh_CN: 仅采样外边框无法发现原生内框。实际键盘往返后比较整个选中项，包括图标和文字。 */
    CHECK(clicked == tabbed);
    const auto settings{std::ranges::find_if(
        links, [](const auto* button) { return button->accessibleName() == QStringLiteral("Settings"); })};
    REQUIRE(settings != links.end());
    for (qsizetype i{}; i < links.size() && !(*settings)->hasFocus(); ++i)
    {
        REQUIRE(window->focusWidget());
        QTest::keyClick(window->focusWidget(), Qt::Key_Tab);
    }
    REQUIRE((*settings)->hasFocus());
    QTest::keyClick(*settings, Qt::Key_Space);
    REQUIRE((*settings)->isChecked());
    const auto selectedByKeyboard{(*settings)->grab().toImage()};
    QTest::mouseClick(*settings, Qt::LeftButton);
    CHECK((*settings)->grab().toImage() == selectedByKeyboard);
    if (const auto path{qEnvironmentVariable("TONEFERRY_TEST_ACC_CAPTURE")}; !path.isEmpty())
        REQUIRE(selectedByKeyboard.save(path + QStringLiteral("-settings-tab.png")));
    auto* toggle{window->findChild<QWidget*>(QStringLiteral("settingsAccessibilityMode"))};
    REQUIRE(toggle);
    CHECK_FALSE(toggle->property("isOn").toBool());
    for (bool enabled : {true, false})
    {
        REQUIRE(wait_for([&] { return QApplication::activeWindow() == window && window->focusWidget(); }));
        QTest::keyClick(window->focusWidget(), Qt::Key_Comma, Qt::ControlModifier);
        REQUIRE(toggle->isVisible());
        auto* category{qobject_cast<QPushButton*>(window->focusWidget())};
        REQUIRE(category);
        const auto categoryEdge{[&] {
            const auto image{category->grab().toImage()};
            return image.pixelColor(image.width() / 2, 0);
        }};
        const auto focused{categoryEdge()};
        category->clearFocus();
        CHECK((focused != categoryEdge()) == !enabled);
        category->setFocus(Qt::TabFocusReason);
        if (const auto path{qEnvironmentVariable("TONEFERRY_TEST_ACC_CAPTURE")}; !path.isEmpty())
        {
            QTest::qWait(250);
            REQUIRE(window->grab().save(path + (enabled ? QStringLiteral("-off.png") : QStringLiteral("-on.png"))));
        }
        QTest::mouseClick(toggle, Qt::LeftButton);
        REQUIRE(wait_for([&] { return toggle->property("isOn").toBool() == enabled; }));
        QTest::mouseClick(home, Qt::LeftButton);
        REQUIRE(home->isChecked());
        REQUIRE(wait_for([&] { return home->hasFocus(); }));
        CHECK((edge() != idle) == enabled);
        home->clearFocus();
        CHECK(edge() == idle);
        home->setFocus(Qt::TabFocusReason);
        CHECK((edge() != idle) == enabled);
        expand->click();
        REQUIRE(back->isVisible());
        CHECK(timer->isActive() == !enabled);
        back->click();
        REQUIRE(home->isVisible());
    }
    REQUIRE(shell.shutdown());
}

TEST_CASE("desktop settings focus rings meet UI-08 across themes", "[desktop-settings]")
{
    const QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const fixture::FixtureKey  key{1};
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_,
                                       std::make_unique<RecordingOutput>(), directory.path().toStdString()};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    window->activateWindow();
    REQUIRE(wait_for([&] { return QApplication::activeWindow() == window && QApplication::focusWidget(); }));
    window->resize(1400, 900);
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Comma, Qt::ControlModifier);
    auto* page{window->findChild<QWidget*>(QStringLiteral("localSettingsPage"))};
    auto* choices{window->findChild<QButtonGroup*>(QStringLiteral("settingsThemeChoices"))};
    auto* appearance{qobject_cast<QPushButton*>(window->focusWidget())};
    REQUIRE((page && choices && appearance));
    auto* accessibility{page->findChild<QWidget*>(QStringLiteral("settingsAccessibilityMode"))};
    REQUIRE(accessibility);
    QTest::mouseClick(accessibility, Qt::LeftButton);
    REQUIRE(wait_for([&] { return accessibility->property("isOn").toBool(); }));
    const auto luminance{[](QColor color) {
        const auto linear{[](double c) { return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); }};
        return 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF()) + 0.0722 * linear(color.blueF());
    }};
    const auto contrast{[&](QColor first, QColor second) {
        const auto a{luminance(first)};
        const auto b{luminance(second)};
        return (std::max(a, b) + 0.05) / (std::min(a, b) + 0.05);
    }};
    const auto checkText{[&](QWidget& widget, QRect region) {
        CAPTURE(widget.objectName().toStdString(), widget.isEnabled(), widget.underMouse());
        REQUIRE(widget.visibleRegion().contains(region));
        const auto image{window->grab(QRect(widget.mapTo(window, region.topLeft()), region.size())).toImage()};
        std::unordered_map<QRgb, int> counts;
        for (int y{}; y < image.height(); ++y)
            for (int x{}; x < image.width(); ++x)
                ++counts[image.pixel(x, y)];
        REQUIRE_FALSE(counts.empty());
        /* en: Sample inside the text band, excluding borders and indicators. The dominant color
         * is the fill; repeated glyph pixels screen out isolated rendering artifacts.
         * zh_CN: 在文字带内采样，排除边框和指示图标。出现最多的颜色为底色，
         * 仅用重复出现的字形像素估算对比度，避免孤立渲染噪点。
         */
        const auto background{std::ranges::max_element(counts, {}, &decltype(counts)::value_type::second)->first};
        double     ratio{};
        for (const auto& [pixel, count] : counts)
            if (count >= 2)
                ratio = std::max(ratio, contrast(QColor{background}, QColor{pixel}));
        CHECK(ratio >= 4.5);
    }};
    const auto checkHover{[&](QWidget& widget, QRect region) {
        /* en: Deliver widget enter/leave events directly; Wayland does not reliably warp the cursor.
         * zh_CN: 直接交付控件进入和离开事件，避免依赖 Wayland 无法稳定执行的指针移动。
         */
        const auto  center{widget.rect().center()};
        QEnterEvent enter{QPointF{center}, QPointF{widget.mapTo(window, center)}, QPointF{widget.mapToGlobal(center)}};
        QCoreApplication::sendEvent(&widget, &enter);
        REQUIRE(widget.underMouse());
        checkText(widget, region);
        QEvent leave{QEvent::Leave};
        QCoreApplication::sendEvent(&widget, &leave);
        REQUIRE_FALSE(widget.underMouse());
    }};
    const auto checkRing{[&](QWidget* control, QWidget* frame, bool checkIdleBorder = false) {
        REQUIRE(control->isVisible());
        CAPTURE(control->objectName().toStdString());
        control->setFocus(Qt::TabFocusReason);
        REQUIRE(
            wait_for([&] { return control->hasFocus() && frame->visibleRegion().boundingRect() == frame->rect(); }));
        /* en: Align the top edge to a device row at quarter scales. A 2 DIP ring at 125% fills
         * two rows and blends into a third; never resample that transition as ink or background.
         * zh_CN: 四分之一档缩放时让顶边对齐物理像素行。125% 下 2 个逻辑像素的焦点环
         * 覆盖两整行和一个混色行；不把过渡行重采样为环色或背景色。 */
        constexpr int kInset{4};
        const auto    edge{[&] {
            const auto start{frame->mapTo(window, QPoint{frame->width() / 2, -kInset})};
            return window->grab(QRect(start, QSize(1, 2 * kInset))).toImage();
        }};
        const auto    image{edge()};
        const auto    scale{image.devicePixelRatio()};
        const auto    top{qRound(kInset * scale)};
        const auto    ring{image.pixelColor(0, top)};
        for (int row{1}; row < qFloor(2 * scale); ++row)
            CHECK(image.pixelColor(0, top + row) == ring);
        for (int row : {top - 1, top + qCeil(2 * scale)})
            CHECK(contrast(ring, image.pixelColor(0, row)) >= 3.0);
        control->clearFocus();
        const auto idle{edge()};
        CHECK(idle.pixelColor(0, top) != ring);
        if (checkIdleBorder)
            CHECK(contrast(idle.pixelColor(0, top), idle.pixelColor(0, top - 1)) >= 3.0);
    }};
    auto*      feedback{page->findChild<QLabel*>(QStringLiteral("settingsAppearanceStatus"))};
    REQUIRE(feedback);
    const auto db{open_queue_probe(directory.path().toStdString())};
    using Theme = domain::AppearanceTheme;
    for (auto theme : {Theme::Light, Theme::Dark, Theme::HighContrast})
    {
        CAPTURE(theme);
        appearance->click();
        auto* tile{choices->button(static_cast<int>(theme))};
        REQUIRE(tile);
        tile->click();
        REQUIRE(wait_for([&] { return tile->isEnabled() && choices->checkedButton() == tile; }));
        REQUIRE(session.appearance());
        REQUIRE(session.appearance()->theme_ == theme);
        auto* brand{window->findChild<QLabel*>(QStringLiteral("desktopBrand"))};
        REQUIRE(brand);
        checkText(*brand, brand->rect());
        checkRing(tile, tile->parentWidget());
        REQUIRE(sqlite3_exec(db.get(),
                             "CREATE TRIGGER reject_appearance BEFORE UPDATE ON settings "
                             "WHEN NEW.key='appearance.reduceMotion' BEGIN SELECT RAISE(ABORT,'test'); END;",
                             nullptr, nullptr, nullptr) == SQLITE_OK);
        choices->button(static_cast<int>(theme == Theme::Dark ? Theme::Light : Theme::Dark))->click();
        REQUIRE(feedback->text().contains(QStringLiteral("Saving")));
        REQUIRE(wait_for([&] { return feedback->text().contains(QStringLiteral("could not be saved")); }));
        REQUIRE(session.appearance()->theme_ == theme);
        checkText(*feedback, feedback->rect());
        REQUIRE(sqlite3_exec(db.get(), "DROP TRIGGER reject_appearance", nullptr, nullptr, nullptr) == SQLITE_OK);
        const auto categories{appearance->parentWidget()->findChildren<QPushButton*>()};
        REQUIRE(categories.size() == 4);
        int checked{};
        for (auto* category : categories)
        {
            category->click();
            checkRing(category, category);
            checkHover(*category, category->rect().adjusted(8, 5, -8, -5));
            for (const auto* name : {"settingsFontScale", "settingsAnimations", "settingsLocalProvider",
                                     "diagnosticsCheckStorage", "diagnosticsCopy"})
            {
                auto* control{page->findChild<QWidget*>(QString::fromLatin1(name))};
                REQUIRE(control);
                if (control->isVisible())
                {
                    checkRing(control, control->parentWidget(), true);
                    const auto region{control->rect().adjusted(7, 5, qobject_cast<QComboBox*>(control) ? -24 : -7, -5)};
                    checkHover(*control, region);
                    control->setEnabled(false);
                    checkText(*control, region);
                    control->setEnabled(true);
                    ++checked;
                }
            }
        }
        CHECK(checked == 5);
    }
    REQUIRE(shell.shutdown());
}

TEST_CASE("desktop settings categories expose keyboard focus and accessible selection", "[desktop-settings]")
{
    const bool narrow{GENERATE(false, true)};
    CAPTURE(narrow);
    const QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const fixture::FixtureKey  key{1};
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_,
                                       std::make_unique<RecordingOutput>(), directory.path().toStdString()};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    window->activateWindow();
    REQUIRE(wait_for([&] { return QApplication::activeWindow() == window && QApplication::focusWidget(); }));
    if (narrow)
    {
        auto* scale{window->findChild<QComboBox*>(QStringLiteral("settingsFontScale"))};
        REQUIRE(scale);
        scale->setFocus();
        QTest::keyClick(scale, Qt::Key_End);
        REQUIRE(wait_for([&] { return session.font_scale() == 200 && scale->isEnabled(); }));
        window->resize(960, 600);
    }
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Comma, Qt::ControlModifier);
    auto* page{window->findChild<QWidget*>(QStringLiteral("localSettingsPage"))};
    REQUIRE((page && page->isVisible()));
    const auto checkFocus{[&](QWidget* control) {
        QApplication::processEvents();
        REQUIRE(control->hasFocus());
        CAPTURE(control->objectName().toStdString());
        REQUIRE(QTest::qWaitFor([&] { return control->visibleRegion().boundingRect() == control->rect(); }, 500));
        CHECK(control->hasFocus());
        if (narrow)
            CHECK(window->size() == QSize(960, 600));
    }};
    const auto category{[&](const QString& name, const QString& field, bool selected = false) {
        auto* button{qobject_cast<QPushButton*>(window->focusWidget())};
        REQUIRE(button);
        auto* accessible{QAccessible::queryAccessibleInterface(button)};
        REQUIRE(accessible);
        REQUIRE(accessible->text(QAccessible::Name).toStdString() == name.toStdString());
        CHECK(accessible->role() == QAccessible::CheckBox);
        CHECK(accessible->state().focused);
        CHECK(accessible->state().checkable);
        CHECK(accessible->state().checked == selected);
        if (!selected)
        {
            checkFocus(button);
            QTest::keyClick(button, Qt::Key_Space);
        }
        checkFocus(button);
        CHECK(accessible->state().checked);
        auto* content{page->findChild<QWidget*>(field)};
        REQUIRE((content && content->isVisible()));
        if (const auto path{qEnvironmentVariable("TONEFERRY_TEST_FLUENT_FONT_CAPTURE")}; !path.isEmpty() && !narrow)
            REQUIRE(window->grab().save(path + QStringLiteral("-category-") + name + QStringLiteral(".png")));
        return button;
    }};

    auto* appearance{category(QStringLiteral("Appearance"), QStringLiteral("settingsFontScale"), true)};
    if (narrow)
    {
        const bool rapid{GENERATE(false, true)};
        CAPTURE(rapid);
        auto* motion{page->findChild<fluent::basicinput::ToggleSwitch*>(QStringLiteral("settingsAnimations"))};
        REQUIRE(motion);
        REQUIRE(motion->visibleRegion().boundingRect() != motion->rect());
        do
        {
            REQUIRE(window->focusWidget());
            QTest::keyClick(window->focusWidget(), Qt::Key_Tab);
            if (!rapid)
                QApplication::processEvents();
        }
        while (!motion->hasFocus() && !appearance->hasFocus());
        checkFocus(motion);
        CHECK(motion->parentWidget()->visibleRegion().boundingRect() == motion->parentWidget()->rect());
        QTest::keyClick(motion, Qt::Key_Comma, Qt::ControlModifier);
        checkFocus(appearance);
    }
    QTest::keyClick(appearance, Qt::Key_Tab);
    auto* sources{category(QStringLiteral("Sources"), QStringLiteral("settingsLocalProvider"))};
    CHECK_FALSE(appearance->isChecked());
    QTest::keyClick(sources, Qt::Key_Tab);
    auto* devices{category(QStringLiteral("Devices"), QStringLiteral("settingsOpenedOutput"))};
    CHECK_FALSE(sources->isChecked());
    QTest::keyClick(devices, Qt::Key_Tab);
    auto* diagnostics{category(QStringLiteral("Diagnostics"), QStringLiteral("diagnosticsCheckStorage"))};
    CHECK_FALSE(devices->isChecked());
    QTest::keyClick(diagnostics, Qt::Key_Tab, Qt::ShiftModifier);
    checkFocus(devices);
    CHECK(diagnostics->isChecked());
    QTest::keyClick(devices, Qt::Key_Comma, Qt::ControlModifier);
    checkFocus(diagnostics);
    REQUIRE(shell.shutdown());
}

TEST_CASE("Closing Devices cancels discovery and joins before shutdown", "[desktop-settings][desktop-startup-ux]")
{
    const QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const fixture::FixtureKey  key{1};
    std::atomic_bool           entered{}, cancelled{};
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER,
                                       signed_provider(key),
                                       key.publicKey_,
                                       std::make_unique<RecordingOutput>(),
                                       directory.path().toStdString(),
                                       {},
                                       [&](std::stop_token stop) {
                                           std::mutex                  mutex;
                                           std::unique_lock            lock{mutex};
                                           std::condition_variable_any gate;
                                           entered = true;
                                           gate.wait_for(lock, stop, 3s, [] { return false; });
                                           cancelled = stop.stop_requested();
                                           return audio::DeviceList{};
                                       }};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    auto* button{window->findChild<QPushButton*>(QStringLiteral("openOutputSettings"))};
    REQUIRE(button);
    button->click();
    REQUIRE(wait_for([&] { return entered.load(); }));
    const auto start{std::chrono::steady_clock::now()};
    REQUIRE(shell.shutdown());
    CHECK(cancelled.load());
    CHECK(std::chrono::steady_clock::now() - start < 1500ms);
}

TEST_CASE("Invalid output preference requires an explicit keyboard reset before restart",
          "[desktop-settings][desktop-startup-ux]")
{
    const QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const auto                path{directory.path().toStdString()};
    const fixture::FixtureKey key{1};
    {
        arch::LocalPlaybackSession initial{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_,
                                           std::make_unique<RecordingOutput>(), path};
        REQUIRE(initial.start());
        REQUIRE(initial.shutdown());
    }
    {
        auto db{open_queue_probe(path)};
        REQUIRE(sqlite3_exec(db.get(), "INSERT INTO settings VALUES ('device.output','bad',42,1)", nullptr, nullptr,
                             nullptr) == SQLITE_OK);
    }
    {
        auto                       sink{std::make_unique<RecordingOutput>()};
        const auto&                output{*sink};
        arch::LocalPlaybackSession session{
            TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(sink), path, {}, [](std::stop_token) {
                return audio::DeviceList{
                    {"mock-default", "Headphones"}
                };
            }};
        desktop::PlaybackViewModel playback{session};
        desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
        const auto                 started{shell.start()};
        REQUIRE_FALSE(started);
        REQUIRE(started.error().messageKey_ == "settings.output");
        auto* window{playback_window()};
        REQUIRE(window);
        auto* button{window->findChild<QPushButton*>(QStringLiteral("openOutputSettings"))};
        auto* picker{window->findChild<QComboBox*>(QStringLiteral("settingsOutputDevice"))};
        auto* feedback{window->findChild<QLabel*>(QStringLiteral("settingsOutputStatus"))};
        REQUIRE((button && picker && feedback));
        button->click();
        REQUIRE(wait_for([&] { return picker->isVisible() && picker->isEnabled(); }));
        REQUIRE(picker->count() == 2);
        CHECK(picker->currentText() == QStringLiteral("Invalid output setting"));
        CHECK(picker->accessibleDescription().contains(QStringLiteral("reset")));
        CHECK(has_queue_row(open_queue_probe(path).get(),
                            "SELECT 1 FROM settings WHERE key='device.output' AND value_json='bad' AND revision=42"));
        picker->setFocus();
        QTest::keyClick(picker, Qt::Key_Home);
        REQUIRE(wait_for([&] { return feedback->text().contains(QStringLiteral("Audio output saved")); }));
        CHECK(picker->currentIndex() == 0);
        CHECK(output.opens_ == 0);
        CHECK(output.starts_ == 0);
        REQUIRE(shell.shutdown());
    }
    arch::LocalPlaybackSession restored{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_,
                                        std::make_unique<RecordingOutput>(), path};
    REQUIRE(restored.start());
    CHECK_FALSE(restored.fixed_output());
    REQUIRE(restored.shutdown());
}

TEST_CASE("Output preference survives restart and requires explicit recovery", "[desktop-settings][desktop-startup-ux]")
{
    const QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const auto                path{directory.path().toStdString()};
    const fixture::FixtureKey key{1};
    const bool                missing{GENERATE(false, true)};
    {
        arch::LocalPlaybackSession session{TONE_FERRY_WORKER,
                                           signed_provider(key),
                                           key.publicKey_,
                                           std::make_unique<RecordingOutput>(),
                                           path,
                                           {},
                                           [](std::stop_token) {
                                               return audio::DeviceList{
                                                   {"default",      "Placeholder"},
                                                   {"mock-default", " \t "       }
                                               };
                                           }};
        desktop::PlaybackViewModel playback{session};
        desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
        REQUIRE(shell.start());
        auto* window{playback_window()};
        REQUIRE(window);
        auto* button{window->findChild<QPushButton*>(QStringLiteral("openOutputSettings"))};
        auto* picker{window->findChild<QComboBox*>(QStringLiteral("settingsOutputDevice"))};
        auto* feedback{window->findChild<QLabel*>(QStringLiteral("settingsOutputStatus"))};
        REQUIRE((button && picker && feedback));
        window->activateWindow();
        REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
        /* en: A second open would reject a hard-linked profile. Confine the probe to the temporary
         * directory and remove it before writes. The live session can still read its own connection.
         * zh_CN: 再次开库会拒绝有硬链接的配置。探针仅限临时目录，写入前移除。
         * 活动会话仍能从自己的连接读取。 */
        const auto alias{std::filesystem::path{path} / "open-probe"};
        std::filesystem::create_hard_link(std::filesystem::path{path} / "toneferry.db", alias);
        button->click();
        REQUIRE(wait_for([&] { return picker->isEnabled(); }));
        REQUIRE(std::filesystem::remove(alias));
        REQUIRE(picker->count() == 2);
        CHECK(picker->currentIndex() == 0);
        auto* category{window->focusWidget()};
        REQUIRE(category);
        auto* accessible{QAccessible::queryAccessibleInterface(category)};
        REQUIRE(accessible);
        REQUIRE(accessible->text(QAccessible::Name) == QStringLiteral("Devices"));
        /* en: Traverse the actual focus chain once. A direct key event to an unreachable picker would pass.
         * zh_CN: 沿实际焦点链最多走一圈，避免直接给不可达的选择器发按键也能通过。 */
        const auto limit{window->findChildren<QWidget*>().size()};
        for (qsizetype step{}; step < limit && !picker->hasFocus(); ++step)
        {
            REQUIRE(window->focusWidget());
            QTest::keyClick(window->focusWidget(), Qt::Key_Tab);
            if (category->hasFocus())
                break;
        }
        REQUIRE(picker->hasFocus());
        QTest::keyClick(picker, Qt::Key_End);
        REQUIRE(feedback->hasFocus());
        REQUIRE_FALSE(picker->isEnabled());
        REQUIRE(wait_for([&] { return feedback->text().contains(QStringLiteral("Audio output saved")); }));
        CHECK(picker->hasFocus());
        CHECK(picker->currentData().toByteArray() == "mock-default");
        CHECK_FALSE(session.fixed_output());
        REQUIRE(shell.shutdown());
    }
    {
        auto  sink{std::make_unique<RecordingOutput>()};
        auto& output{*sink};
        output.missing_      = missing;
        output.requireFixed_ = true;
        arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(sink),
                                           path};
        desktop::PlaybackViewModel playback{session};
        desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
        REQUIRE(shell.start().has_value() == !missing);
        REQUIRE(session.fixed_output());
        auto* window{playback_window()};
        REQUIRE(window);
        window->activateWindow();
        REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
        auto* button{window->findChild<QPushButton*>(QStringLiteral("openOutputSettings"))};
        auto* picker{window->findChild<QComboBox*>(QStringLiteral("settingsOutputDevice"))};
        auto* feedback{window->findChild<QLabel*>(QStringLiteral("settingsOutputStatus"))};
        REQUIRE((button && picker && feedback));
        button->click();
        REQUIRE(wait_for([&] { return picker->isVisible() && picker->isEnabled(); }));
        CHECK(picker->accessibleName() == QStringLiteral("Output on next start"));
        REQUIRE(picker->currentData().toByteArray() == "mock-default");
        picker->setFocus();
        if (!missing)
        {
            /* en: Hold the shared revision until the owner polls. The rejected edit must not change the choice.
             * zh_CN: 轮询前占用共享修订号。拒绝编辑时必须保留原选项。 */
            REQUIRE(session.set_font_scale(125, [](auto) {}));
            QTest::keyClick(picker, Qt::Key_Home);
            REQUIRE(wait_for(
                [&] { return picker->isEnabled() && feedback->text().contains(QStringLiteral("Could not save")); }));
            CHECK(picker->hasFocus());
            CHECK(picker->currentData().toByteArray() == "mock-default");
            REQUIRE(wait_for([&] { return session.font_scale() == 125; }));
        }
        QTest::keyClick(picker, Qt::Key_Home);
        REQUIRE(feedback->hasFocus());
        QTest::keyClick(feedback, Qt::Key_Tab);
        auto* destination{window->focusWidget()};
        REQUIRE(destination);
        REQUIRE(destination != feedback);
        REQUIRE_FALSE(picker->isEnabled());
        REQUIRE(wait_for([&] { return feedback->text().contains(QStringLiteral("Audio output saved")); }));
        CHECK(window->focusWidget() == destination);
        CHECK(picker->currentIndex() == 0);
        CHECK(session.fixed_output());
        CHECK(output.opens_ == 1);
        CHECK(output.starts_ == 0);
        REQUIRE(shell.shutdown());
    }
    arch::LocalPlaybackSession restored{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_,
                                        std::make_unique<RecordingOutput>(), path};
    REQUIRE(restored.start());
    CHECK_FALSE(restored.fixed_output());
    REQUIRE(restored.shutdown());
}

TEST_CASE("desktop output settings distinguish startup failure, interrupted playback and closed output",
          "[desktop-settings][desktop-startup-ux]")
{
    enum class Route
    {
        Named,
        Unnamed,
        Whitespace,
        Missing
    };
    const auto route{GENERATE(Route::Named, Route::Unnamed, Route::Whitespace, Route::Missing)};
    const bool noDevice{route == Route::Missing};
    const auto server{qgetenv("PULSE_SERVER")};
    const auto fallback{server == "unix:/mnt/wslg/PulseServer" || server == "/mnt/wslg/PulseServer"
                            ? QStringLiteral("default")
                            : QStringLiteral("None")};
    const auto label{route == Route::Named ? QStringLiteral("<Private headphones>") : fallback};
    CAPTURE(label.toStdString(), noDevice, route);
    const QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    if (route == Route::Named)
        output->deviceName_ = "<Private headphones>";
    else if (route == Route::Whitespace)
        output->deviceName_ = " \t ";
    auto*                                recording{output.get()};
    std::unique_ptr<audio::IAudioOutput> device;
    if (noDevice)
        device =
            std::make_unique<audio::test::MockAudioOutput>(200'000, std::vector<std::size_t>{}, audio::DeviceList{});
    else
        device = std::move(output);
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(device),
                                       directory.path().toStdString()};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    const auto                 started{shell.start()};
    REQUIRE(started.has_value() == !noDevice);
    auto* window{playback_window()};
    REQUIRE(window);
    window->activateWindow();
    REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
    auto* devices{window->findChild<QPushButton*>(QStringLiteral("openOutputSettings"))};
    auto* diagnostics{window->findChild<QPushButton*>(QStringLiteral("diagnosticsCategory"))};
    auto* copy{window->findChild<QPushButton*>(QStringLiteral("diagnosticsCopy"))};
    auto* name{window->findChild<QLabel*>(QStringLiteral("settingsOpenedOutput"))};
    auto* details{window->findChild<QLabel*>(QStringLiteral("settingsOutputDetails"))};
    auto* summaryStatus{window->findChild<QLabel*>(QStringLiteral("diagnosticsOutputStatus"))};
    auto* guidance{window->findChild<QLabel*>(QStringLiteral("settingsOutputGuidance"))};
    REQUIRE((summaryStatus && guidance));
    auto* sample{window->findChild<QAction*>(QStringLiteral("temporarySample"))};
    auto* stop{window->findChild<QPushButton*>(QStringLiteral("stopPlayback"))};
    REQUIRE((devices && diagnostics && copy && name && details && sample && stop));
    using Hint = fluent::status_info::ToolTip;
    auto* outputHint{devices->findChild<Hint*>(Qt::FindDirectChildrenOnly)};
    REQUIRE(outputHint);
    const auto center{devices->rect().center()};
    QHelpEvent hover{QEvent::ToolTip, center, devices->mapToGlobal(center)};
    QApplication::sendEvent(devices, &hover);
    REQUIRE(wait_for([&] { return outputHint->isVisible(); }));
    CHECK_FALSE(QToolTip::isVisible());
    CHECK(outputHint->text() == devices->accessibleDescription());
    if (const auto path{qEnvironmentVariable("TONEFERRY_TEST_TOOLTIP_CAPTURE")}; !path.isEmpty())
    {
        QTest::qWait(250);
        REQUIRE(outputHint->grab().save(path));
    }
    QEvent leave{QEvent::Leave};
    QApplication::sendEvent(devices, &leave);
    REQUIRE(wait_for([&] { return !outputHint->isVisible(); }));
    const auto checkSummary{[&](const QString& expected) {
        CAPTURE(expected.toStdString());
        auto* accessible{QAccessible::queryAccessibleInterface(devices)};
        REQUIRE(accessible);
        CHECK(accessible->text(QAccessible::Description).toStdString() == expected.toStdString());
        CHECK(summaryStatus->text().toStdString() == expected.toStdString());
        CHECK(devices->toolTip().toStdString() == expected.toStdString());
        CHECK(devices->findChildren<Hint*>(Qt::FindDirectChildrenOnly).size() == 1);
        CHECK(outputHint->text() == expected);
        diagnostics->click();
        REQUIRE(copy->isVisible());
        if (QApplication::platformName() == QStringLiteral("offscreen"))
        {
            copy->click();
            const auto summary{QApplication::clipboard()->text()};
            CHECK(summary.section(QLatin1Char{'\n'}, 2, 2).toStdString() == expected.toStdString());
            CHECK_FALSE(summary.contains(QStringLiteral("Private headphones")));
            CHECK_FALSE(summary.contains(QStringLiteral("test.")));
        }
    }};
    window->resize(960, 600);
    if (!noDevice)
    {
        auto* scale{window->findChild<QComboBox*>(QStringLiteral("settingsFontScale"))};
        REQUIRE(scale);
        scale->setFocus();
        QTest::keyClick(scale, Qt::Key_End);
        REQUIRE(wait_for([&] { return session.font_scale() == 200 && scale->isEnabled(); }));
    }
    if (noDevice)
    {
        auto* primary{window->findChild<QPushButton*>("homePrimaryAction")};
        REQUIRE(primary);
        REQUIRE(primary->isVisible());
        CHECK(primary->text() == QStringLiteral("View device settings"));
        primary->setFocus();
        REQUIRE(primary->hasFocus());
        QTest::keyClick(primary, Qt::Key_Space);
        REQUIRE(name->isVisible());
    }
    devices->click();
    REQUIRE(name->isVisible());
    if (noDevice)
    {
        REQUIRE(started.error().code_ == domain::ErrorCode::AudioDeviceUnavailable);
        CHECK_FALSE(sample->isEnabled());
        auto* source{window->findChild<QLabel*>("settingsSourceState")};
        auto* action{window->findChild<QPushButton*>("settingsLocalProvider")};
        REQUIRE((source && action));
        CHECK(source->text().contains(QStringLiteral("audio output"), Qt::CaseInsensitive));
        CHECK_FALSE(source->text().contains(QStringLiteral("Repair")));
        REQUIRE(action->isEnabled());
        CHECK(action->text() == QStringLiteral("View device settings"));
        action->click();
        CHECK(name->isVisible());
        CHECK(name->text() == fallback);
        CHECK(details->text().contains(QStringLiteral("Could not open the default output")));
        CHECK(details->text().contains(QStringLiteral("restart ToneFerry")));
        CHECK_FALSE(guidance->isVisible());
        checkSummary(QStringLiteral("Audio output: Unavailable at startup"));
        return;
    }

    REQUIRE(name->textFormat() == Qt::PlainText);
    CHECK(name->text() == QStringLiteral("Opened output: %1").arg(label));
    CHECK(details->text().contains(QStringLiteral("Hz")));
    if (route == Route::Named)
    {
        recording->linked_ = std::make_shared<const audio::OutputDeviceView>("sink-b", "<USB B>", false);
        REQUIRE(wait_for([&] { return name->text() == QStringLiteral("Current output: <USB B>"); }));
        CHECK_FALSE(session.fixed_output());
        CHECK(recording->starts_ == 0);
    }
    checkSummary(QStringLiteral("Audio output: Opened"));
    /* en: Warning and output SVGs share a slot. Verify the icon changes without moving its neighbors.
       zh_CN: 警告和输出 SVG 共用同一位置，验证图标变化时相邻控件不移位。 */
    const int deviceWidth{devices->minimumSizeHint().width()};
    REQUIRE_FALSE(devices->icon().isNull());
    const auto openedIcon{devices->icon().cacheKey()};
    recording->block_ = true;
    sample->trigger();
    REQUIRE(wait_for([&] { return recording->frames_ > 0; }));
    recording->failWrites_ = true;
    REQUIRE(wait_for([&] {
        return sample->isEnabled() && devices->minimumSizeHint().width() == deviceWidth &&
               devices->icon().cacheKey() != openedIcon;
    }));
    checkSummary(QStringLiteral("Audio output: Interrupted"));
    devices->click();
    CHECK(name->text() == QStringLiteral("Opened output: %1").arg(label));
    CHECK(details->text().contains(QStringLiteral("interrupted")));
    CHECK(guidance->text().contains(QStringLiteral("Restart ToneFerry")));
    CHECK_FALSE(details->text().contains(QStringLiteral("Hz")));

    REQUIRE(guidance->isVisible());
    auto* choices{window->findChild<QButtonGroup*>(QStringLiteral("settingsThemeChoices"))};
    auto* volume{window->findChild<QSlider*>(QStringLiteral("playbackVolume"))};
    auto* expand{window->findChild<QPushButton*>(QStringLiteral("openFullscreenPlayback"))};
    REQUIRE((choices && volume && expand));
    using Theme = domain::AppearanceTheme;
    for (const auto theme : {Theme::Light, Theme::Dark, Theme::HighContrast})
    {
        auto* tile{choices->button(static_cast<int>(theme))};
        REQUIRE(tile);
        tile->click();
        REQUIRE(wait_for(
            [&] { return tile->isEnabled() && session.appearance() && session.appearance()->theme_ == theme; }));
        QApplication::processEvents();
        REQUIRE(window->size() == QSize(960, 600));
        for (auto* control : std::array<QWidget*, 3>{devices, expand, volume})
        {
            CAPTURE(control->objectName().toStdString());
            CHECK(control->width() >= control->minimumSizeHint().width());
            CHECK(control->visibleRegion().boundingRect() == control->rect());
        }
        for (auto* line : {name, details, guidance})
        {
            CAPTURE(line->objectName().toStdString(), line->width(), line->height(),
                    line->heightForWidth(line->width()));
            CHECK(QTest::qWaitFor([&] { return line->height() >= line->heightForWidth(line->width()); }, 500));
        }
        const auto capture{qEnvironmentVariable("TONEFERRY_TEST_DEVICE_CAPTURE")};
        if (!capture.isEmpty())
            REQUIRE(window->grab().save(QStringLiteral("%1-%2.png").arg(capture).arg(static_cast<int>(theme))));
        const auto visible{QTest::qWaitFor(
            [&] {
                return details->visibleRegion().boundingRect() == details->rect() &&
                       guidance->visibleRegion().boundingRect() == guidance->rect();
            },
            500)};
        for (const auto* label : {details, guidance})
        {
            CAPTURE(label->objectName().toStdString(), label->height(), label->visibleRegion().boundingRect().height(),
                    label->width(), label->visibleRegion().boundingRect().width());
            CHECK(visible);
        }
    }

    const auto warningIcon{devices->icon().cacheKey()};
    recording->frames_     = 0;
    recording->failWrites_ = false;
    sample->trigger();
    REQUIRE(wait_for([&] {
        return recording->frames_ > 0 && devices->minimumSizeHint().width() == deviceWidth &&
               devices->icon().cacheKey() != warningIcon;
    }));
    CHECK(name->text() == (route == Route::Named ? QStringLiteral("Current output: <USB B>")
                                                 : QStringLiteral("Opened output: %1").arg(label)));
    CHECK(details->text().contains(QStringLiteral("Hz")));
    checkSummary(QStringLiteral("Audio output: Opened"));
    const auto recoveredIcon{devices->icon().cacheKey()};
    recording->failStop_ = true;
    stop->click();
    REQUIRE(wait_for([&] {
        return recording->closed_ && devices->minimumSizeHint().width() == deviceWidth &&
               devices->icon().cacheKey() != recoveredIcon;
    }));
    devices->click();
    CHECK_FALSE(sample->isEnabled());
    CHECK(name->text() == QStringLiteral("Audio output closed"));
    CHECK(details->text().contains(QStringLiteral("restart ToneFerry")));
    CHECK_FALSE(guidance->isVisible());
    checkSummary(QStringLiteral("Audio output: Closed"));
}

TEST_CASE("desktop diagnostics checks storage and copies only summary fields", "[desktop-settings]")
{
    /* en: Never replace the user's clipboard during a desktop test run.
     * zh_CN: 在真实桌面执行测试时不得覆盖用户剪贴板。
     */
    if (QApplication::platformName() != QStringLiteral("offscreen"))
        SKIP("Clipboard assertions require the offscreen platform");
    const QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const fixture::FixtureKey  key{1};
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_,
                                       std::make_unique<RecordingOutput>(), directory.path().toStdString()};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    auto* pages{window->findChild<QTabWidget*>(QStringLiteral("localRoutes"))};
    auto* page{window->findChild<QWidget*>(QStringLiteral("localSettingsPage"))};
    REQUIRE((pages && page));
    pages->setCurrentWidget(page);
    auto* category{page->findChild<QPushButton*>(QStringLiteral("diagnosticsCategory"))};
    auto* check{page->findChild<QPushButton*>(QStringLiteral("diagnosticsCheckStorage"))};
    auto* copy{page->findChild<QPushButton*>(QStringLiteral("diagnosticsCopy"))};
    auto* status{page->findChild<QLabel*>(QStringLiteral("diagnosticsStorageStatus"))};
    REQUIRE((category && check && copy && status));
    category->click();
    REQUIRE(status->isVisible());
    auto* warning{page->findChild<QLabel*>(QStringLiteral("desktopBusWarning"))};
    REQUIRE(warning);
    shell.set_bus_availability(true, false);
    CHECK(warning->isVisible());
    CHECK(warning->text().contains(QStringLiteral("MPRIS")));
    shell.set_bus_availability(false, true);
    CHECK(warning->text().contains(QStringLiteral("File forwarding")));
    shell.set_bus_availability(true, true);
    CHECK_FALSE(warning->isVisible());
    shell.set_bus_availability(false, false);
    CHECK(warning->isVisible());
    CHECK(status->text() == QStringLiteral("Local storage: Not checked"));
    const auto verify{[&](const QString& expected) {
        REQUIRE(check->isEnabled());
        check->click();
        CHECK_FALSE(check->isEnabled());
        CHECK(status->text() == QStringLiteral("Local storage: Checking…"));
        REQUIRE(wait_for([&] { return check->isEnabled(); }));
        CHECK(status->text() == expected);
        copy->click();
        CHECK(QApplication::clipboard()->text().toStdString() ==
              QStringLiteral("ToneFerry %1\nLocal source: Available\nAudio output: Opened\n%2")
                  .arg(QString::fromUtf8(domain::project_version()), expected)
                  .toStdString());
    }};

    sqlite3*   raw{};
    const auto opened{sqlite3_open_v2(QFile::encodeName(directory.filePath(QStringLiteral("toneferry.db"))).constData(),
                                      &raw, SQLITE_OPEN_READWRITE, nullptr)};
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db{raw, sqlite3_close};
    REQUIRE(opened == SQLITE_OK);
    REQUIRE(sqlite3_exec(db.get(), "PRAGMA foreign_keys=OFF; INSERT INTO lyrics_offsets VALUES ('private-track',500,0)",
                         nullptr, nullptr, nullptr) == SQLITE_OK);
    verify(QStringLiteral("Local storage: Integrity check failed"));
    REQUIRE(sqlite3_exec(db.get(), "DELETE FROM lyrics_offsets WHERE track_id='private-track'", nullptr, nullptr,
                         nullptr) == SQLITE_OK);
    REQUIRE(sqlite3_changes(db.get()) == 1);
    verify(QStringLiteral("Local storage: Checks passed"));
    REQUIRE(shell.shutdown());
}

TEST_CASE("desktop font size keeps the committed value when storage rejects the write", "[desktop-settings]")
{
    const QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const fixture::FixtureKey  key{1};
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_,
                                       std::make_unique<RecordingOutput>(), directory.path().toStdString()};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    auto* settings{window->findChild<QComboBox*>(QStringLiteral("settingsFontScale"))};
    auto* status{window->findChild<QLabel*>(QStringLiteral("settingsFontStatus"))};
    auto* pages{window->findChild<QTabWidget*>(QStringLiteral("localRoutes"))};
    auto* page{window->findChild<QWidget*>(QStringLiteral("localSettingsPage"))};
    REQUIRE(settings);
    REQUIRE(status);
    REQUIRE(pages);
    REQUIRE(page);
    pages->setCurrentWidget(page);
    const auto change{[&](int committed) {
        REQUIRE(settings->isVisible());
        settings->setFocus(Qt::TabFocusReason);
        REQUIRE(wait_for([&] { return settings->hasFocus(); }));
        QTest::keyClick(settings, Qt::Key_Down);
        CHECK_FALSE(settings->isEnabled());
        CHECK(settings->currentData().toInt() == committed);
        CHECK(session.font_scale() == committed);
        CHECK(qFuzzyCompare(fluent::ThemeRegistry::instance().fontScale(), committed / 100.0));
        CHECK(window->focusWidget() == status);
        REQUIRE(wait_for([&] { return settings->isEnabled(); }));
        CHECK(status->isVisible());
        CHECK(window->focusWidget() == settings);
    }};
    change(100);
    REQUIRE(session.font_scale() == 125);
    REQUIRE(settings->currentData().toInt() == 125);
    change(125);
    REQUIRE(session.font_scale() == 150);
    REQUIRE(settings->currentData().toInt() == 150);
    const auto savedFont{window->font()};

    /* en: Reject only settings writes in this disposable database, without waiting for a lock timeout.
     * zh_CN: 仅拒绝此临时库的设置写入，无需等待锁超时。
     */
    sqlite3*   raw{};
    const auto opened{sqlite3_open_v2(QFile::encodeName(directory.filePath(QStringLiteral("toneferry.db"))).constData(),
                                      &raw, SQLITE_OPEN_READWRITE, nullptr)};
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db{raw, sqlite3_close};
    REQUIRE(opened == SQLITE_OK);
    REQUIRE(sqlite3_exec(db.get(),
                         "CREATE TRIGGER reject_insert BEFORE INSERT ON settings "
                         "BEGIN SELECT RAISE(ABORT, 'test'); END;"
                         "CREATE TRIGGER reject_update BEFORE UPDATE ON settings "
                         "BEGIN SELECT RAISE(ABORT, 'test'); END;",
                         nullptr, nullptr, nullptr) == SQLITE_OK);
    change(150);
    CHECK(status->text().contains(QStringLiteral("could not")));

    change(150);
    CHECK(status->text().contains(QStringLiteral("could not")));
    CHECK(settings->currentText() == QStringLiteral("150%"));
    CHECK(window->font() == savedFont);
    CHECK(qFuzzyCompare(fluent::ThemeRegistry::instance().fontScale(), 1.5));
    CHECK(session.font_scale() == 150);
    REQUIRE(shell.shutdown());
}

TEST_CASE("desktop font size reconciles pending saves with session state", "[font-scale][desktop-settings]")
{
    const QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const auto profile{std::filesystem::path{directory.path().toStdString()}};
    const auto lock{arch::InstanceLock::acquire(profile)};
    REQUIRE(lock);
    const fixture::FixtureKey  key{1};
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_,
                                       std::make_unique<RecordingOutput>(), profile};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    auto* pages{window->findChild<QTabWidget*>("localRoutes")};
    auto* page{window->findChild<QWidget*>("localSettingsPage")};
    REQUIRE((pages && page));
    pages->setCurrentWidget(page);
    auto* combo{page->findChild<QComboBox*>("settingsFontScale")};
    auto* feedback{page->findChild<QLabel*>("settingsFontStatus")};
    REQUIRE((combo && feedback));
    window->activateWindow();
    combo->setFocus(Qt::TabFocusReason);
    REQUIRE(wait_for([&] { return combo->hasFocus(); }));
    const auto chooseNext{[&] {
        REQUIRE(combo->hasFocus());
        QTest::keyClick(combo, Qt::Key_Down);
        REQUIRE_FALSE(combo->isEnabled());
    }};
    const auto original{window->font()};
    const auto open_probe = [&](int flags) {
        sqlite3*   raw{};
        const auto code{sqlite3_open_v2((profile / "toneferry.db").c_str(), &raw, flags, nullptr)};
        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> connection{raw, sqlite3_close};
        REQUIRE(code == SQLITE_OK);
        return connection;
    };
    const auto stored_scale = [](sqlite3* db) -> std::optional<int> {
        sqlite3_stmt* raw{};
        const auto code{sqlite3_prepare_v2(db, "SELECT value_json FROM settings WHERE key='appearance.fontScale'", -1,
                                           &raw, nullptr)};
        const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> query{raw, sqlite3_finalize};
        REQUIRE(code == SQLITE_OK);
        const auto step{sqlite3_step(query.get())};
        if (step == SQLITE_DONE)
            return std::nullopt;
        REQUIRE(step == SQLITE_ROW);
        return sqlite3_column_int(query.get(), 0);
    };
    SECTION("external shutdown drains the successful callback without updating the window")
    {
        const auto reader{open_probe(SQLITE_OPEN_READONLY)};
        chooseNext();
        /* en: Observe a real commit via a separate snapshot, without polling the session or processing Qt events.
         * zh_CN: 通过独立快照观察真实提交，等待期间既不轮询会话，也不处理 Qt 事件。
         */
        const auto deadline{std::chrono::steady_clock::now() + 5s};
        while (stored_scale(reader.get()) != 125 && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(2ms);
        REQUIRE(stored_scale(reader.get()) == 125);
        REQUIRE(session.font_scale() == 100);
        REQUIRE_FALSE(combo->isEnabled());
        REQUIRE(session.shutdown());
        CHECK_FALSE(session.font_scale().has_value());
        CHECK_FALSE(combo->isEnabled());
        CHECK(combo->currentData().toInt() == 100);
        CHECK(window->font() == original);
        CHECK_FALSE(feedback->isVisible());
    }
    SECTION("a conflict refreshes the displayed scale and an explicit second choice saves")
    {
        const auto writer{open_probe(SQLITE_OPEN_READWRITE)};
        REQUIRE(sqlite3_exec(writer.get(),
                             "INSERT INTO settings(key,value_json,revision,updated_at) "
                             "VALUES ('appearance.fontScale','150',1,0)",
                             nullptr, nullptr, nullptr) == SQLITE_OK);
        REQUIRE(session.font_scale() == 100);
        chooseNext();
        REQUIRE(wait_for([&] { return combo->isEnabled(); }));
        CHECK(session.font_scale() == 150);
        CHECK(combo->currentData().toInt() == 150);
        if (original.pixelSize() > 0)
            CHECK(window->font().pixelSize() == qRound(original.pixelSize() * 1.5));
        else
            CHECK(qFuzzyCompare(window->font().pointSizeF(), original.pointSizeF() * 1.5));
        REQUIRE(feedback->isVisible());
        CHECK(feedback->text().contains(QStringLiteral("changed elsewhere")));
        CHECK(stored_scale(writer.get()) == 150);
        chooseNext();
        REQUIRE(wait_for([&] { return combo->isEnabled(); }));
        CHECK(session.font_scale() == 175);
        CHECK(combo->currentData().toInt() == 175);
        CHECK(feedback->text() == QStringLiteral("Font size saved."));
        CHECK(stored_scale(writer.get()) == 175);
    }
}

TEST_CASE("a cancelled storage call distinguishes queued and running database writes", "[desktop-storage-cancellation]")
{
    namespace app = tone_ferry::core::application;
    const bool running{GENERATE(false, true)};
    CAPTURE(running);
    const domain::OperationContext context{.operationId_ = domain::OperationId{domain::Uuid::random_v4()},
                                           .deadline_    = std::chrono::steady_clock::now() + 3s,
                                           .cancellation_{},
                                           .retryBudget_{},
                                           .provider_ = std::nullopt};
    std::promise<app::DomainWork>  queued;
    auto                           workReady{queued.get_future()};
    std::promise<void>             entered, release;
    auto                           started{entered.get_future()};
    auto                           released{release.get_future()};
    int                            value{125};
    auto                           result{std::async(std::launch::async, [&] {
        return arch::detail::on_database(
            [&](const auto&, app::DomainWork work, app::DomainCompletion) -> app::Status {
                queued.set_value(std::move(work));
                return {};
            },
            context,
            [&] -> app::Status {
                entered.set_value();
                if (released.wait_for(3s) == std::future_status::ready)
                    value = 150;
                return {};
            });
    })};
    REQUIRE(workReady.wait_for(1s) == std::future_status::ready);
    auto         work{workReady.get()};
    std::jthread database;
    if (running)
    {
        database = std::jthread{[&] { static_cast<void>(work(context, {})); }};
        REQUIRE(started.wait_for(1s) == std::future_status::ready);
    }
    context.cancellation_.cancel();
    REQUIRE(result.wait_for(1s) == std::future_status::ready);
    const auto stopped{result.get()};
    release.set_value();
    if (running)
        database.join();
    else
    {
        /* en: Also exercise a lane whose preflight ran just before cancellation but whose action did not start.
         * zh_CN: 同时覆盖执行域在取消前刚完成预检、但尚未启动任务的情况。 */
        REQUIRE(work(context, {}));
        CHECK(started.wait_for(0s) == std::future_status::timeout);
    }
    REQUIRE_FALSE(stopped);
    CHECK(stopped.error().code_ == (running ? domain::ErrorCode::OutcomeUnknown : domain::ErrorCode::Cancelled));
    CHECK(stopped.error().operation_ == context.operationId_);
    CHECK_FALSE(stopped.error().retryable_);
    CHECK(value == (running ? 150 : 125));
}

TEST_CASE("database writes recheck cancellation after lane preflight", "[desktop-storage-cancellation]")
{
    namespace app = tone_ferry::core::application;
    const domain::OperationContext context{.operationId_ = domain::OperationId{domain::Uuid::random_v4()},
                                           .deadline_    = std::chrono::steady_clock::now() + 3s,
                                           .cancellation_{},
                                           .retryBudget_{},
                                           .provider_ = std::nullopt};
    bool                           wrote{};
    const auto                     result{arch::detail::on_database(
        [](const domain::OperationContext& admitted, app::DomainWork work,
           app::DomainCompletion completion) -> app::Status {
            /* en: Deliver on a distinct lane before post returns, so the caller cannot claim cancellation first.
             * zh_CN: 在投递返回前由独立执行域运行，确保调用方不能先取得取消权。 */
            std::jthread database{[&] {
                const auto preflight{admitted.check_active(std::chrono::steady_clock::now())};
                admitted.cancellation_.cancel();
                completion(admitted.operationId_, preflight ? work(admitted, {}) : preflight);
            }};
            return {};
        },
        context,
        [&] -> app::Status {
            wrote = true;
            return {};
        })};
    CHECK_FALSE(wrote);
    REQUIRE_FALSE(result);
    CHECK(result.error().code_ == domain::ErrorCode::Cancelled);
    CHECK(result.error().operation_ == context.operationId_);
}

TEST_CASE("desktop worker applies atomic SQLite storage batches and observes disablement", "[desktop-storage]")
{
    const QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const std::filesystem::path profile{directory.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(profile)};
    REQUIRE(lock);
    const fixture::FixtureKey key{1};
    std::string               manifest{fixture::kManifest};
    manifest.insert(manifest.find("\"localMedia\""), "\"storage\":{\"maxKeys\":1,\"quotaBytes\":32},");
    const auto canonical{fixture::plugin::canonical_manifest_json(manifest)};
    REQUIRE(canonical);
    constexpr auto kScript{R"(
        let imports = 0;
        export default {
            initialize() {},
            async importLocal(ctx, {assetRef}) {
                const r = await ctx.storage.get('settings');
                if (++imports === 1 ? (!r.ok || r.value.scale !== 175) : (r.ok || r.error.code !== 'forbidden'))
                    throw Error('unexpected storage result');
                const store = ctx.storage;
                if (imports === 1) {
                    if (!(await store.set('settings', {scale: 125})).ok) throw Error('set');
                    const over = await store.batch([{op:'set', key:'settings', value:0}, {op:'set', key:'extra', value:1}]);
                    if (over.ok || over.error.safeDetails.reason !== 'StorageQuotaExceeded') throw Error('key limit');
                    if ((await store.get('settings')).value.scale !== 125) throw Error('partial write');
                    const extra = await store.set('extra', 1);
                    if (extra.ok || extra.error.safeDetails.reason !== 'StorageQuotaExceeded' ||
                        (await store.get('extra')).value !== null) throw Error('existing occupancy');
                    const large = await store.set('settings', 'x'.repeat(32));
                    if (large.ok || large.error.safeDetails.reason !== 'StorageQuotaExceeded') throw Error('byte limit');
                    let touched = false, rejected = false;
                    const invalid = {get scale() { touched = true; return 42; }};
                    try { await store.batch([{op:'remove',key:'settings'},{op:'set',key:'settings',value:invalid}]); }
                    catch { rejected = true; }
                    if (!rejected || touched || (await store.get('settings')).value.scale !== 125) throw Error('accessor');
                    const secret = await store.set('settings', {nested:[{type:'SecretHandle'}]});
                    if (secret.ok) throw Error('secret');
                    if (!(await store.remove('settings')).ok || (await store.get('settings')).value !== null) throw Error('remove');
                    if (!(await store.batch([{op:'set',key:'temp',value:0},{op:'remove',key:'temp'},
                                             {op:'set',key:'settings',value:{scale:150}}])).ok) throw Error('batch');
                } else {
                    if ((await store.remove('settings')).ok) throw Error('disabled write');
                }
                const media = await ctx.localMedia.describe(assetRef);
                return {ok:true, value:{stableId:media.value.asset, title:media.value.displayName}};
            },
            async resolvePlayback(ctx, {assetRef}) {
                const r = await ctx.localMedia.createPlaybackRef(assetRef);
                return {ok:true, value:{kind:'local', playbackRef:r.value}};
            }
        };)"};
    auto           archive{
        fixture::archive_bytes(fixture::sign_files(key, {{"index.js", kScript}},
         {manifest, *canonical}
         ))
    };
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, std::move(archive), key.publicKey_,
                                       std::make_unique<RecordingOutput>(), profile};
    REQUIRE(session.start());
    sqlite3*   raw{};
    const auto code{sqlite3_open_v2((profile / "toneferry.db").c_str(), &raw, SQLITE_OPEN_READWRITE, nullptr)};
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db{raw, sqlite3_close};
    REQUIRE(code == SQLITE_OK);
    /* en: Only the fixture stages an installed slot. Reading from JS must not grant or install it.
       zh_CN: 仅夹具准备已安装槽，JS 读取不得自行安装或授权。 */
    REQUIRE(sqlite3_busy_timeout(raw, 3000) == SQLITE_OK);
    REQUIRE(
        sqlite3_exec(
            raw,
            "PRAGMA foreign_keys=ON; BEGIN;"
            "INSERT INTO "
            "plugins(plugin_id,pinned_signer_public_key,active_version,state,manifest_json,installed_at,updated_at) "
            "VALUES('toneferry.local-file',zeroblob(32),'1.0.0','enabled','{}',0,0),"
            "('fixture.other',zeroblob(32),'1.0.0','enabled','{}',0,0);"
            "INSERT INTO plugin_versions SELECT "
            "plugin_id,active_version,'fixture','digest','signer','fingerprint','Trusted',NULL,'{}','healthy',0 FROM "
            "plugins;"
            "INSERT INTO plugin_storage SELECT plugin_id,active_version,'settings',CAST('{\"scale\":175}' AS "
            "BLOB),13,0 FROM plugins;"
            "INSERT INTO plugin_versions SELECT plugin_id,'0.9.0','fixture','digest','signer','fingerprint',"
            "'Trusted',NULL,'{}','healthy',0 FROM plugins WHERE plugin_id='toneferry.local-file';"
            "INSERT INTO plugin_storage VALUES('toneferry.local-file','0.9.0','settings',CAST('123' AS BLOB),3,0); "
            "COMMIT",
            nullptr, nullptr, nullptr) == SQLITE_OK);
    for (const bool disabled : {false, true})
    {
        if (disabled)
            REQUIRE(sqlite3_exec(raw, "UPDATE plugins SET state='disabled' WHERE plugin_id='toneferry.local-file'",
                                 nullptr, nullptr, nullptr) == SQLITE_OK);
        const auto lifetime{disabled ? arch::LocalFileLifetime::TemporarySample
                                     : arch::LocalFileLifetime::UserSelection};
        REQUIRE(session.open_file(TONE_FERRY_SAMPLE, "Storage probe", lifetime));
        arch::LocalPlaybackState state{};
        REQUIRE(wait_for([&] {
            state = session.poll().state_;
            return state == arch::LocalPlaybackState::Finished || state == arch::LocalPlaybackState::Failed;
        }));
        REQUIRE(state == arch::LocalPlaybackState::Finished);
    }
    REQUIRE(session.shutdown());
    sqlite3_stmt*                                                    statement{};
    const auto                                                       prepared{sqlite3_prepare_v2(
        raw, "SELECT value_blob FROM plugin_storage WHERE key='settings' ORDER BY plugin_id,storage_version", -1,
        &statement, nullptr)};
    const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> result{statement, sqlite3_finalize};
    REQUIRE(prepared == SQLITE_OK);
    for (const auto expected : {R"({"scale":175})", "123", R"({"scale":150})"})
    {
        REQUIRE(sqlite3_step(statement) == SQLITE_ROW);
        CHECK(std::string_view{reinterpret_cast<const char*>(sqlite3_column_text(statement, 0))} == expected);
    }
    CHECK(sqlite3_step(statement) == SQLITE_DONE);
    sqlite3_stmt*                                                    authRows{};
    const auto                                                       authPrepared{sqlite3_prepare_v2(
        raw, "SELECT provider_id, display_name, authorization_state FROM local_assets", -1, &authRows, nullptr)};
    const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> authResult{authRows, sqlite3_finalize};
    REQUIRE(authPrepared == SQLITE_OK);
    REQUIRE(sqlite3_step(authRows) == SQLITE_ROW);
    for (const auto& [column, value] : {
             std::pair{0, "toneferry.local-file"},
             {1, "Storage probe"       },
             {2, "active"              }
    })
        CHECK(std::string_view{reinterpret_cast<const char*>(sqlite3_column_text(authRows, column))} == value);
    CHECK(sqlite3_step(authRows) == SQLITE_DONE);
}

TEST_CASE("desktop controls remain usable across pre-PCM resume and natural completion")
{
    const fixture::FixtureKey  key{1};
    auto                       output{std::make_unique<RecordingOutput>()};
    auto&                      device{*output};
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output)};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    const auto* fontScale{window->findChild<QComboBox*>(QStringLiteral("settingsFontScale"))};
    REQUIRE(fontScale);
    CHECK_FALSE(fontScale->isVisible());
    CHECK_FALSE(fontScale->isEnabled());
    auto* sample{window->findChild<QAction*>(QStringLiteral("temporarySample"))};
    auto* status{window->findChild<QLabel*>(QStringLiteral("playbackStatus"))};
    REQUIRE(sample);
    REQUIRE(status);
    SECTION("pause again while the resumed output still rejects its first frame")
    {
        device.blockFromFrame_ = 0;
        device.block_          = true;
        auto* pause{window->findChild<QPushButton*>(QStringLiteral("pausePlayback"))};
        REQUIRE(pause);
        sample->trigger();
        pause->click();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Paused"); }));
        SECTION("initial opening")
        {
        }
        SECTION("after a paused seek")
        {
            auto* progress{window->findChild<QSlider*>(QStringLiteral("playbackProgress"))};
            REQUIRE(progress);
            progress->setValue(700);
            REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Paused") && progress->value() == 700; }));
        }
        pause->click();
        REQUIRE(wait_for([&] { return device.writes_ != 0 && pause->isEnabled(); }));
        CHECK(pause->text() == QStringLiteral("Pause"));
        CHECK(status->text() == QStringLiteral("Opening audio…"));
        pause->click();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Paused"); }));
        CHECK(device.frames_ == 0);
    }
    SECTION("keyboard stop during opening returns focus to the launch button")
    {
        window->activateWindow();
        REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
        sample->trigger();
        auto* stop{window->findChild<QPushButton*>(QStringLiteral("stopPlayback"))};
        REQUIRE(stop);
        REQUIRE(window->focusWidget() == stop);
        QTest::keyClick(window->focusWidget(), Qt::Key_Space);
        REQUIRE(status->text() == QStringLiteral("Stopping playback…"));
        REQUIRE(window->focusWidget());
        QTest::keyClick(window->focusWidget(), Qt::Key_Space);
        CHECK(status->text() == QStringLiteral("Stopping playback…"));
        CHECK(session.plugins().local_source_state() == tone_ferry::core::application::PluginViewState::Enabled);
        SECTION("focus returns to the launch button if left on the status")
        {
            REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playback stopped."); }));
            REQUIRE(window->focusWidget() == window->findChild<QPushButton*>("openLocalFile"));
            QTest::keyClick(window->focusWidget(), Qt::Key_Space);
            CHECK(window->findChild<QFileDialog*>()->isVisible());
        }
        SECTION("explicit Tab navigation out of the status is preserved")
        {
            auto* before{window->focusWidget()};
            QTest::keyClick(before, Qt::Key_Tab);
            auto* after{window->focusWidget()};
            REQUIRE(after);
            REQUIRE(after != before);
            REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playback stopped."); }));
            CHECK(window->focusWidget() == after);
        }
    }
    SECTION("EOF preserves the user's Open focus and Space opens the picker")
    {
        device.manualDrain_ = true;
        sample->trigger();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playing") && device.frames_ == 134'400; }));
        auto* open{window->findChild<QPushButton*>(QStringLiteral("openLocalFile"))};
        REQUIRE(open);
        open->setFocus(Qt::TabFocusReason);
        REQUIRE(window->focusWidget() == open);
        device.consume_ = 134'400;
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playback finished."); }));
        REQUIRE(window->focusWidget() == open);
        QTest::keyClick(window->focusWidget(), Qt::Key_Space);
        auto* picker{window->findChild<QFileDialog*>()};
        REQUIRE(picker);
        CHECK(picker->isVisible());
        CHECK(status->text() == QStringLiteral("Playback finished."));
        CHECK(device.starts_ == 1);
    }
}

TEST_CASE("local file loss or replacement requires explicit reselection before playback")
{
    const QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const auto selected{dir.filePath(QStringLiteral("Selected.flac"))};
    const auto moved{dir.filePath(QStringLiteral("Moved.flac"))};
    REQUIRE(QFile::copy(QString::fromUtf8(TONE_FERRY_SAMPLE), selected));
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    std::promise<void>        allowStop;
    device.stopGate_    = allowStop.get_future().share();
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output)};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    auto* open{window->findChild<QPushButton*>(QStringLiteral("openLocalFile"))};
    auto* progress{window->findChild<QSlider*>(QStringLiteral("playbackProgress"))};
    auto* status{window->findChild<QLabel*>(QStringLiteral("playbackStatus"))};
    auto* stop{window->findChild<QPushButton*>(QStringLiteral("stopPlayback"))};
    REQUIRE(open);
    REQUIRE(progress);
    REQUIRE(status);
    REQUIRE(stop);
    REQUIRE(select_file(*open, selected));
    REQUIRE(wait_for([&] { return progress->isEnabled() && device.frames_ == 134'400; }));
    REQUIRE(QFile::rename(selected, moved));
    QString retryPath;
    QString expectedMessage;
    SECTION("the selected file moved")
    {
        retryPath = moved;
        expectedMessage =
            QStringLiteral("The selected file was not found. Choose another file or select it in its new location.");
    }
    SECTION("the original path now refers to another file")
    {
        REQUIRE(QFile::copy(QString::fromUtf8(TONE_FERRY_SEEK_FIXTURES) + "/last_sample.flac", selected));
        retryPath       = selected;
        expectedMessage = QStringLiteral("The selected file has changed. Choose it again to play this version.");
    }
    window->activateWindow();
    REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
    progress->setFocus(Qt::TabFocusReason);
    REQUIRE(window->focusWidget() == progress);
    QTest::keyClick(window->focusWidget(), Qt::Key_Right);
    REQUIRE(wait_for([&] { return !progress->isEnabled(); }));
    REQUIRE(status->text() == QStringLiteral("Seeking…"));
    REQUIRE(window->focusWidget());
    QTest::keyClick(window->focusWidget(), Qt::Key_Space);
    CHECK(status->text() == QStringLiteral("Seeking…"));
    allowStop.set_value();
    REQUIRE(wait_for([&] { return !stop->isEnabled(); }));
    CHECK(status->text().toStdString() == expectedMessage.toStdString());
    CHECK(device.starts_ == 1);
    CHECK(device.frames_ == 134'400);
    REQUIRE(open->isEnabled());
    REQUIRE(window->focusWidget() == open);
    QTest::keyClick(window->focusWidget(), Qt::Key_Space);
    auto* picker{window->findChild<QFileDialog*>()};
    REQUIRE(picker);
    REQUIRE(picker->isVisible());
    picker->reject();
    CHECK(status->text().toStdString() == expectedMessage.toStdString());
    REQUIRE(select_file(*open, retryPath));
    REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playing"); }));
    CHECK(device.starts_ == 2);
    CHECK(progress->maximum() == (retryPath == selected ? 1801 : 1800));
}

TEST_CASE("T12.2 disabled restart skips archive loading and a rejected enable stays silent", "[desktop-settings]")
{
    using enum tone_ferry::core::application::PluginViewState;
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const std::filesystem::path directory{profile.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const fixture::FixtureKey key{1};
    const fixture::FixtureKey wrong{2};
    const auto                trusted{signed_provider(key)};
    const auto                changed{signed_provider(wrong)};
    std::atomic<unsigned>     loads{};
    std::atomic<bool>         replace{};
    const auto                loader{[&]() -> domain::Result<std::vector<std::byte>> {
        ++loads;
        return replace ? changed : trusted;
    }};
    {
        arch::LocalPlaybackSession session{
            TONE_FERRY_WORKER, {}, key.publicKey_, std::make_unique<RecordingOutput>(), directory, loader};
        REQUIRE(session.start());
        CHECK(loads == 1);
        REQUIRE(session.plugins().set_local_source_enabled(false));
        CHECK_FALSE(session.plugins().set_local_source_enabled(true));
        /* en: Shut down before polling the disable receipt. The final Database save owns the handoff.
         * zh_CN: 在轮询停用回执之前关停，交给 Database 最终保存接管。 */
        REQUIRE(session.shutdown());
    }

    auto                       output{std::make_unique<RecordingOutput>()};
    auto&                      device{*output};
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, trusted,   key.publicKey_,
                                       std::move(output), directory, loader};
    REQUIRE(session.start());
    auto& plugins{session.plugins()};
    CHECK(loads == 1);
    REQUIRE(plugins.local_source_state() == Disabled);
    CHECK_FALSE(session.media_snapshot().canControl_);
    const auto db{open_queue_probe(directory)};
    const auto disabled{[&] {
        return has_queue_row(db.get(),
                             "SELECT 1 FROM plugins WHERE plugin_id='toneferry.local-file' AND state='disabled'");
    }};
    REQUIRE(disabled());
    const auto await{[&](auto state) {
        return wait_for([&] {
            static_cast<void>(session.poll());
            return plugins.local_source_state() == state;
        });
    }};
    replace = true;
    REQUIRE(plugins.set_local_source_enabled(true));
    REQUIRE(await(Unavailable));
    CHECK(loads == 2);
    CHECK(disabled());
    CHECK_FALSE(session.media_snapshot().canControl_);
    CHECK_FALSE(session.open_file(TONE_FERRY_SAMPLE, "Blocked"));
    replace = false;
    REQUIRE(sqlite3_exec(db.get(),
                         "CREATE TRIGGER deny_enable BEFORE UPDATE ON plugins "
                         "WHEN NEW.state='enabled' BEGIN SELECT RAISE(ABORT,'denied'); END",
                         nullptr, nullptr, nullptr) == SQLITE_OK);
    REQUIRE(plugins.set_local_source_enabled(true));
    REQUIRE(await(Unavailable));
    CHECK(loads == 3);
    CHECK(disabled());
    CHECK_FALSE(session.media_snapshot().canControl_);
    REQUIRE(sqlite3_exec(db.get(), "DROP TRIGGER deny_enable", nullptr, nullptr, nullptr) == SQLITE_OK);
    REQUIRE(plugins.set_local_source_enabled(true));
    REQUIRE(await(Enabled));
    CHECK(loads == 4);
    CHECK(session.media_snapshot().canControl_);
    CHECK_FALSE(disabled());
    CHECK(device.starts_ == 0);
    REQUIRE(sqlite3_exec(db.get(),
                         "CREATE TRIGGER deny_disable BEFORE UPDATE ON plugins "
                         "WHEN NEW.state='disabled' BEGIN SELECT RAISE(ABORT,'denied'); END",
                         nullptr, nullptr, nullptr) == SQLITE_OK);
    REQUIRE(plugins.set_local_source_enabled(false));
    REQUIRE(await(Unavailable));
    CHECK_FALSE(disabled());
    CHECK_FALSE(session.media_snapshot().canControl_);
    REQUIRE(sqlite3_exec(db.get(), "DROP TRIGGER deny_disable", nullptr, nullptr, nullptr) == SQLITE_OK);
    REQUIRE(plugins.set_local_source_enabled(false));
    REQUIRE(await(Disabled));
    CHECK(disabled());
    REQUIRE(session.shutdown());
}

TEST_CASE("desktop source settings stay disabled across restart until verified enable", "[desktop-settings]")
{
    using enum tone_ferry::core::application::PluginViewState;
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    const std::filesystem::path directory{profile.path().toStdString()};
    const auto                  lock{arch::InstanceLock::acquire(directory)};
    REQUIRE(lock);
    const auto first{directory / "selected.flac"};
    const auto worker{directory / "worker"};
    REQUIRE(std::filesystem::copy_file(TONE_FERRY_SAMPLE, first));
    REQUIRE(std::filesystem::copy_file(TONE_FERRY_WORKER, worker));
    const fixture::FixtureKey key{1};
    enum class Step
    {
        Disable,
        FailEnable,
        Enable,
        Verify
    };
    for (const auto step : {Step::Disable, Step::FailEnable, Step::Enable, Step::Verify})
    {
        CAPTURE(step);
        auto  output{std::make_unique<RecordingOutput>()};
        auto& device{*output};
        device.manualDrain_ = true;
        arch::LocalPlaybackSession session{worker, signed_provider(key), key.publicKey_, std::move(output), directory};
        desktop::PlaybackViewModel playback{session};
        desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
        REQUIRE(shell.start());
        auto* window{playback_window()};
        REQUIRE(window);
        window->activateWindow();
        REQUIRE(wait_for([&] { return window->isActiveWindow(); }));
        auto* home{window->findChild<QPushButton*>("homePrimaryAction")};
        auto* settings{window->findChild<QPushButton*>("settingsLocalProvider")};
        auto* play{window->findChild<QPushButton*>("pausePlayback")};
        auto* open{window->findChild<QPushButton*>("openLocalFile")};
        auto* sample{window->findChild<QAction*>("temporarySample")};
        auto* status{window->findChild<QLabel*>("playbackStatus")};
        auto* resume{window->findChild<QPushButton*>("resumeSavedPlayback")};
        auto* search{window->findChild<QLineEdit*>("desktopSearch")};
        REQUIRE((home && settings && play && open && sample && status && resume && search));
        CHECK(device.writes_ == 0);
        CHECK(device.starts_ == 0);
        if (step == Step::Disable)
        {
            REQUIRE(shell.open_files({first}));
            REQUIRE(wait_for([&] { return playback.state().snapshot_.state_ == arch::LocalPlaybackState::Playing; }));
            open_source_settings(*window, *settings);
            settings->setFocus(Qt::TabFocusReason);
            REQUIRE(settings->hasFocus());
            auto db{open_queue_probe(directory)};
            REQUIRE(sqlite3_exec(db.get(), "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK);
            QTest::keyClick(settings, Qt::Key_Space);
            REQUIRE_FALSE(settings->isEnabled());
            CHECK_FALSE(open->isEnabled());
            CHECK_FALSE(play->isEnabled());
            search->setFocus();
            REQUIRE(sqlite3_exec(db.get(), "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK);
            REQUIRE(
                wait_for([&] { return settings->isEnabled() && session.plugins().local_source_state() == Disabled; }));
            CHECK(search->hasFocus());
            CHECK(home->isEnabled());
            CHECK(home->text() == QStringLiteral("Enable local source"));
            REQUIRE(device.stops_ == 1);
            REQUIRE(shell.shutdown());
            /* en: A disabled restart must not launch or require the worker. The explicit enable must
             * still fail with the worker missing, and the next restart must remain disabled.
             * zh_CN: 停用后重启不能启动或依赖 Worker。缺少 Worker 时显式启用应失败，
             * 下次重启仍须保持停用。 */
            REQUIRE(std::filesystem::remove(worker));
            continue;
        }
        if (step == Step::Verify)
        {
            REQUIRE(session.plugins().local_source_state() == Enabled);
            CHECK(open->isEnabled());
            CHECK(sample->isEnabled());
            CHECK(settings->text() == QStringLiteral("Disable local source"));
            CHECK(play->isEnabled());
            REQUIRE(shell.shutdown());
            continue;
        }
        REQUIRE(session.plugins().local_source_state() == Disabled);
        CHECK(status->text().contains(QStringLiteral("disabled")));
        CHECK_FALSE(play->isEnabled());
        CHECK_FALSE(resume->isVisible());
        CHECK_FALSE(open->isEnabled());
        CHECK_FALSE(sample->isEnabled());
        CHECK_FALSE(shell.open_files({first}));
        CHECK(home->isVisible());
        CHECK(home->isEnabled());
        CHECK(home->text() == QStringLiteral("Enable local source"));
        open_source_settings(*window, *settings);
        CHECK(settings->text() == home->text());
        settings->setFocus(Qt::TabFocusReason);
        REQUIRE(settings->hasFocus());
        QTest::keyClick(settings, Qt::Key_Space);
        REQUIRE_FALSE(settings->isEnabled());
        CHECK_FALSE(open->isEnabled());
        REQUIRE(wait_for([&] { return settings->isEnabled(); }));
        CHECK(device.writes_ == 0);
        CHECK(device.starts_ == 0);
        if (step == Step::FailEnable)
        {
            REQUIRE(session.plugins().local_source_state() == Unavailable);
            CHECK_FALSE(play->isEnabled());
            CHECK_FALSE(open->isEnabled());
            CHECK_FALSE(sample->isEnabled());
            CHECK(status->text().contains(QStringLiteral("unavailable")));
            CHECK(settings->text() == QStringLiteral("Enable local source"));
            REQUIRE(std::filesystem::copy_file(TONE_FERRY_WORKER, worker));
        }
        else
        {
            REQUIRE(session.plugins().local_source_state() == Enabled);
            CHECK(settings->hasFocus());
            CHECK(settings->text() == QStringLiteral("Disable local source"));
            CHECK(play->isEnabled());
            CHECK(open->isEnabled());
            CHECK(sample->isEnabled());
        }
        REQUIRE(shell.shutdown());
    }
}

TEST_CASE("source settings disable the local provider and requires fresh startup before playback")
{
    const fixture::FixtureKey key{1};
    const QTemporaryDir       dir;
    REQUIRE(dir.isValid());
    const auto worker{dir.filePath(QStringLiteral("worker"))};
    REQUIRE(QFile::copy(QString::fromUtf8(TONE_FERRY_WORKER), worker));
    auto  output{std::make_unique<RecordingOutput>()};
    auto& device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{QFile::encodeName(worker).constData(), signed_provider(key), key.publicKey_,
                                       std::move(output)};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    auto* toggle{window->findChild<QPushButton*>(QStringLiteral("settingsLocalProvider"))};
    auto* sample{window->findChild<QAction*>(QStringLiteral("temporarySample"))};
    auto* open{window->findChild<QPushButton*>(QStringLiteral("openLocalFile"))};
    auto* status{window->findChild<QLabel*>(QStringLiteral("playbackStatus"))};
    REQUIRE(toggle);
    REQUIRE(sample);
    REQUIRE(open);
    REQUIRE(status);
    sample->trigger();
    REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playing"); }));
    toggle->click();
    CHECK_FALSE(sample->isEnabled());
    CHECK_FALSE(open->isEnabled());
    CHECK_FALSE(session.open_file(TONE_FERRY_SAMPLE, "Too soon"));
    REQUIRE(wait_for([&] { return toggle->isEnabled() && toggle->text() == QStringLiteral("Enable local source"); }));
    CHECK(device.stops_ == 1);
    CHECK(status->text().contains(QStringLiteral("disabled")));
    CHECK_FALSE(session.open_file(TONE_FERRY_SAMPLE, "Disabled"));
    REQUIRE(QFile::rename(worker, worker + ".away"));
    toggle->click();
    REQUIRE(wait_for([&] { return toggle->isEnabled(); }));
    CHECK_FALSE(sample->isEnabled());
    CHECK_FALSE(open->isEnabled());
    CHECK_FALSE(session.open_file(TONE_FERRY_SAMPLE, "Failed enable"));
    CHECK(status->text().contains(QStringLiteral("unavailable")));
    REQUIRE(QFile::rename(worker + ".away", worker));
    toggle->click();
    REQUIRE(wait_for([&] { return sample->isEnabled() && open->isEnabled(); }));
    CHECK(device.starts_ == 1);
    sample->trigger();
    REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playing"); }));
    CHECK(device.starts_ == 2);
}

TEST_CASE("disabling the local source cancels pending playback and denies overlapping lifecycle commands")
{
    using enum tone_ferry::core::application::PluginViewState;
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output)};
    auto&                      plugins{session.plugins()};
    REQUIRE(session.start());
    REQUIRE(session.open_file(TONE_FERRY_SAMPLE, "A"));
    SECTION("opening before plugin completion is delivered")
    {
    }
    SECTION("outgoing track waiting to hand over to B")
    {
        REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Playing; }));
        REQUIRE(session.open_file(TONE_FERRY_SAMPLE, "B"));
    }
    SECTION("seek from a retained pause")
    {
        REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Playing; }));
        REQUIRE(session.pause());
        REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Paused; }));
        REQUIRE(session.seek(200));
    }
    const auto starts{device.starts_.load()};
    REQUIRE(plugins.set_local_source_enabled(false));
    CHECK(plugins.local_source_state() == Disabling);
    const auto overlap{plugins.set_local_source_enabled(true)};
    REQUIRE_FALSE(overlap);
    CHECK(overlap.error().code_ == domain::ErrorCode::Busy);
    REQUIRE(wait_for([&] {
        static_cast<void>(session.poll());
        return plugins.local_source_state() == Disabled;
    }));
    CHECK(session.poll().state_ == arch::LocalPlaybackState::Stopped);
    CHECK(device.starts_ == starts);
    REQUIRE(plugins.set_local_source_enabled(true));
    CHECK(plugins.local_source_state() == Enabling);
    REQUIRE(session.shutdown());
    CHECK(plugins.local_source_state() == Unavailable);
    CHECK_FALSE(plugins.set_local_source_enabled(true));
}

TEST_CASE("a failed provider dispose stays unavailable until a fresh lifecycle command")
{
    using enum tone_ferry::core::application::PluginViewState;
    const fixture::FixtureKey key{1};
    auto                      archive{
        fixture::archive_bytes(
            fixture::sign_files(key, {{"index.js", "export default { initialize() {}, importLocal() {}, "
                                                   "resolvePlayback() {}, dispose() { throw Error(); } };"}}
             ))
    };
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, std::move(archive), key.publicKey_,
                                       std::make_unique<RecordingOutput>()};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    REQUIRE(shell.start());
    auto* window{playback_window()};
    REQUIRE(window);
    auto* toggle{window->findChild<QPushButton*>(QStringLiteral("settingsLocalProvider"))};
    REQUIRE(toggle);
    auto& plugins{session.plugins()};
    toggle->click();
    REQUIRE(wait_for([&] { return toggle->isEnabled(); }));
    CHECK(plugins.local_source_state() == Unavailable);
    CHECK_FALSE(session.open_file(TONE_FERRY_SAMPLE, "Unavailable"));
    CHECK(toggle->text().contains(QStringLiteral("Retry disable")));
    auto* retry{window->findChild<QPushButton*>("homePrimaryAction")};
    REQUIRE(retry);
    CHECK(retry->isEnabled());
    CHECK(retry->text() == QStringLiteral("View source settings"));
    retry->click();
    REQUIRE(toggle->isVisible());
    CHECK(plugins.local_source_state() == Unavailable);
    toggle->click();
    REQUIRE(wait_for([&] { return toggle->isEnabled(); }));
    CHECK(plugins.local_source_state() == Disabled);
}

pid_t playback_worker_pid()
{
    pid_t worker{};
    for (const auto& task : std::filesystem::directory_iterator{"/proc/self/task"})
    {
        std::ifstream children{task.path() / "children"};
        for (pid_t pid{}; children >> pid;)
        {
            std::error_code error;
            if (std::filesystem::read_symlink("/proc/" + std::to_string(pid) + "/exe", error) == TONE_FERRY_WORKER)
            {
                worker = pid;
            }
        }
    }
    return worker;
}

TEST_CASE("RAL-RACE-08 closing during resolution exits cleanly and reaps the worker")
{
    QProcess child;
    child.setProcessChannelMode(QProcess::MergedChannels);
    child.start(QCoreApplication::applicationFilePath(), {QStringLiteral("[close-resolution-child]")});
    const bool finished{child.waitForFinished(7000)};
    INFO(child.readAll().toStdString());
    REQUIRE(finished);
    REQUIRE(child.exitStatus() == QProcess::NormalExit);
    REQUIRE(child.exitCode() == 0);
}

TEST_CASE("close resolution child", "[.][close-resolution-child]")
{
    const fixture::FixtureKey  key{1};
    auto                       output{std::make_unique<RecordingOutput>()};
    auto&                      device{*output};
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output)};
    {
        desktop::PlaybackViewModel playback{session};
        desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
        REQUIRE(shell.start());
        auto* window{playback_window()};
        REQUIRE(window);
        const auto worker{playback_worker_pid()};
        REQUIRE(worker > 0);
        REQUIRE(session.open_file(TONE_FERRY_SAMPLE, "A", arch::LocalFileLifetime::TemporarySample));
        /* en: Keep the owner off the event loop until Plugin holds the resolved stream. Closing the
           window must drain the pending result without handing it to Audio.
           zh_CN: 在插件域持有解析后的文件流之前不运行宿主事件循环。关窗须收回待交付结果，不得交给音频域。 */
        const auto streamOpen = [] {
            for (const auto& entry : std::filesystem::directory_iterator{"/proc/self/fd"})
            {
                std::error_code error;
                if (std::filesystem::read_symlink(entry.path(), error) == TONE_FERRY_SAMPLE)
                    return true;
            }
            return false;
        };
        const auto deadline{std::chrono::steady_clock::now() + 2s};
        bool       retained{};
        while (!retained && std::chrono::steady_clock::now() < deadline)
        {
            const bool opened{streamOpen()};
            std::this_thread::sleep_for(2ms);
            retained = opened && streamOpen();
        }
        REQUIRE(retained);
        REQUIRE(session.media_snapshot().playback_.state_ == tone_ferry::core::application::PlaybackState::Resolving);
        REQUIRE(window->close());
        REQUIRE(session.poll().state_ == arch::LocalPlaybackState::OutputClosed);
        CHECK_FALSE(streamOpen());
        siginfo_t info{};
        CHECK((::waitid(P_PID, static_cast<id_t>(worker), &info, WEXITED | WNOHANG | WNOWAIT) < 0 && errno == ECHILD));
    }
    QApplication::processEvents();
    CHECK(session.poll().state_ == arch::LocalPlaybackState::OutputClosed);
    CHECK(device.starts_ == 0);
    CHECK(device.writes_ == 0);
}

TEST_CASE("shutdown cancels an in-flight local source dispose and reaps its worker")
{
    const fixture::FixtureKey  key{1};
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_,
                                       std::make_unique<RecordingOutput>()};
    REQUIRE(session.start());
    const auto worker{playback_worker_pid()};
    REQUIRE(worker > 0);
    REQUIRE(::kill(worker, SIGSTOP) == 0);
    REQUIRE(session.plugins().set_local_source_enabled(false));
    /* en: Let the Plugin lane enter the dispose wait before canceling it; a stopped worker cannot reply.
     * zh_CN: 先让 Plugin 域进入释放等待再取消；已暂停的 Worker 无法回复。
     */
    std::this_thread::sleep_for(200ms);
    const auto started{std::chrono::steady_clock::now()};
    REQUIRE(session.shutdown());
    CHECK(std::chrono::steady_clock::now() - started < 2s);
    REQUIRE(wait_for([&] {
        siginfo_t info{};
        return ::waitid(P_PID, static_cast<id_t>(worker), &info, WEXITED | WNOHANG | WNOWAIT) < 0 && errno == ECHILD;
    }));
}

TEST_CASE("tail progress follows consumed media but not silence")
{
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    device.manualDrain_ = true;
    SECTION("exact frame count")
    {
    }
    SECTION("estimated queue latency")
    {
        device.estimatedTiming_ = true;
    }
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output)};
    REQUIRE(session.start());
    REQUIRE(session.open_file(TONE_FERRY_SAMPLE, "Sample"));
    REQUIRE(wait_for([&] {
        return session.poll().state_ == arch::LocalPlaybackState::Playing && device.frames_ == 86'400 + 48'000;
    }));
    CHECK(session.poll().positionMs_ == 0);
    device.consume_ = 48'000;
    REQUIRE(wait_for([&] { return session.poll().positionMs_ == 1000; }));
    device.consume_ = 48'000;
    REQUIRE(wait_for([&] { return session.poll().positionMs_ == 1800; }));
    CHECK(session.poll().state_ == arch::LocalPlaybackState::Playing);
    device.consume_ = 38'400;
    REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Finished; }));
}

TEST_CASE("T09-P2 rapid resume waits for the retained pause of the same item")
{
    using enum arch::LocalPlaybackState;
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    std::promise<void>        allowPause;
    device.pauseGate_    = allowPause.get_future().share();
    device.manualDrain_  = true;
    device.requireFixed_ = true;
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       profile.path().toStdString()};
    REQUIRE(session.start({audio::DeviceRouteMode::Fixed, "mock-default"}));
    REQUIRE(session.open_file(TONE_FERRY_SAMPLE, "A", arch::LocalFileLifetime::UserSelection));
    REQUIRE(wait_for([&] { return session.poll().state_ == Playing && device.frames_ >= 48'000; }));
    const auto item{session.media_snapshot().playback_.currentItem_};
    REQUIRE(item);
    REQUIRE(session.pause());
    /* en: Observe the media projection without polling so the owner cannot consume the receipt.
     * zh_CN: 仅读媒体投影，不轮询，以确保拥有者尚未处理暂停回执。 */
    SECTION("resume before the output pauses")
    {
        REQUIRE(device.pauses_ == 0);
        REQUIRE(session.resume());
        allowPause.set_value();
    }
    SECTION("resume after physical pause but before delivery")
    {
        allowPause.set_value();
        REQUIRE(wait_for([&] { return session.media_snapshot().playback_.canSeek_; }));
        REQUIRE(device.pauses_ == 1);
        REQUIRE(session.media_snapshot().playback_.pendingPauseRequest_);
        REQUIRE(session.resume());
    }
    SECTION("pause cancels a queued resume")
    {
        REQUIRE(session.resume());
        REQUIRE(session.media_snapshot().resumePending_);
        REQUIRE(session.pause());
        CHECK_FALSE(session.media_snapshot().resumePending_);
        allowPause.set_value();
        REQUIRE(wait_for([&] { return session.poll().state_ == Paused; }));
        CHECK(device.starts_ == 1);
        REQUIRE(session.shutdown());
        return;
    }
    SECTION("stop cancels a queued resume")
    {
        REQUIRE(session.resume());
        REQUIRE(session.stop());
        allowPause.set_value();
        REQUIRE(wait_for([&] { return session.poll().state_ == Stopped; }));
        CHECK(device.starts_ == 1);
        REQUIRE(session.shutdown());
        return;
    }
    SECTION("pause while resuming takes effect after the audio receipt")
    {
        REQUIRE(session.resume());
        allowPause.set_value();
        REQUIRE(wait_for([&] { return session.poll().state_ == Resuming; }));
        REQUIRE(session.media_snapshot().resumePending_);
        REQUIRE(session.pause());
        REQUIRE(wait_for([&] { return session.poll().state_ == Paused && device.pauses_ == 2; }));
        CHECK(device.starts_ == 2);
        REQUIRE(session.shutdown());
        return;
    }
    SECTION("fixed device loss discards a queued resume")
    {
        REQUIRE(session.resume());
        device.failTiming_ = true;
        allowPause.set_value();
        REQUIRE(wait_for([&] { return session.poll().error_ == domain::ErrorCode::AudioDeviceUnavailable; }));
        device.failTiming_ = false;
        REQUIRE(session.poll().state_ == Paused);
        CHECK(device.starts_ == 1);
        CHECK(device.opens_ == 1);
        REQUIRE(session.shutdown());
        return;
    }
    REQUIRE(wait_for([&] { return session.poll().state_ == Playing && device.starts_ == 2; }));
    CHECK(device.pauses_ == 1);
    CHECK(device.opens_ == 1);
    device.consume_ = 12'000;
    REQUIRE(wait_for([&] { return session.poll().positionMs_ == 250; }));
    CHECK(session.media_snapshot().playback_.currentItem_ == item);
    REQUIRE(session.shutdown());
}

TEST_CASE("RAL-RACE-07 reconnecting a paused fixed output requires explicit resume")
{
    using enum arch::LocalPlaybackState;
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    device.requireFixed_   = true;
    device.manualDrain_    = true;
    device.blockFromFrame_ = 24000;
    device.block_          = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output)};
    REQUIRE(session.start({audio::DeviceRouteMode::Fixed, "mock-default"}));
    REQUIRE(session.open_file(TONE_FERRY_SAMPLE, "A"));
    REQUIRE(wait_for([&] { return session.poll().state_ == Playing && device.frames_ >= device.blockFromFrame_; }));
    device.consume_ = 12000;
    REQUIRE(wait_for([&] { return session.poll().positionMs_ == 250; }));
    REQUIRE(session.pause());
    REQUIRE(wait_for([&] { return session.poll().state_ == Paused && device.pauses_ == 1; }));
    const auto frames{device.frames_.load()};
    const auto writes{device.writes_.load()};
    /* en: Unblock media before losing timing so backpressure cannot mask an unintended restart.
       zh_CN: 在时钟断开前解除写入阻塞，避免背压掩盖意外重播。 */
    device.block_      = false;
    device.missing_    = true;
    device.failTiming_ = true;
    REQUIRE(wait_for(
        [&] { return session.poll().error_ == domain::ErrorCode::AudioDeviceUnavailable && device.stops_ == 1; }));
    device.failTiming_ = false;
    device.missing_    = false;
    const auto restored{session.poll()};
    REQUIRE(restored.state_ == Paused);
    CHECK(restored.positionMs_ == 250);
    CHECK(device.starts_ == 1);
    CHECK(device.opens_ == 1);
    CHECK(device.writes_ == writes);
    CHECK(device.frames_ == frames);
    REQUIRE(session.resume());
    REQUIRE(wait_for([&] { return session.poll().state_ == Playing && device.frames_ > frames; }));
    CHECK(device.opens_ == 2);
    CHECK(device.starts_ == 2);
    CHECK(session.poll().positionMs_ == 250);
    REQUIRE(session.shutdown());
}

TEST_CASE("fixed output timing loss reports the interruption and never restarts implicitly")
{
    using State = arch::LocalPlaybackState;
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    const auto                error{GENERATE(domain::ErrorCode::AudioDeviceUnavailable, domain::ErrorCode::Internal)};
    const auto                queued{GENERATE(false, true)};
    CAPTURE(error, queued);
    const QTemporaryDir profile;
    REQUIRE(profile.isValid());
    device.requireFixed_ = true;
    device.timingError_  = error;
    device.manualDrain_  = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output),
                                       profile.path().toStdString()};
    REQUIRE(session.start({audio::DeviceRouteMode::Fixed, "mock-default"}));
    REQUIRE(
        session.open_file(TONE_FERRY_SAMPLE, "Sample",
                          queued ? arch::LocalFileLifetime::UserSelection : arch::LocalFileLifetime::TemporarySample));
    REQUIRE(wait_for([&] { return session.poll().state_ == State::Playing && device.frames_ >= 48'000; }));
    device.consume_ = 48'000;
    REQUIRE(wait_for([&] { return session.poll().positionMs_ == 1000; }));
    if (queued && error == domain::ErrorCode::AudioDeviceUnavailable && GENERATE(false, true))
    {
        /* en: Wait for physical teardown without polling. Shutdown must deliver the pending
         * interruption and save the confirmed clock before the database closes.
         * zh_CN: 等待物理输出停止，期间不轮询。关停须在数据库关闭前交付中断并保存已确认的时钟。 */
        device.failTiming_ = true;
        REQUIRE(wait_for([&] { return device.stops_ == 1; }));
        REQUIRE(session.shutdown());
        arch::LocalPlaybackSession restored{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_,
                                            std::make_unique<RecordingOutput>(), profile.path().toStdString()};
        REQUIRE(restored.start());
        const auto saved{restored.poll()};
        REQUIRE(saved.state_ == State::Paused);
        CHECK(saved.positionMs_ == 1000);
        return;
    }
    device.failStop_   = queued && error == domain::ErrorCode::AudioDeviceUnavailable;
    device.failTiming_ = true;
    REQUIRE(wait_for([&] { return session.poll().error_ == error; }));
    const auto interrupted{session.poll()};
    if (error == domain::ErrorCode::Internal)
    {
        REQUIRE(interrupted.state_ == State::Failed);
        CHECK(interrupted.messageKey_ == "test.timing_error");
        CHECK(device.stops_ == 1);
        return;
    }
    REQUIRE(interrupted.state_ == State::Paused);
    REQUIRE(interrupted.positionMs_ == 1000);
    CHECK(session.media_snapshot().playback_.canPlay_);
    CHECK(device.stopAttempts_ == 1);
    device.failTiming_ = false;
    device.failStop_   = false;
    device.missing_    = true;
    REQUIRE(session.resume());
    REQUIRE(wait_for([&] { return session.poll().state_ == State::Paused && device.opens_ == 2; }));
    CHECK(session.poll().error_ == error);
    CHECK(session.poll().positionMs_ == 1000);
    SECTION("shutdown while disconnected skips the already closed output")
    {
        REQUIRE(session.shutdown());
        CHECK(device.stopAttempts_ == 1);
        if (queued)
        {
            arch::LocalPlaybackSession restored{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_,
                                                std::make_unique<RecordingOutput>(), profile.path().toStdString()};
            REQUIRE(restored.start());
            REQUIRE(restored.poll().state_ == State::Paused);
            CHECK(restored.poll().positionMs_ == 1000);
        }
    }
    SECTION("only explicit resume may start the reconnected fixed device")
    {
        device.missing_ = false;
        CHECK(session.poll().state_ == State::Paused);
        CHECK(device.starts_ == 1);
        REQUIRE(session.resume());
        REQUIRE(wait_for([&] { return session.poll().state_ == State::Playing; }));
        CHECK(device.opens_ == 3);
        CHECK(device.starts_ == 2);
        CHECK_FALSE(session.poll().error_);
        CHECK(session.poll().positionMs_ == 1000);
        device.consume_ = 4800;
        REQUIRE(wait_for([&] { return session.poll().positionMs_ == 1100; }));
    }
}

TEST_CASE("local file replacement waits for the outgoing attempt and ignores its terminal result")
{
    using State = arch::LocalPlaybackState;
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    device.manualDrain_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output)};
    REQUIRE(session.start());
    const auto b{std::filesystem::path{TONE_FERRY_SEEK_FIXTURES} / "last_sample.flac"};
    REQUIRE(session.open_file(TONE_FERRY_SAMPLE, "A"));
    SECTION("replace an opening A and supersede an unopened candidate")
    {
        REQUIRE(session.open_file(b.parent_path() / "missing.flac", "discarded"));
        REQUIRE(session.open_file(b, "B"));
        REQUIRE(session.pause());
        REQUIRE(wait_for([&] { return session.poll().state_ == State::Paused; }));
        CHECK(session.poll().durationMs_ == 1801);
        CHECK(device.writes_ == 0);
    }
    SECTION("A completion already queued when B is chosen")
    {
        REQUIRE(wait_for([&] { return session.poll().state_ == State::Playing && device.frames_ == 134'400; }));
        device.consume_ = 134'400;
        REQUIRE(wait_for([&] { return device.stops_ == 1; }));
        REQUIRE(session.open_file(b, "B"));
        REQUIRE(wait_for([&] { return session.poll().state_ == State::Playing; }));
        CHECK(session.poll().durationMs_ == 1801);
    }
    SECTION("short-write backpressure on A does not block or leak PCM into paused B")
    {
        device.manualDrain_ = false;
        device.block_       = true;
        REQUIRE(wait_for([&] { return session.poll().state_ == State::Playing && device.writes_ > 1; }));
        const auto acceptedA{device.frames_.load()};
        REQUIRE(session.open_file(b, "B"));
        REQUIRE(session.pause());
        REQUIRE(wait_for([&] { return session.poll().state_ == State::Paused; }));
        CHECK(device.frames_ == acceptedA);
        CHECK(device.stops_ == 1);
        CHECK(session.poll().durationMs_ == 1801);
        device.block_ = false;
        REQUIRE(session.resume());
        REQUIRE(wait_for([&] { return session.poll().state_ == State::Finished; }));
        CHECK(device.frames_ > acceptedA);
    }
    SECTION("late A timing failure cannot fail B or mix samples into B")
    {
        REQUIRE(wait_for([&] { return session.poll().state_ == State::Playing; }));
        device.failTiming_ = true;
        REQUIRE(wait_for([&] { return device.stops_ == 1; }));
        device.failTiming_  = false;
        device.manualDrain_ = false;
        REQUIRE(session.open_file(b, "B"));
        REQUIRE(wait_for([&] { return session.poll().state_ == State::Finished; }));
        const auto switchedPcm{device.lastPcm_};
        REQUIRE_FALSE(switchedPcm.empty());
        REQUIRE(session.open_file(b, "B alone"));
        REQUIRE(wait_for([&] { return session.poll().state_ == State::Finished; }));
        CHECK(device.lastPcm_ == switchedPcm);
    }
    SECTION("a file selection supersedes an in-flight seek on paused A")
    {
        REQUIRE(session.pause());
        REQUIRE(wait_for([&] { return session.poll().state_ == State::Paused; }));
        REQUIRE(session.seek(700));
        REQUIRE(session.open_file(b, "B"));
        REQUIRE(wait_for([&] { return session.poll().state_ == State::Playing; }));
        const auto current{session.poll()};
        CHECK(current.durationMs_ == 1801);
        CHECK(current.positionMs_ == 0);
        CHECK(device.starts_ == 2);
    }
    SECTION("B must pass its own authorization and a failed B does not resume A")
    {
        REQUIRE(wait_for([&] { return session.poll().state_ == State::Playing; }));
        REQUIRE(session.open_file(b.parent_path() / "missing.flac", "Missing B"));
        REQUIRE(wait_for([&] { return session.poll().state_ == State::Failed; }));
        CHECK(device.starts_ == 1);
        CHECK(device.stops_ == 1);
        REQUIRE(session.open_file(b, "Retry"));
        REQUIRE(wait_for([&] { return session.poll().state_ == State::Playing; }));
        CHECK(session.poll().durationMs_ == 1801);
    }
    SECTION("shutdown during handoff does not start B")
    {
        REQUIRE(wait_for([&] { return session.poll().state_ == State::Playing; }));
        REQUIRE(session.open_file(b, "B"));
        REQUIRE(session.shutdown());
        CHECK(session.poll().state_ == State::OutputClosed);
        CHECK(device.starts_ == 1);
    }
    SECTION("stop cancels the handoff before B reaches the output")
    {
        REQUIRE(wait_for([&] { return session.poll().state_ == State::Playing; }));
        REQUIRE(session.open_file(b, "B"));
        REQUIRE(session.stop());
        REQUIRE(wait_for([&] { return session.poll().state_ == State::Stopped; }));
        CHECK(device.stops_ == 1);
        CHECK(device.starts_ == 1);
    }
    SECTION("A stop failure closes the output instead of playing B")
    {
        REQUIRE(wait_for([&] { return session.poll().state_ == State::Playing; }));
        device.failStop_ = true;
        REQUIRE(session.open_file(b, "B"));
        REQUIRE(wait_for([&] { return session.poll().state_ == State::OutputClosed; }));
        CHECK(session.poll().error_ == domain::ErrorCode::AudioDeviceUnavailable);
        CHECK_FALSE(session.open_file(b, "Retry"));
        CHECK(device.starts_ == 1);
    }
}

TEST_CASE("buffering pause waits for resume when the first write would block")
{
    using State = arch::LocalPlaybackState;
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    auto&                     device{*output};
    device.blockFromFrame_ = 0;
    device.block_          = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output)};
    REQUIRE(session.start());
    REQUIRE(session.open_file(TONE_FERRY_SAMPLE, "Sample"));
    REQUIRE(wait_for([&] { return session.poll().state_ == State::Opening && device.writes_ > 0; }));
    REQUIRE(session.pause());
    REQUIRE(wait_for([&] { return session.poll().state_ == State::Paused; }));
    CHECK(device.frames_ == 0);
    device.block_ = false;
    REQUIRE(session.resume());
    REQUIRE(wait_for([&] { return session.poll().state_ == State::Finished; }));
    CHECK(device.frames_ == 86'400 + 48'000);
}

TEST_CASE("opening pause retains unwritten PCM until resume, stop or shutdown")
{
    using State = arch::LocalPlaybackState;
    const fixture::FixtureKey  key{1};
    auto                       output{std::make_unique<RecordingOutput>()};
    auto&                      device{*output};
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output)};
    REQUIRE(session.start());
    REQUIRE(session.open_file(TONE_FERRY_SAMPLE, "Sample"));
    REQUIRE(session.pause());
    CHECK_FALSE(session.resume());
    SECTION("stop before output acknowledges pause")
    {
        REQUIRE(session.stop());
        REQUIRE(wait_for([&] { return session.poll().state_ == State::Stopped; }));
    }
    SECTION("stop retained output")
    {
        REQUIRE(wait_for([&] { return session.poll().state_ == State::Paused; }));
        REQUIRE(session.stop());
        REQUIRE(wait_for([&] { return session.poll().state_ == State::Stopped; }));
    }
    SECTION("close retained output")
    {
        REQUIRE(wait_for([&] { return session.poll().state_ == State::Paused; }));
        REQUIRE(session.shutdown());
        CHECK(session.poll().state_ == State::OutputClosed);
    }
    SECTION("seek the prepared source before first PCM")
    {
        REQUIRE(wait_for([&] { return session.poll().state_ == State::Paused; }));
        CHECK(device.writes_ == 0);
        REQUIRE(session.seek(700));
        REQUIRE(wait_for([&] {
            const auto state{session.poll()};
            return state.state_ == State::Paused && state.positionMs_ == 700;
        }));
        CHECK(device.writes_ == 0);
        REQUIRE(session.resume());
        REQUIRE(wait_for([&] { return session.poll().state_ == State::Finished; }));
        CHECK(device.frames_ == 52'800 + 48'000);
        return;
    }
    CHECK(device.writes_ == 0);
}

TEST_CASE("LOCAL-01 installed missing file recovery", "[.][offline-acceptance]")
{
    const std::filesystem::path bin{qgetenv("TONEFERRY_TEST_INSTALL_BIN").toStdString()};
    REQUIRE(bin.is_absolute());
    const std::filesystem::path socket{qgetenv("TONEFERRY_TEST_PIPEWIRE_SOCKET").toStdString()};
    REQUIRE(socket.is_absolute());
    REQUIRE(std::filesystem::is_socket(socket));

    const QTemporaryDir tracks;
    REQUIRE(tracks.isValid());
    const auto selected{tracks.filePath(QStringLiteral("Selected.flac"))};
    const auto moved{tracks.filePath(QStringLiteral("Moved.flac"))};
    REQUIRE(QFile::copy(QString::fromUtf8(TONE_FERRY_SAMPLE), selected));

    const fixture::FixtureKey  key{1};
    arch::LocalPlaybackSession session{bin / "toneferry_quickjs_startup_worker", signed_provider(key), key.publicKey_,
                                       arch::make_qt_audio_output()};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, TONE_FERRY_SAMPLE};
    const auto                 started{shell.start()};
    INFO((started ? "Desktop playback started" : started.error().messageKey_));
    REQUIRE(started);
    REQUIRE(QPlatformMediaIntegration::audioBackendName() == QLatin1StringView{"PipeWire"});
    auto* window{playback_window()};
    REQUIRE(window);
    auto*       open{window->findChild<QPushButton*>(QStringLiteral("openLocalFile"))};
    auto*       pause{window->findChild<QPushButton*>(QStringLiteral("pausePlayback"))};
    auto*       progress{window->findChild<QSlider*>(QStringLiteral("playbackProgress"))};
    const auto* status{window->findChild<QLabel*>(QStringLiteral("playbackStatus"))};
    const auto* title{window->findChild<QLabel*>(QStringLiteral("playbackTitle"))};
    REQUIRE(open);
    REQUIRE(pause);
    REQUIRE(progress);
    REQUIRE(status);
    REQUIRE(title);
    const auto expect_status{[&](const QString& text) {
        const auto matched{wait_for([&] { return status->text() == text; })};
        CAPTURE(text.toStdString(), status->text().toStdString());
        REQUIRE(matched);
    }};

    REQUIRE(select_file(*open, selected));
    expect_status(QStringLiteral("Playing"));
    REQUIRE(pause->isEnabled());
    pause->click();
    expect_status(QStringLiteral("Paused"));
    /* en: The open descriptor can survive a rename; seek reopens the authorized path.
     * zh_CN: 重命名不会使已打开的描述符失效；定位会按授权路径重新开流。
     */
    REQUIRE(QFile::rename(selected, moved));
    REQUIRE(progress->isEnabled());
    progress->setValue(progress->value() == 700 ? 701 : 700);
    const auto missing{
        QStringLiteral("The selected file was not found. Choose another file or select it in its new location.")};
    expect_status(missing);
    CHECK(status->isVisible());
    REQUIRE(open->isEnabled());
    REQUIRE(select_file(*open, {}));
    CHECK(status->text() == missing);
    REQUIRE(select_file(*open, moved));
    expect_status(QStringLiteral("Playing"));
    CHECK(title->text() == QFileInfo{moved}.fileName());
    expect_status(QStringLiteral("Playback finished."));
    REQUIRE(session.shutdown());
}

namespace
{
void check_installed_startup(QProcess& desktop, const std::filesystem::path& bin, bool requireAudio)
{
    REQUIRE(!qEnvironmentVariableIsEmpty("TMPDIR"));
    const QDir scratch{QDir::tempPath()};
    REQUIRE(scratch.entryList(QDir::Files).isEmpty());
    desktop.setProgram(QString::fromStdString((bin / "toneferry").string()));
    desktop.setProcessChannelMode(QProcess::MergedChannels);
    desktop.start();
    REQUIRE(desktop.waitForStarted());
    QByteArray       log;
    const QByteArray start{R"("operation":"host.start","resultCode":")"};
    const auto       reported{wait_for([&] {
        log += desktop.readAll();
        const auto offset{log.indexOf(start)};
        return offset >= 0 && log.indexOf('\n', offset) >= 0;
    })};
    INFO(log.toStdString());
    REQUIRE(reported);
    if (qgetenv("TONEFERRY_TEST_SIGNED_DESKTOP") == "1")
    {
        /* en: The isolated output may be unavailable, but signed startup must reach the audio step.
         * zh_CN: 隔离环境可能没有可用输出，但签名包必须成功启动并进入音频阶段。
         */
        REQUIRE((log.contains(start + "Ok\"") || (!requireAudio && log.contains(start + "AudioDeviceUnavailable\""))));
    }
    else
    {
        REQUIRE(log.contains(start + "Forbidden\""));
    }
    /* en: The desktop starts with no sample resource. Opening media requires an explicit file choice.
       zh_CN: 桌面启动时不再解出样例资源，打开媒体须明确选择文件。 */
    CHECK(scratch.entryList(QDir::Files).isEmpty());
}

enum class OfflineHomeScenario
{
    Sample,
    LocalFile,
    SourceToggle
};

void check_offline_home_playback(OfflineHomeScenario scenario)
{
    const std::filesystem::path bin{qgetenv("TONEFERRY_TEST_INSTALL_BIN").toStdString()};
    REQUIRE(bin.is_absolute());
    const std::filesystem::path socket{qgetenv("TONEFERRY_TEST_PIPEWIRE_SOCKET").toStdString()};
    REQUIRE(socket.is_absolute());
    REQUIRE(std::filesystem::is_socket(socket));
    const QDir home{QDir::homePath()};
    REQUIRE(home.exists());
    REQUIRE(home.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot).isEmpty());

    QProcess installed;
    check_installed_startup(installed, bin, true);
    const QTemporaryDir files;
    REQUIRE(files.isValid());
    const auto sample{files.filePath(QStringLiteral("First choice.flac"))};
    REQUIRE(QFile::copy(QString::fromUtf8(TONE_FERRY_SAMPLE), sample));
    const fixture::FixtureKey  key{1};
    arch::LocalPlaybackSession session{bin / "toneferry_quickjs_startup_worker", signed_provider(key), key.publicKey_,
                                       arch::make_qt_audio_output()};
    desktop::PlaybackViewModel playback{session};
    desktop::LocalPlayback     shell{session, playback, {}};
    const auto                 started{shell.start()};
    INFO((started ? "Desktop playback started" : started.error().messageKey_));
    REQUIRE(started);
    REQUIRE(QPlatformMediaIntegration::audioBackendName() == QLatin1StringView{"PipeWire"});

    auto* window{playback_window()};
    REQUIRE(window);
    auto* open{window->findChild<QPushButton*>("openLocalFile")};
    CHECK_FALSE(window->findChild<QAction*>("temporarySample"));
    const auto* status{window->findChild<QLabel*>(QStringLiteral("playbackStatus"))};
    const auto* title{window->findChild<QLabel*>(QStringLiteral("playbackTitle"))};
    const auto* progress{window->findChild<QSlider*>(QStringLiteral("playbackProgress"))};
    REQUIRE(open);
    REQUIRE(status);
    REQUIRE(title);
    REQUIRE(progress);
    REQUIRE(open->isEnabled());
    CHECK(title->text() == QStringLiteral("No track playing"));
    const auto expect_status{[&](const QString& text) {
        const auto matched{wait_for([&] { return status->text() == text; })};
        CAPTURE(text.toStdString(), status->text().toStdString());
        REQUIRE(matched);
    }};
    const auto startSample{[&] {
        REQUIRE(open->isVisible());
        REQUIRE(open->isEnabled());
        REQUIRE(select_file(*open, sample));
        CHECK(title->text() == QFileInfo{sample}.fileName());
        expect_status(QStringLiteral("Playing"));
    }};
    startSample();
    if (scenario == OfflineHomeScenario::SourceToggle)
    {
        auto* toggle{window->findChild<QPushButton*>("settingsLocalProvider")};
        auto* play{window->findChild<QPushButton*>("pausePlayback")};
        auto* homeAction{window->findChild<QPushButton*>("homePrimaryAction")};
        auto* routes{window->findChild<QTabWidget*>("localRoutes")};
        REQUIRE((toggle && play && homeAction && routes));
        REQUIRE_FALSE(toggle->isVisible());
        open_source_settings(*window, *toggle);
        REQUIRE(toggle->text() == QStringLiteral("Disable local source"));
        toggle->click();
        CHECK_FALSE(play->isEnabled());
        CHECK_FALSE(open->isEnabled());
        const auto prompt{QStringLiteral("Local source disabled.")};
        expect_status(prompt);
        CHECK(status->isVisible());
        REQUIRE(toggle->isEnabled());
        REQUIRE(toggle->text() == QStringLiteral("Enable local source"));
        routes->setCurrentIndex(0);
        REQUIRE(homeAction->isVisible());
        REQUIRE(homeAction->text() == toggle->text());
        CHECK_FALSE(play->isEnabled());
        CHECK_FALSE(open->isEnabled());
        CHECK(title->text() == QStringLiteral("No track playing"));
        CHECK(session.poll().state_ == arch::LocalPlaybackState::Stopped);
        const auto denied{session.open_file(sample.toStdString(), "Disabled sample")};
        REQUIRE_FALSE(denied);
        CHECK(denied.error().code_ == domain::ErrorCode::ProviderUnavailable);
        play->click();
        open->click();
        CHECK(status->text() == prompt);
        const auto* picker{window->findChild<QFileDialog*>()};
        REQUIRE(picker);
        CHECK_FALSE(picker->isVisible());

        homeAction->click();
        expect_status(QStringLiteral("Local source enabled. Open a FLAC file."));
        CHECK(open->isEnabled());
        CHECK(title->text() == QStringLiteral("No track playing"));
        CHECK(session.poll().state_ == arch::LocalPlaybackState::Stopped);
        startSample();
    }
    expect_status(QStringLiteral("Playback finished."));
    REQUIRE(progress->maximum() == 1800);
    CHECK(progress->value() == progress->maximum());
    if (scenario == OfflineHomeScenario::LocalFile)
    {
        /* en: A shorter FLAC distinguishes the chosen file from replaying the first selection.
         * zh_CN: 用更短的 FLAC 区分选中的文件和再次播放首次选中的文件。
         */
        const auto path{files.filePath(QStringLiteral("Offline choice.flac"))};
        REQUIRE(QFile::copy(QString::fromUtf8(TONE_FERRY_SEEK_FIXTURES) + "/offline_local_with_cover.flac", path));
        REQUIRE(open->isVisible());
        REQUIRE(open->isEnabled());
        REQUIRE(select_file(*open, path));
        REQUIRE(title->text() == QFileInfo{path}.fileName());
        expect_status(QStringLiteral("Playing"));
        expect_status(QStringLiteral("Playback finished."));
        CHECK(progress->maximum() == 650);
        CHECK(progress->value() == progress->maximum());
    }
    REQUIRE(shell.shutdown());
    installed.terminate();
    REQUIRE(installed.waitForFinished());
}
} /* namespace */

TEST_CASE("FIRST-01 installed sample playback", "[.][offline-acceptance]")
{
    check_offline_home_playback(OfflineHomeScenario::Sample);
}

TEST_CASE("FIRST-01 installed sample and local file playback", "[.][offline-acceptance]")
{
    check_offline_home_playback(OfflineHomeScenario::LocalFile);
}

TEST_CASE("FIRST-01 installed local source toggle", "[.][offline-acceptance]")
{
    check_offline_home_playback(OfflineHomeScenario::SourceToggle);
}

TEST_CASE("staged desktop starts and its sibling worker can play a signed local source", "[.][installed-runtime]")
{
    const std::filesystem::path bin{qgetenv("TONEFERRY_TEST_INSTALL_BIN").toStdString()};
    REQUIRE(bin.is_absolute());
    QProcess desktop;
    check_installed_startup(desktop, bin, false);
    const QTemporaryDir files;
    REQUIRE(files.isValid());
    const auto sample{files.filePath(QStringLiteral("Installed worker.flac"))};
    REQUIRE(QFile::copy(QString::fromUtf8(TONE_FERRY_SAMPLE), sample));

    const fixture::FixtureKey  key{1};
    auto                       output{std::make_unique<RecordingOutput>()};
    auto&                      device{*output};
    arch::LocalPlaybackSession session{bin / "toneferry_quickjs_startup_worker", signed_provider(key), key.publicKey_,
                                       std::move(output)};
    REQUIRE(session.start());
    REQUIRE(session.open_file(sample.toStdString(), "Installed worker sample"));
    REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Finished; }));
    CHECK(device.frames_ == 86'400 + 48'000);
    REQUIRE(session.shutdown());
    desktop.terminate();
    REQUIRE(desktop.waitForFinished());
}

TEST_CASE("polling after shutdown of playing output returns a stable terminal snapshot")
{
    const fixture::FixtureKey key{1};
    auto                      output{std::make_unique<RecordingOutput>()};
    output->block_ = true;
    arch::LocalPlaybackSession session{TONE_FERRY_WORKER, signed_provider(key), key.publicKey_, std::move(output)};
    REQUIRE(session.start());
    REQUIRE(session.open_file(TONE_FERRY_SAMPLE, "Sample"));
    REQUIRE(wait_for([&] { return session.poll().state_ == arch::LocalPlaybackState::Playing; }));
    REQUIRE(session.shutdown());
    for (int i{}; i < 2; ++i)
    {
        const auto snapshot{session.poll()};
        CHECK(snapshot.state_ == arch::LocalPlaybackState::OutputClosed);
        CHECK_FALSE(snapshot.error_);
        CHECK(snapshot.positionMs_ == 0);
    }
}

int main(int argc, char** argv)
{
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    const QApplication app{argc, argv};
    return Catch::Session{}.run(argc, argv);
}
