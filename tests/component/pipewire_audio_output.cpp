#include <catch2/catch_test_macros.hpp>

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.PipeWireAudioOutput;

namespace
{
namespace audio = tone_ferry::core::audio;
using tone_ferry::core::domain::ErrorCode;
using tone_ferry::platform::arch::make_pipewire_audio_output;
using namespace std::chrono_literals;

TEST_CASE("PipeWire rejects empty fixed routes and unavailable servers", "[pw-offline]")
{
    const auto             output{make_pipewire_audio_output()};
    const audio::PcmFormat format{.sampleRate_ = 48000};
    CHECK_FALSE(output->start());
    CHECK_FALSE(output->query_timing());
    CHECK_FALSE(output->set_volume(std::numeric_limits<float>::quiet_NaN()));
    const auto invalid{output->open({}, {})};
    REQUIRE_FALSE(invalid);
    CHECK(invalid.error().code_ == ErrorCode::InvalidArgument);
    const auto fixed{output->open({audio::DeviceRouteMode::Fixed, ""}, format)};
    REQUIRE_FALSE(fixed);
    CHECK(fixed.error().code_ == ErrorCode::InvalidArgument);
    const auto missing{output->open({}, format)};
    REQUIRE_FALSE(missing);
    CHECK(missing.error().code_ == ErrorCode::AudioDeviceUnavailable);
    output->close();
    output->close();
}

TEST_CASE("PipeWire preserves paused frames and discards stopped frames", "[pw-private]")
{
    REQUIRE(std::getenv("TONEFERRY_TEST_PIPEWIRE_SOCKET") != nullptr);
    std::stop_source cancelled;
    cancelled.request_stop();
    REQUIRE(tone_ferry::platform::arch::discover_pipewire_devices(cancelled.get_token()).empty());
    const auto devices{tone_ferry::platform::arch::discover_pipewire_devices({})};
    REQUIRE(std::ranges::any_of(
        devices, [](const auto& sink) { return sink.deviceId_ == "toneferry_ci" && sink.isSystemDefault_; }));
    const auto output{make_pipewire_audio_output()};
    for (const auto format : {
             audio::PcmFormat{.sampleRate_ = 48000},
             audio::PcmFormat{44100, audio::ChannelLayout::Mono, audio::SampleType::Signed16}
    })
    {
        CAPTURE(format.sampleRate_);
        const auto opened{output->open({}, format)};
        REQUIRE(opened);
        REQUIRE(opened->bytes_per_frame() == format.bytes_per_frame());
        REQUIRE(output->set_volume(0.5F));
        REQUIRE(output->start());
        constexpr std::size_t  kFrames{65536};
        std::vector<std::byte> samples(kFrames * format.bytes_per_frame());
        CHECK(output->submit_pcm({samples, 1}).status_ == audio::WriteStatus::InvalidArgument);
        const auto write{output->submit_pcm({samples, kFrames})};
        REQUIRE(write.status_ == audio::WriteStatus::WouldBlock);
        REQUIRE(write.acceptedFrames_ > 0);
        REQUIRE(write.acceptedFrames_ < kFrames);
        REQUIRE(output->pause());
        const auto paused{output->query_timing()};
        REQUIRE(paused);
        REQUIRE(paused->queuedFrames_ > 0);
        CHECK(paused->renderedFrames_ + paused->queuedFrames_ == write.acceptedFrames_);
        std::this_thread::sleep_for(60ms);
        const auto still{output->query_timing()};
        REQUIRE(still);
        CHECK(still->queuedFrames_ == paused->queuedFrames_);
        REQUIRE(output->start());
        const auto deadline{std::chrono::steady_clock::now() + 2s};
        for (;;)
        {
            const auto timing{output->query_timing()};
            REQUIRE(timing);
            CHECK(timing->renderedFrames_ + timing->queuedFrames_ == write.acceptedFrames_);
            if (!timing->queuedFrames_)
                break;
            REQUIRE(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(10ms);
        }
        REQUIRE(output->submit_pcm({samples, kFrames}).acceptedFrames_ > 0);
        REQUIRE(output->stop());
        REQUIRE(output->start());
        const auto reset{output->query_timing()};
        REQUIRE(reset);
        CHECK(reset->renderedFrames_ == 0);
        CHECK(reset->queuedFrames_ == 0);
        output->close();
        CHECK_FALSE(output->query_timing());
    }
}

bool wait_for(auto predicate)
{
    const auto deadline{std::chrono::steady_clock::now() + 4s};
    do
    {
        if (predicate())
            return true;
        std::this_thread::sleep_for(20ms);
    }
    while (std::chrono::steady_clock::now() < deadline);
    return false;
}

TEST_CASE("PipeWire explicitly reopens on the new default after sink removal", "[pw-default]")
{
    REQUIRE(std::getenv("TONEFERRY_TEST_PIPEWIRE_SOCKET") != nullptr);
    const auto                  output{make_pipewire_audio_output()};
    const audio::PcmFormat      format{.sampleRate_ = 48000};
    std::array<std::byte, 4096> silence{};
    const audio::PcmView        pcm{silence, silence.size() / format.bytes_per_frame()};
    for (const std::string_view id : {"toneferry_ci", "toneferry_headphones"})
    {
        CAPTURE(id);
        audio::OptionalDevice device{};
        REQUIRE(wait_for([&] {
            device = output->default_device();
            return device && device->deviceId_ == id;
        }));
        output->close();
        REQUIRE(output->open({}, format));
        REQUIRE(output->opened_device_name() == device->displayName_);
        REQUIRE(output->start());
        const auto initial{output->query_timing()};
        REQUIRE(initial);
        REQUIRE(initial->renderedFrames_ == 0);
        REQUIRE(initial->queuedFrames_ == 0);
        REQUIRE(output->submit_pcm(pcm).status_ == audio::WriteStatus::Ok);
        REQUIRE(wait_for([&] {
            const auto timing{output->query_timing()};
            return timing && timing->renderedFrames_ == pcm.frameCount_ && timing->queuedFrames_ == 0;
        }));
        /* en: Keep the stream open through removal. WirePlumber may move it before the caller rebuilds.
           zh_CN: 移除时保持流打开，WirePlumber 可能在调用方重建之前迁移流。 */
        if (id == "toneferry_ci")
            std::ofstream{"default-playing"} << "ready";
    }
    output->close();
}

TEST_CASE("Fixed PipeWire output stays lost until explicitly reopened", "[pw-route]")
{
    REQUIRE(std::getenv("TONEFERRY_TEST_PIPEWIRE_SOCKET") != nullptr);
    const auto                   output{make_pipewire_audio_output()};
    const audio::PcmFormat       format{.sampleRate_ = 48000};
    const audio::DeviceSelection fixed{audio::DeviceRouteMode::Fixed, "toneferry_headphones"};
    const auto                   present = [&] {
        return std::ranges::contains(output->enumerate_devices(), fixed.deviceId_, &audio::OutputDeviceView::deviceId_);
    };
    REQUIRE(wait_for(present));
    const auto primary{output->default_device()};
    REQUIRE(primary);
    CHECK(primary->deviceId_ == "toneferry_ci");
    CHECK(primary->isSystemDefault_);
    REQUIRE(output->open(fixed, format));
    CHECK_FALSE(output->opened_device_name().empty());
    const auto linked{output->linked_device()};
    REQUIRE(linked);
    CHECK(linked->deviceId_ == fixed.deviceId_);
    REQUIRE(output->start());
    std::array<std::byte, 4096> silence{};
    const audio::PcmView        pcm{silence, silence.size() / format.bytes_per_frame()};
    REQUIRE(output->submit_pcm(pcm).status_ == audio::WriteStatus::Ok);
    REQUIRE(wait_for([&] {
        const auto timing{output->query_timing()};
        return timing && timing->renderedFrames_ > 0;
    }));
    /* en: The private fixture removes only the linked sink. A live default must never receive its stream.
       zh_CN: 私有夹具只移除已连接的设备，现存默认输出不得接管这条流。 */
    std::ofstream{"playing"} << "ready";
    REQUIRE(wait_for([&] {
        const auto timing{output->query_timing()};
        return !timing && timing.error().code_ == ErrorCode::AudioDeviceUnavailable;
    }));
    CHECK(output->submit_pcm(pcm).status_ == audio::WriteStatus::DeviceUnavailable);
    CHECK_FALSE(output->linked_device());
    CHECK(linked->deviceId_ == fixed.deviceId_);
    const auto missing{make_pipewire_audio_output()->open(fixed, format)};
    REQUIRE_FALSE(missing);
    CHECK(missing.error().code_ == ErrorCode::AudioDeviceUnavailable);
    std::ofstream{"detached"} << "ready";
    REQUIRE(wait_for(present));
    CHECK(output->submit_pcm(pcm).status_ == audio::WriteStatus::DeviceUnavailable);
    CHECK_FALSE(output->start());
    output->close();
    REQUIRE(output->open(fixed, format));
    REQUIRE(output->start());
    const auto initial{output->query_timing()};
    REQUIRE(initial);
    REQUIRE(initial->renderedFrames_ == 0);
    REQUIRE(initial->queuedFrames_ == 0);
    REQUIRE(output->submit_pcm(pcm).status_ == audio::WriteStatus::Ok);
    REQUIRE(wait_for([&] {
        const auto timing{output->query_timing()};
        return timing && timing->renderedFrames_ == pcm.frameCount_ && timing->queuedFrames_ == 0;
    }));
    output->close();
}
} /* namespace */
