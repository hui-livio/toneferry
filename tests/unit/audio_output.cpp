#include "toneferry/core/audio/audio_output.hpp"

#include "mock_audio_output.hpp"
#include "toneferry/core/audio/output_pump.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <limits>
#include <stdexcept>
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

template <typename T> bool hasError(const toneferry::core::domain::Result<T>& result, ErrorCode code) {
    return !result && result.error().code == code;
}

TEST_CASE("audio.output.pump limits the actual submitted PCM prefix", "[audio][mock][limits]") {
    using namespace toneferry::core::domain;
    auto format       = monoFormat;
    format.sampleRate = 44100;
    const MediaEdition clip{.extent = MediaExtent::Preview, .previewEndMs = 1};
    PcmRingBuffer      ring{format, 12};
    MockAudioOutput    output{
        12, {1, 0, 8}
    };
    REQUIRE(output.open(DeviceSelection{}, format) == format);
    REQUIRE(output.start());
    std::array<std::byte, 12> bytes{};
    for (std::size_t i = 0; i < bytes.size(); ++i)
        bytes[i] = static_cast<std::byte>(i + 1);
    REQUIRE(ring.write({bytes, 6}).acceptedFrames == 6);
    /* One millisecond contains 44 whole output frames. Seek to frame 41, leaving three. */
    OutputPump pump{ring, output, clip, 41};
    const auto window = pump.previewWindow();
    REQUIRE(window);
    CHECK(window->startPositionMs() == 0);
    CHECK(window->sampleRate() == format.sampleRate);
    CHECK(window->frameCount() == 3);
    auto step = pump.pumpOnce();
    CHECK(step.write.acceptedFrames == 1);
    CHECK_FALSE(step.previewLimitReached);
    REQUIRE(output.pause());
    REQUIRE(output.start());
    step = pump.pumpOnce();
    CHECK(step.write.status == WriteStatus::WouldBlock);
    CHECK_FALSE(step.previewLimitReached);
    step = pump.pumpOnce();
    CHECK(step.write.acceptedFrames == 2);
    REQUIRE(step.previewLimitReached);
    CHECK(pump.previewWindow() == window);
    CHECK(pump.pumpOnce().write.acceptedFrames == 0);
    CHECK(ring.readableFrames() == 3);
    CHECK(std::ranges::equal(output.capturedBytes(), std::span(bytes).first(6)));
    CHECK_THROWS_AS((OutputPump{ring, output, clip, 45}), std::invalid_argument);
}

TEST_CASE("audio.output.pump requires clip-only input if a preview has no end", "[audio][mock][limits]") {
    using namespace toneferry::core::domain;
    PcmRingBuffer   ring{monoFormat, 4};
    MockAudioOutput output{4, {}};
    REQUIRE(output.open(DeviceSelection{}, monoFormat) == monoFormat);
    REQUIRE(output.start());
    MediaEdition media{};
    auto         input = PreviewInput::RequireFrameLimit;
    SECTION("already clipped preview") {
        media.extent = MediaExtent::Preview;
        CHECK_THROWS_AS((OutputPump{ring, output, media, 0}), std::invalid_argument);
        input = PreviewInput::AlreadyClipped;
    }
    SECTION("full track") { media.extent = MediaExtent::FullTrack; }
    OutputPump pump{ring, output, media, 0, input};
    CHECK(pump.pumpOnce().write.status == WriteStatus::WouldBlock);
    REQUIRE(ring.write({oneFrame, 1}).acceptedFrames == 1);
    const auto result = pump.pumpOnce();
    CHECK_FALSE(result.previewLimitReached);
    CHECK(result.write.acceptedFrames == 1);
    CHECK(ring.readableFrames() == 0);
    CHECK(std::ranges::equal(output.capturedBytes(), oneFrame));
}

TEST_CASE("audio.output.pump rejects unclassified media before submitting PCM", "[audio][mock][limits]") {
    using namespace toneferry::core::domain;
    PcmRingBuffer   ring{monoFormat, 4};
    MockAudioOutput output{4, {}};
    REQUIRE(output.open({}, monoFormat));
    REQUIRE(output.start());
    REQUIRE(ring.write({oneFrame, 1}).acceptedFrames == 1);
    MediaEdition media{};
    SECTION("structured variant") { media.variant = VariantId{Uuid::randomV4()}; }
    SECTION("version without a variant") { media.version = MediaVersionId{Uuid::randomV4()}; }
    SECTION("missing legacy metadata is not proof either") {}
    for (const auto input : {PreviewInput::RequireFrameLimit, PreviewInput::AlreadyClipped}) {
        CHECK_THROWS_AS((OutputPump{ring, output, media, 0, input}.pumpOnce()), std::invalid_argument);
        CHECK(output.capturedBytes().empty());
        CHECK(ring.readableFrames() == 1);
    }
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
    REQUIRE((timing && timing->precise && timing->renderedFrames == 1 && timing->queuedFrames == frameCount - 1 &&
             timing->latencyMs == frameCount - 1));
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
    REQUIRE((output.open(DeviceSelection{}, monoFormat).has_value() && output.activeDeviceId() == "speaker"));
    output.setDevices({
        {"speaker", "Speaker", false},
        {"headset", "Headset", true }
    });
    REQUIRE(output.activeDeviceId() == "speaker");
    output.close();
    REQUIRE((output.open(DeviceSelection{}, monoFormat).has_value() && output.activeDeviceId() == "headset"));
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
    REQUIRE((timing && timing->precise && timing->renderedFrames == 1 && timing->queuedFrames == 0 &&
             timing->latencyMs == 0));
    REQUIRE((output->setVolume(1.0F).has_value() && output->setVolume(0.0F).has_value() &&
             hasError(output->setVolume(std::numeric_limits<float>::quiet_NaN()), ErrorCode::InvalidArgument) &&
             hasError(output->setVolume(std::numeric_limits<float>::infinity()), ErrorCode::InvalidArgument)));
    REQUIRE((output->pause().has_value() && output->submitPcm({oneFrame, 1}).status == WriteStatus::InvalidState));
    REQUIRE(output->stop().has_value());
    const auto stopped = output->queryTiming();
    REQUIRE((stopped && stopped->renderedFrames == 0));
    output->close();
    output->close();
    REQUIRE(hasError(output->queryTiming(), ErrorCode::InvalidState));
}

}  // namespace
