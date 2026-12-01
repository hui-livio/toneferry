#include "toneferry/core/audio/audio_output.hpp"

#include "mock_audio_output.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <limits>
#include <string_view>

namespace {

using namespace toneferry::core::audio;
using toneferry::core::audio::test::MockAudioOutput;
using toneferry::core::domain::ErrorCode;

constexpr PcmFormat monoFormat{
    .sampleRate = 1000,
    .layout     = ChannelLayout::Mono,
    .sampleType = SampleType::Signed16,
};
constexpr std::array<std::byte, 2> oneFrame{};

template <typename T>
bool hasError(const toneferry::core::domain::Result<T>& result, ErrorCode code) {
    return !result && result.error().code == code;
}

TEST_CASE("audio.output.short_writes_and_timing", "[audio][mock]") {
    constexpr std::size_t frameCount     = 4;
    constexpr std::size_t halfFrameCount = frameCount / 2;
    MockAudioOutput       output{
        frameCount, {halfFrameCount, 0, halfFrameCount}
    };
    REQUIRE(output.open(DeviceSelection{}, monoFormat) == monoFormat);
    REQUIRE(output.start().has_value());

    std::array<std::byte, frameCount * monoFormat.bytesPerFrame()> pcm{};
    for (std::size_t index = 0; index < pcm.size(); ++index) {
        pcm[index] = static_cast<std::byte>(index + 1);
    }
    const auto     expected    = pcm;
    constexpr auto prefixBytes = halfFrameCount * monoFormat.bytesPerFrame();
    const auto     result      = output.submitPcm({pcm, frameCount});
    REQUIRE((result.acceptedFrames == halfFrameCount && result.status == WriteStatus::WouldBlock));
    // 复用已接收前缀的内存；若后端错误借用输入，捕获结果就会被破坏。
    // Reuse memory for the accepted prefix; a backend that still borrows it will corrupt capture.
    std::ranges::fill(std::span{pcm}.first<prefixBytes>(), std::byte{});

    // 只重送未接收的尾部；零帧返回后使用同一个尾部继续提交。
    // Retry only the unaccepted tail; a zero-frame result leaves that tail unchanged.
    const PcmView tail{std::span{pcm}.subspan<prefixBytes>(), frameCount - halfFrameCount};
    const auto    blocked = output.submitPcm(tail);
    REQUIRE((blocked.acceptedFrames == 0 && blocked.status == WriteStatus::WouldBlock));
    const auto last = output.submitPcm(tail);
    REQUIRE((last.acceptedFrames == tail.frameCount && last.status == WriteStatus::Ok));
    std::ranges::fill(pcm, std::byte{});
    REQUIRE(std::ranges::equal(output.capturedBytes(), expected));
    REQUIRE(output.submitPcm({oneFrame, 1}).status == WriteStatus::WouldBlock);

    REQUIRE(output.advanceFrames(1) == 1);
    const auto timing = output.queryTiming();
    REQUIRE((timing && timing->precise && timing->renderedFrames == 1 &&
             timing->queuedFrames == frameCount - 1 && timing->latencyMs == frameCount - 1));
    REQUIRE((output.pause().has_value() && output.advanceFrames(frameCount) == 0));
    REQUIRE(output.submitPcm({oneFrame, 1}).status == WriteStatus::InvalidState);
    const auto paused = output.queryTiming();
    REQUIRE((paused && paused->renderedFrames == 1 && paused->queuedFrames == frameCount - 1));
    REQUIRE((output.start().has_value() && output.advanceFrames(frameCount) == frameCount - 1));
    const auto drained = output.queryTiming();
    REQUIRE((drained && drained->renderedFrames == frameCount && drained->queuedFrames == 0));
    REQUIRE((output.stop().has_value() && output.capturedBytes().empty()));
    const auto stopped = output.queryTiming();
    REQUIRE((stopped && stopped->renderedFrames == 0 && stopped->queuedFrames == 0));
    output.close();
    REQUIRE(hasError(output.queryTiming(), ErrorCode::InvalidState));
}

TEST_CASE("audio.output.device_routing", "[audio][mock]") {
    MockAudioOutput output{
        1, {},
         {{"speaker", "Speaker", true}, {"headset", "Headset", false}}
    };
    const auto initial = output.defaultDevice();
    REQUIRE((initial && initial->deviceId == "speaker" && output.enumerateDevices().size() == 2));
    REQUIRE((output.open(DeviceSelection{}, monoFormat).has_value() &&
             output.activeDeviceId() == "speaker"));
    output.setDevices({
        {"speaker", "Speaker", false},
        {"headset", "Headset", true }
    });
    REQUIRE(output.activeDeviceId() == "speaker");
    output.close();
    REQUIRE((output.open(DeviceSelection{}, monoFormat).has_value() &&
             output.activeDeviceId() == "headset"));
    output.close();

    const DeviceSelection fixed{.mode = DeviceRouteMode::Fixed, .deviceId = "headset"};
    REQUIRE((output.open(fixed, monoFormat).has_value() && output.start().has_value()));
    output.setDevices({
        {"speaker", "Speaker", true}
    });
    const auto write = output.submitPcm({oneFrame, 1});
    REQUIRE((write.status == WriteStatus::DeviceUnavailable && write.acceptedFrames == 0 &&
             output.activeDeviceId() == "headset"));
    REQUIRE(hasError(output.queryTiming(), ErrorCode::AudioDeviceUnavailable));
    REQUIRE((output.pause().has_value() && output.advanceFrames(1) == 0));
    output.close();
    REQUIRE(hasError(output.open(fixed, monoFormat), ErrorCode::AudioDeviceUnavailable));
}

TEST_CASE("audio.output.null_output", "[audio][null]") {
    auto output = makeNullAudioOutput();
    REQUIRE(hasError(output->start(), ErrorCode::InvalidState));
    REQUIRE(hasError(output->open({.mode = DeviceRouteMode::Fixed, .deviceId = "null"}, monoFormat),
                     ErrorCode::Unsupported));
    REQUIRE(hasError(output->open(DeviceSelection{}, PcmFormat{}), ErrorCode::InvalidArgument));
    REQUIRE(output->open(DeviceSelection{}, monoFormat).has_value());
    REQUIRE(hasError(output->open(DeviceSelection{}, monoFormat), ErrorCode::InvalidState));
    REQUIRE(output->start().has_value());
    const auto malformed = output->submitPcm({oneFrame, std::numeric_limits<std::size_t>::max()});
    REQUIRE((malformed.status == WriteStatus::InvalidArgument && malformed.acceptedFrames == 0));
    const auto valid = output->submitPcm({oneFrame, 1});
    REQUIRE((valid.status == WriteStatus::Ok && valid.acceptedFrames == 1));
    const auto timing = output->queryTiming();
    REQUIRE((timing && timing->precise && timing->renderedFrames == 1 &&
             timing->queuedFrames == 0 && timing->latencyMs == 0));
    REQUIRE((output->setVolume(1.0F).has_value() && output->setVolume(0.0F).has_value() &&
             hasError(output->setVolume(std::numeric_limits<float>::quiet_NaN()),
                      ErrorCode::InvalidArgument) &&
             hasError(output->setVolume(std::numeric_limits<float>::infinity()),
                      ErrorCode::InvalidArgument)));
    REQUIRE((output->pause().has_value() &&
             output->submitPcm({oneFrame, 1}).status == WriteStatus::InvalidState));
    REQUIRE(output->stop().has_value());
    const auto stopped = output->queryTiming();
    REQUIRE((stopped && stopped->renderedFrames == 0));
    output->close();
    output->close();
    REQUIRE(hasError(output->queryTiming(), ErrorCode::InvalidState));
}

}  // namespace
