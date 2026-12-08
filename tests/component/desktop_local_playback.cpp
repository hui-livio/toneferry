#include <QApplication>
#include <QDialog>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFileInfo>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSlider>
#include <QTemporaryDir>
#include <QTest>
#include <catch2/catch_session.hpp>
#include <catch2/catch_test_macros.hpp>

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;
import ToneFerry.Platform.Arch.QtAudioOutput;
import ToneFerry.Platform.Arch.LocalPlaybackSession;
import ToneFerry.Test.MockAudioOutput;
import ToneFerry.Test.OfficialPluginFixture;
import ToneFerry.UI.Desktop.LocalPlayback;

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
    audio::DeviceList enumerate_devices() const override
    {
        return mock_.enumerate_devices();
    }
    audio::OptionalDevice default_device() const override
    {
        return mock_.default_device();
    }
    domain::Result<audio::PcmFormat> open(audio::DeviceSelection route, audio::PcmFormat format) override
    {
        return mock_.open(std::move(route), format);
    }
    domain::Result<audio::OutputTiming> query_timing() const override
    {
        if (failTiming_)
        {
            return std::unexpected(domain::ServiceError{.code_        = domain::ErrorCode::AudioDeviceUnavailable,
                                                        .messageKey_  = "test.device_lost",
                                                        .safeDetails_ = {}});
        }
        if (manualDrain_)
        {
            static_cast<void>(mock_.advance_frames(consume_.exchange(0)));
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
        return mock_.start();
    }
    audio::Status pause() override
    {
        auto paused{mock_.pause()};
        if (paused)
        {
            ++pauses_;
        }
        return paused;
    }
    audio::Status stop() override
    {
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
        return mock_.set_volume(volume);
    }
    audio::WriteResult submit_pcm(audio::PcmView pcm) noexcept override
    {
        ++writes_;
        if (failWrites_)
        {
            return {0, audio::WriteStatus::DeviceUnavailable};
        }
        if (block_ && frames_ != 0)
        {
            return {0, audio::WriteStatus::WouldBlock};
        }
        const auto write{mock_.submit_pcm(pcm)};
        frames_ += manualDrain_ ? write.acceptedFrames_ : mock_.advance_frames(write.acceptedFrames_);
        return write;
    }

    bool                             manualDrain_{};
    bool                             estimatedTiming_{};
    mutable std::atomic<std::size_t> consume_{};
    std::atomic<std::size_t>         frames_{};
    std::atomic<bool>                block_{};
    std::atomic<unsigned>            stops_{};
    std::atomic<unsigned>            pauses_{};
    std::vector<std::byte>           lastPcm_;
    std::atomic<unsigned>            writes_{};
    std::atomic<bool>                failWrites_{};
    std::atomic<bool>                failTiming_{};
    std::atomic<bool>                failStop_{};
    std::atomic<bool>                closed_{};

private:
    mutable audio::test::MockAudioOutput mock_{
        200'000, {2, 0, 7}
    };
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
        desktop::LocalPlayback     untrusted{untrustedSession, TONE_FERRY_SAMPLE};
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
    desktop::LocalPlayback               shell{session, TONE_FERRY_SAMPLE};
    if (!check(shell.start().has_value(), "desktop couldn't start verified provider and output"))
    {
        return false;
    }
    QWidget* window{};
    for (auto* widget : QApplication::topLevelWidgets())
    {
        if (widget->objectName() == QStringLiteral("localPlaybackWindow"))
        {
            window = widget;
        }
    }
    if (!window)
    {
        return false;
    }
    auto* open{window->findChild<QPushButton*>(QStringLiteral("openLocalFile"))};
    auto* sample{window->findChild<QPushButton*>(QStringLiteral("playSample"))};
    auto* stop{window->findChild<QPushButton*>(QStringLiteral("stopPlayback"))};
    REQUIRE(stop);
    CHECK_FALSE(stop->isEnabled());
    const auto* status{window->findChild<QLabel*>(QStringLiteral("playbackStatus"))};
    const auto* title{window->findChild<QLabel*>(QStringLiteral("playbackTitle"))};
    if (!open || !sample || !status || !title)
    {
        return false;
    }
    if (failStop)
    {
        recording->block_ = true;
        sample->click();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playing"); }));
        recording->failStop_ = true;
        stop->click();
        REQUIRE(wait_for([&] { return status->text().contains(QStringLiteral("restart ToneFerry")); }));
        CHECK(recording->closed_);
        CHECK_FALSE(stop->isEnabled());
        CHECK_FALSE(open->isEnabled());
        CHECK_FALSE(sample->isEnabled());
        return window->close();
    }
    auto select = [&](const QString& path) {
        open->click();
        auto* picker{window->findChild<QFileDialog*>()};
        if (!picker || !picker->isVisible())
        {
            return false;
        }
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
            filename->setText(path);
            static_cast<QDialog*>(picker)->accept();
        }
        return !picker->isVisible();
    };
    const auto before{status->text()};
    if (!check(select({}) && status->text() == before && open->isEnabled(), "cancel changed playback state"))
    {
        return false;
    }
    if (!check(select(invalid) && wait_for([&] { return open->isEnabled(); }) &&
                   status->text().contains(QStringLiteral("could not")),
               "invalid FLAC did not report a readable error"))
    {
        return false;
    }
    if (!realDevice)
    {
        CHECK(recording->frames_ == 0);
    }
    if (!check(select(selected) && !open->isEnabled() && wait_for([&] { return open->isEnabled(); }) &&
                   status->text() == QStringLiteral("Playback finished.") &&
                   title->text() == QStringLiteral("Selected.flac"),
               "selected file did not finish playback"))
    {
        std::cerr << "status=" << status->text().toStdString() << " title=" << title->text().toStdString() << "\n";
        return false;
    }
    sample->click();
    if (!check(!sample->isEnabled() && wait_for([&] { return sample->isEnabled(); }) &&
                   status->text() == QStringLiteral("Playback finished."),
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
        const auto expectedPcm{recording->lastPcm_};
        recording->frames_ = 0;
        recording->block_  = true;
        sample->click();
        const auto busy{session.open_file(TONE_FERRY_SAMPLE, "Second request")};
        REQUIRE_FALSE(busy);
        CHECK(busy.error().code_ == domain::ErrorCode::Busy);
        if (!check(wait_for([&] { return status->text() == QStringLiteral("Playing"); }),
                   "Playing was not delivered after the output accepted PCM"))
        {
            return false;
        }
        auto* pause{window->findChild<QPushButton*>(QStringLiteral("pausePlayback"))};
        REQUIRE(pause);
        REQUIRE(pause->isEnabled());
        pause->click();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Paused"); }));
        CHECK(recording->pauses_ == 1);
        const auto pausedWrites{recording->writes_.load()};
        recording->block_ = false;
        std::this_thread::sleep_for(5200ms);
        QApplication::processEvents();
        CHECK(recording->writes_ == pausedWrites);
        CHECK_FALSE(sample->isEnabled());
        pause->click();
        REQUIRE(wait_for([&] { return sample->isEnabled(); }));
        CHECK(status->text() == QStringLiteral("Playback finished."));
        CHECK(recording->frames_ == 86'400 + 48'000);
        CHECK(recording->lastPcm_ == expectedPcm);
        auto* progress{window->findChild<QSlider*>(QStringLiteral("playbackProgress"))};
        REQUIRE(progress);
        recording->frames_      = 0;
        recording->manualDrain_ = true;
        sample->click();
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
        stop->click();
        REQUIRE(wait_for([&] { return sample->isEnabled(); }));
        recording->manualDrain_ = false;
        recording->frames_      = 0;
        recording->block_       = true;
        sample->click();
        REQUIRE(wait_for([&] { return progress->isEnabled(); }));
        REQUIRE(progress->maximum() == 1800);
        const auto beforeSeek{recording->stops_.load()};
        progress->setFocus();
        progress->setSliderDown(true);
        progress->setSliderPosition(950);
        progress->setSliderPosition(700);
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
        CHECK(recording->writes_ == beforePausedSeek);
        recording->frames_ = 0;
        recording->block_  = false;
        pause->click();
        REQUIRE(wait_for([&] { return sample->isEnabled(); }));
        CHECK(status->text() == QStringLiteral("Playback finished."));
        CHECK(recording->frames_ == 74'400 + 48'000);

        recording->frames_ = 0;
        recording->block_  = true;
        sample->click();
        REQUIRE(wait_for([&] { return progress->isEnabled(); }));
        const auto beforeEnd{recording->frames_.load()};
        progress->triggerAction(QAbstractSlider::SliderToMaximum);
        REQUIRE(wait_for([&] { return sample->isEnabled(); }));
        CHECK(status->text() == QStringLiteral("Playback finished."));
        CHECK_FALSE(progress->isEnabled());
        CHECK(recording->frames_ == beforeEnd);
        recording->frames_ = 0;
        sample->click();
        REQUIRE(wait_for([&] { return progress->isEnabled(); }));
        progress->setValue(400);
        stop->click();
        REQUIRE(wait_for([&] { return sample->isEnabled(); }));
        CHECK(status->text() == QStringLiteral("Playback stopped."));

        recording->frames_ = 0;
        REQUIRE(select(selected));
        REQUIRE(wait_for([&] { return progress->isEnabled(); }));
        pause->click();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Paused"); }));
        progress->triggerAction(QAbstractSlider::SliderToMaximum);
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Paused") && progress->value() == 1800; }));
        pause->click();
        REQUIRE(wait_for([&] { return sample->isEnabled(); }));
        CHECK(status->text() == QStringLiteral("Playback finished."));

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
            REQUIRE(select(QString::fromUtf8(TONE_FERRY_SEEK_FIXTURES) + "/" + file));
            REQUIRE(wait_for([&] { return progress->isEnabled(); }));
            REQUIRE(progress->maximum() == target + 1);
            pause->click();
            REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Paused"); }));
            progress->setValue(target);
            REQUIRE(wait_for([&] { return progress->isEnabled() && status->text() == QStringLiteral("Paused"); }));
            CHECK(progress->value() == target);
            recording->block_ = false;
            pause->click();
            REQUIRE(wait_for([&] { return sample->isEnabled(); }));
            CHECK(status->text() == QStringLiteral("Playback finished."));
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
        REQUIRE(select(selected));
        REQUIRE(wait_for([&] { return progress->isEnabled(); }));
        REQUIRE(QFile::rename(selected, selected + QStringLiteral(".old")));
        REQUIRE(QFile::copy(QString::fromUtf8(TONE_FERRY_SAMPLE), selected));
        progress->setValue(600);
        REQUIRE(wait_for([&] { return sample->isEnabled(); }));
        CHECK(status->text().contains(QStringLiteral("could not")));
        recording->frames_ = 0;
        recording->block_  = true;
        sample->click();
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
        sample->click();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playing"); }));
        pause->click();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Paused"); }));
        const auto stopsBefore{recording->stops_.load()};
        REQUIRE(stop->isEnabled());
        CHECK(window->focusWidget() == stop);
        auto pressSpace = [&](QEvent::Type type) {
            QKeyEvent keyEvent{type, Qt::Key_Space, Qt::NoModifier};
            QApplication::sendEvent(stop, &keyEvent);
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
        CHECK(window->focusWidget() == sample);
        const auto stoppedFrames{recording->frames_.load()};
        const auto stoppedWrites{recording->writes_.load()};
        recording->block_ = false;
        QApplication::processEvents();
        CHECK(recording->frames_ == stoppedFrames);
        CHECK(recording->writes_ == stoppedWrites);

        sample->click();
        REQUIRE(stop->isEnabled());
        stop->click();
        REQUIRE(wait_for([&] { return sample->isEnabled(); }));
        CHECK(status->text() == QStringLiteral("Playback stopped."));
        CHECK(recording->writes_ == stoppedWrites);

        sample->click();
        REQUIRE(wait_for([&] { return sample->isEnabled(); }));
        CHECK(status->text() == QStringLiteral("Playback finished."));
        CHECK(recording->frames_ == stoppedFrames + 86'400 + 48'000);

        recording->frames_ = 0;
        recording->block_  = true;
        sample->click();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playing"); }));
        recording->failWrites_ = true;
        REQUIRE(wait_for([&] { return sample->isEnabled(); }));
        CHECK(status->text().contains(QStringLiteral("Audio output is unavailable")));
        recording->failWrites_ = false;

        recording->frames_ = 0;
        recording->block_  = true;
        sample->click();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playing"); }));
        pause->click();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Paused"); }));
    }
    else
    {
        auto* pause{window->findChild<QPushButton*>(QStringLiteral("pausePlayback"))};
        REQUIRE(pause);
        sample->click();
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
        stop->click();
        REQUIRE(wait_for([&] { return sample->isEnabled(); }));
        CHECK(status->text() == QStringLiteral("Playback stopped."));
        sample->click();
        REQUIRE(wait_for([&] { return status->text() == QStringLiteral("Playing"); }));
    }
    return check(window->close() && shell.shutdown().has_value(), "closing didn't cancel and reap playback");
}
} /* namespace */

TEST_CASE("desktop opens a selected FLAC and the bundled sample through the signed provider")
{
    REQUIRE(run(qEnvironmentVariableIsSet("TONEFERRY_TEST_DESKTOP_DEVICE")));
}

TEST_CASE("desktop disables playback after stop failure closes the output")
{
    REQUIRE(run(false, true));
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
