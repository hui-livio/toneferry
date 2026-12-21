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

TEST_CASE("PipeWire refuses fixed routes and unavailable servers", "[pw-offline]")
{
    const auto             output{make_pipewire_audio_output()};
    const audio::PcmFormat format{.sampleRate_ = 48000};
    CHECK_FALSE(output->start());
    CHECK_FALSE(output->query_timing());
    CHECK_FALSE(output->set_volume(std::numeric_limits<float>::quiet_NaN()));
    const auto invalid{output->open({}, {})};
    REQUIRE_FALSE(invalid);
    CHECK(invalid.error().code_ == ErrorCode::InvalidArgument);
    const auto fixed{output->open({audio::DeviceRouteMode::Fixed, "missing"}, format)};
    REQUIRE_FALSE(fixed);
    CHECK(fixed.error().code_ == ErrorCode::Unsupported);
    const auto missing{output->open({}, format)};
    REQUIRE_FALSE(missing);
    CHECK(missing.error().code_ == ErrorCode::AudioDeviceUnavailable);
    output->close();
    output->close();
}

TEST_CASE("PipeWire preserves paused frames and discards stopped frames", "[pw-private]")
{
    REQUIRE(std::getenv("TONEFERRY_TEST_PIPEWIRE_SOCKET") != nullptr);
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
} /* namespace */
