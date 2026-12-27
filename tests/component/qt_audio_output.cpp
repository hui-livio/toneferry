#include <QCoreApplication>
#include <catch2/catch_test_macros.hpp>

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.Detail.QtOutputBuffer;
import ToneFerry.Platform.Arch.QtAudioOutput;
#ifdef TONE_FERRY_WSLG_AUDIO
import ToneFerry.Platform.Arch.WslgAudioOutput;
#endif

namespace
{
namespace audio = tone_ferry::core::audio;
namespace arch  = tone_ferry::platform::arch;
using tone_ferry::core::domain::ErrorCode;

bool has_error(const auto& result, ErrorCode code)
{
    return !result && result.error().code_ == code;
}

TEST_CASE("Qt device callback copies whole frames across wrap and excludes underrun silence", "[qt-buffer]")
{
    const audio::PcmFormat format{
        .sampleRate_ = 1000, .layout_ = audio::ChannelLayout::Mono, .sampleType_ = audio::SampleType::Signed16};
    arch::detail::QtOutputBuffer buffer{format, 2};
    std::array<std::int16_t, 3>  source{1, 2, 3};
    auto                         bytes{std::as_bytes(std::span{source})};
    CHECK(buffer.write({bytes, std::numeric_limits<std::size_t>::max()}).status_ ==
          audio::WriteStatus::InvalidArgument);
    auto first{buffer.write({bytes, 3})};
    REQUIRE(first.status_ == audio::WriteStatus::WouldBlock);
    REQUIRE(first.acceptedFrames_ == 2);
    auto blocked{buffer.write({bytes.last(2), 1})};
    CHECK(blocked.status_ == audio::WriteStatus::WouldBlock);
    CHECK(blocked.acceptedFrames_ == 0);
    CHECK(buffer.write({bytes, std::numeric_limits<std::size_t>::max()}).status_ ==
          audio::WriteStatus::InvalidArgument);
    source[0] = source[1] = -1;
    std::array<std::int16_t, 2> prefix{};
    buffer.fill(std::as_writable_bytes(std::span{prefix}));
    CHECK((prefix == std::array<std::int16_t, 2>{1, 2}));
    source = {3, 4, 5};
    REQUIRE(buffer.write({bytes.first(4), 2}).status_ == audio::WriteStatus::Ok);
    auto timing{buffer.timing()};
    CHECK(timing.renderedFrames_ == 2);
    CHECK(timing.queuedFrames_ == 2);
    CHECK(timing.latencyMs_ == 2);
    CHECK_FALSE(timing.precise_);
    std::array<std::int16_t, 3> tail{-1, -1, -1};
    buffer.fill(std::as_writable_bytes(std::span{tail}));
    CHECK((tail == std::array<std::int16_t, 3>{3, 4, 0}));
    buffer.fill(std::as_writable_bytes(std::span{tail}));
    CHECK((tail == std::array<std::int16_t, 3>{}));
    CHECK(buffer.timing().renderedFrames_ == 4);
    CHECK(buffer.timing().queuedFrames_ == 0);
}

TEST_CASE("Qt output without an audio server fails closed", "[qt-no-device]")
{
    int                    argc{1};
    char                   name[]{"qt-output"};
    char*                  argv[]{name, nullptr};
    const QCoreApplication app{argc, argv};
    const auto             output{arch::make_qt_audio_output()};
    CHECK_FALSE(output->default_device());
    CHECK(output->enumerate_devices().empty());
    const audio::PcmFormat format{.sampleRate_ = 48000};
    CHECK(has_error(output->open({}, {}), ErrorCode::InvalidArgument));
    CHECK(has_error(output->open({audio::DeviceRouteMode::Fixed, "missing"}, format), ErrorCode::Unsupported));
    const auto opened{output->open({}, format)};
    REQUIRE_FALSE(opened);
    CHECK(opened.error().code_ == ErrorCode::AudioDeviceUnavailable);
    CHECK_FALSE(output->query_timing());
    CHECK_FALSE(output->start());
    CHECK_FALSE(output->pause());
    CHECK_FALSE(output->stop());
    CHECK(output->submit_pcm({}).status_ == audio::WriteStatus::InvalidState);
    CHECK(output->set_volume(0.0F));
    CHECK_FALSE(output->set_volume(std::numeric_limits<float>::quiet_NaN()));
    CHECK_FALSE(output->set_volume(1.1F));
    output->close();
    output->close();
}

#ifdef TONE_FERRY_WSLG_AUDIO
TEST_CASE("WSLg default output consumes silence and never substitutes for a fixed device", "[.][wslg-output]")
{
    using namespace std::chrono_literals;
    auto                   output{arch::make_wslg_audio_output()};
    const audio::PcmFormat format{.sampleRate_ = 48000};
    CHECK(has_error(output->open({audio::DeviceRouteMode::Fixed, "missing"}, format), ErrorCode::Unsupported));
    CHECK(has_error(output->open({}, {}), ErrorCode::InvalidArgument));
    for (int run{}; run < 2; ++run)
    {
        REQUIRE(output->open({}, format));
        REQUIRE(output->default_device());
        CHECK_FALSE(output->opened_device_name().empty());
        CHECK_FALSE(output->set_volume(-1.0F));
        REQUIRE(output->set_volume(0.0F));
        REQUIRE(output->start());
        const std::array<std::byte, 8192> silence{};
        const audio::PcmView              pcm{silence, silence.size() / format.bytes_per_frame()};
        REQUIRE(output->submit_pcm(pcm).acceptedFrames_ == pcm.frameCount_);
        REQUIRE(output->pause());
        CHECK(output->submit_pcm(pcm).status_ == audio::WriteStatus::InvalidState);
        REQUIRE(output->start());
        const auto deadline{std::chrono::steady_clock::now() + 3s};
        while (std::chrono::steady_clock::now() < deadline)
        {
            const auto timing{output->query_timing()};
            REQUIRE(timing);
            if (timing->queuedFrames_ == 0)
                break;
            std::this_thread::sleep_for(10ms);
        }
        REQUIRE(output->query_timing().value().renderedFrames_ == pcm.frameCount_);
        REQUIRE(output->stop());
        REQUIRE(output->start());
        CHECK(output->query_timing().value().renderedFrames_ == 0);
        REQUIRE(output->stop());
        output->close();
        CHECK_FALSE(output->query_timing());
    }
}
#endif

TEST_CASE("Qt output rejects PulseAudio even with a usable default device", "[.][qt-pulseaudio]")
{
    int                    argc{1};
    char                   name[]{"qt-pulseaudio"};
    char*                  argv[]{name, nullptr};
    const QCoreApplication app{argc, argv};
    const auto             output{arch::make_qt_audio_output()};
    REQUIRE(output->default_device());
    const auto opened{output->open({}, {.sampleRate_ = 48000})};
    REQUIRE(has_error(opened, ErrorCode::Unsupported));
    CHECK(opened.error().messageKey_ == "audio.pulseaudio_output_unsupported");
    CHECK(has_error(output->start(), ErrorCode::InvalidState));
    CHECK(has_error(output->stop(), ErrorCode::InvalidState));
    output->close();
}

TEST_CASE("Qt output reports a device thread startup failure", "[.][qt-thread-start-failure]")
{
    int                    argc{1};
    char                   name[]{"qt-thread-start-failure"};
    char*                  argv[]{name, nullptr};
    const QCoreApplication app{argc, argv};
    const auto             output{arch::make_qt_audio_output()};
    const auto             opened{output->open({}, {.sampleRate_ = 48000})};
    REQUIRE(has_error(opened, ErrorCode::AudioDeviceUnavailable));
    CHECK(opened.error().messageKey_ == "audio.device_thread_start_failed");
    CHECK_FALSE(output->default_device());
    CHECK(output->enumerate_devices().empty());
    output->close();
}

TEST_CASE("Qt device pauses, discards and restarts without replaying old PCM", "[.][qt-device]")
{
    int                    argc{1};
    char                   name[]{"qt-device"};
    char*                  argv[]{name, nullptr};
    const QCoreApplication app{argc, argv};
    auto                   output{arch::make_qt_audio_output()};
    const auto             device{output->default_device()};
    REQUIRE(device);
    REQUIRE(std::ranges::contains(output->enumerate_devices(), device->deviceId_, &audio::OutputDeviceView::deviceId_));
    const audio::DeviceSelection fixed{audio::DeviceRouteMode::Fixed, device->deviceId_};
    CHECK(has_error(output->open(fixed, {.sampleRate_ = 48000}), ErrorCode::Unsupported));
    for (const auto request : {
             audio::PcmFormat{.sampleRate_ = 44100,
                              .layout_     = audio::ChannelLayout::Mono,
                              .sampleType_ = audio::SampleType::Signed16},
             audio::PcmFormat{.sampleRate_ = std::numeric_limits<int>::max()}
    })
    {
        const auto format{output->open({}, request)};
        REQUIRE(format);
        REQUIRE(format->sampleRate_ < std::numeric_limits<int>::max());
        CHECK(has_error(output->open({}, request), ErrorCode::InvalidState));
        REQUIRE(output->start());
        CHECK(has_error(output->start(), ErrorCode::InvalidState));
        constexpr std::size_t        kFrames{32768};
        const std::vector<std::byte> silence(kFrames * format->bytes_per_frame());
        const auto                   write{output->submit_pcm({silence, kFrames})};
        REQUIRE(write.status_ == audio::WriteStatus::WouldBlock);
        REQUIRE(write.acceptedFrames_ > 0);
        REQUIRE(output->pause());
        CHECK(output->submit_pcm({silence, kFrames}).status_ == audio::WriteStatus::InvalidState);
        const auto paused{output->query_timing()};
        REQUIRE(paused);
        CHECK(paused->renderedFrames_ + paused->queuedFrames_ == write.acceptedFrames_);
        REQUIRE(output->start());
        REQUIRE(output->stop());
        REQUIRE(output->start());
        const auto restarted{output->query_timing()};
        REQUIRE(restarted);
        CHECK(restarted->renderedFrames_ == 0);
        CHECK(restarted->queuedFrames_ == 0);
        output->close();
        CHECK(has_error(output->query_timing(), ErrorCode::InvalidState));
    }
}

void check_output_loss(const char* trigger, bool serverDisconnect)
{
    using namespace std::chrono_literals;
    int                    argc{1};
    char                   name[]{"qt-output-loss"};
    char*                  argv[]{name, nullptr};
    const QCoreApplication app{argc, argv};
    auto                   output{arch::make_qt_audio_output()};
    const auto             format{output->open({}, {.sampleRate_ = 48000})};
    REQUIRE(format);
    REQUIRE(output->start());
    const std::array<std::byte, 8> silence{};
    const audio::PcmView           pcm{std::span{silence}.first(format->bytes_per_frame()), 1};
    REQUIRE(output->submit_pcm(pcm).acceptedFrames_ == 1);
    if (serverDisconnect)
    {
        const auto deadline{std::chrono::steady_clock::now() + 5s};
        while (output->query_timing().value_or(audio::OutputTiming{}).renderedFrames_ == 0 &&
               std::chrono::steady_clock::now() < deadline)
        {
            QCoreApplication::processEvents();
            std::this_thread::sleep_for(5ms);
        }
        const auto timing{output->query_timing()};
        REQUIRE(timing);
        REQUIRE(timing->renderedFrames_ == 1);
    }
    std::cout << trigger << std::endl;
    const auto deadline{std::chrono::steady_clock::now() + (serverDisconnect ? 2s : 10s)};
    auto       status{audio::WriteStatus::Ok};
    do
    {
        QCoreApplication::processEvents();
        status = output->submit_pcm(pcm).status_;
        if (status == audio::WriteStatus::DeviceUnavailable)
        {
            break;
        }
        std::this_thread::sleep_for(5ms);
    }
    while (std::chrono::steady_clock::now() < deadline);
    CHECK(status == audio::WriteStatus::DeviceUnavailable);
    CHECK(has_error(output->query_timing(), ErrorCode::AudioDeviceUnavailable));
    REQUIRE(output->stop());
    if (serverDisconnect)
    {
        CHECK(has_error(output->query_timing(), ErrorCode::AudioDeviceUnavailable));
    }
    CHECK(has_error(output->start(), ErrorCode::AudioDeviceUnavailable));
    output->close();
    CHECK(has_error(output->query_timing(), ErrorCode::InvalidState));
}

TEST_CASE("Qt reports loss of the opened default route while submitting PCM", "[.][qt-device-removal]")
{
    check_output_loss("Change the default test sink or remove the active sink now", false);
}

#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
TEST_CASE("Qt reports PipeWire server disconnect without attempting to restart the dead output",
          "[.][qt-server-disconnect]")
{
    check_output_loss("Stop the isolated PipeWire server now", true);
}
#endif
} /* namespace */
