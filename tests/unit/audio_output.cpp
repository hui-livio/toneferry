#include <catch2/catch_test_macros.hpp>

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.Test.MockAudioOutput;

namespace
{

using namespace tone_ferry::core::audio;
using tone_ferry::core::audio::test::MockAudioOutput;
using tone_ferry::core::domain::ErrorCode;

constexpr PcmFormat kMonoFormat{
    .sampleRate_ = 1000,
    .layout_     = ChannelLayout::Mono,
    .sampleType_ = SampleType::Signed16,
};
constexpr std::array<std::byte, 2> kOneFrame{};

template <typename T> bool has_error(const tone_ferry::core::domain::Result<T>& result, ErrorCode code)
{
    return !result && result.error().code_ == code;
}

TEST_CASE("audio.output.pump limits the actual submitted PCM prefix", "[audio][mock][limits]")
{
    using namespace tone_ferry::core::domain;
    auto format        = kMonoFormat;
    format.sampleRate_ = 44100;
    const MediaEdition clip{.extent_ = MediaExtent::Preview, .previewEndMs_ = 1};
    PcmRingBuffer      ring{format, 12};
    MockAudioOutput    output{
        12, {1, 0, 8}
    };
    REQUIRE(output.open(DeviceSelection{}, format) == format);
    REQUIRE(output.start());
    std::array<std::byte, 12> bytes{};
    for (std::size_t i = 0; i < bytes.size(); ++i)
        bytes[i] = static_cast<std::byte>(i + 1);
    REQUIRE(ring.write({bytes, 6}).acceptedFrames_ == 6);
    /* One millisecond contains 44 whole output frames. Seek to frame 41, leaving three. */
    OutputPump pump{ring, output, clip, 41};
    const auto window = pump.preview_window();
    REQUIRE(window);
    CHECK(window->start_position_ms() == 0);
    CHECK(window->sample_rate() == format.sampleRate_);
    CHECK(window->frame_count() == 3);
    auto step = pump.pump_once();
    CHECK(step.write_.acceptedFrames_ == 1);
    CHECK_FALSE(step.previewLimitReached_);
    REQUIRE(output.pause());
    REQUIRE(output.start());
    step = pump.pump_once();
    CHECK(step.write_.status_ == WriteStatus::WouldBlock);
    CHECK_FALSE(step.previewLimitReached_);
    step = pump.pump_once();
    CHECK(step.write_.acceptedFrames_ == 2);
    REQUIRE(step.previewLimitReached_);
    CHECK(pump.preview_window() == window);
    CHECK(pump.pump_once().write_.acceptedFrames_ == 0);
    CHECK(ring.readable_frames() == 3);
    CHECK(std::ranges::equal(output.captured_bytes(), std::span(bytes).first(6)));
    CHECK_THROWS_AS((OutputPump{ring, output, clip, 45}), std::invalid_argument);
}

TEST_CASE("audio.output.pump requires clip-only input if a preview has no end", "[audio][mock][limits]")
{
    using namespace tone_ferry::core::domain;
    PcmRingBuffer   ring{kMonoFormat, 4};
    MockAudioOutput output{4, {}};
    REQUIRE(output.open(DeviceSelection{}, kMonoFormat) == kMonoFormat);
    REQUIRE(output.start());
    MediaEdition media{};
    auto         input = PreviewInput::RequireFrameLimit;
    SECTION("already clipped preview")
    {
        media.extent_ = MediaExtent::Preview;
        CHECK_THROWS_AS((OutputPump{ring, output, media, 0}), std::invalid_argument);
        input = PreviewInput::AlreadyClipped;
    }
    SECTION("full track")
    {
        media.extent_ = MediaExtent::FullTrack;
    }
    OutputPump pump{ring, output, media, 0, input};
    CHECK(pump.pump_once().write_.status_ == WriteStatus::WouldBlock);
    REQUIRE(ring.write({kOneFrame, 1}).acceptedFrames_ == 1);
    const auto result = pump.pump_once();
    CHECK_FALSE(result.previewLimitReached_);
    CHECK(result.write_.acceptedFrames_ == 1);
    CHECK(ring.readable_frames() == 0);
    CHECK(std::ranges::equal(output.captured_bytes(), kOneFrame));
}

TEST_CASE("audio.output.pump rejects unclassified media before submitting PCM", "[audio][mock][limits]")
{
    using namespace tone_ferry::core::domain;
    PcmRingBuffer   ring{kMonoFormat, 4};
    MockAudioOutput output{4, {}};
    REQUIRE(output.open({}, kMonoFormat));
    REQUIRE(output.start());
    REQUIRE(ring.write({kOneFrame, 1}).acceptedFrames_ == 1);
    MediaEdition media{};
    SECTION("structured variant")
    {
        media.variant_ = VariantId{Uuid::random_v4()};
    }
    SECTION("version without a variant")
    {
        media.version_ = MediaVersionId{Uuid::random_v4()};
    }
    SECTION("missing legacy metadata is not proof either")
    {
    }
    for (const auto input : {PreviewInput::RequireFrameLimit, PreviewInput::AlreadyClipped})
    {
        CHECK_THROWS_AS((OutputPump{ring, output, media, 0, input}.pump_once()), std::invalid_argument);
        CHECK(output.captured_bytes().empty());
        CHECK(ring.readable_frames() == 1);
    }
}

TEST_CASE("RAL-AUDIO-01 full-track pump retains the unwritten suffix across a zero write", "[audio][mock][ring]")
{
    using namespace tone_ferry::core::domain;
    constexpr std::array<std::int16_t, 4> kSamples{-32768, 123, -456, 32767};
    constexpr std::array<std::int16_t, 2> kReplacement{17, 19};
    const auto                            expected{std::as_bytes(std::span{kSamples})};
    PcmRingBuffer                         ring{kMonoFormat, kSamples.size()};
    MockAudioOutput                       output{
        kSamples.size(), {2, 0, 2}
    };
    REQUIRE(output.open({}, kMonoFormat));
    REQUIRE(output.start());
    OutputPump pump{ring, output, MediaEdition{.extent_ = MediaExtent::FullTrack}, 0};
    REQUIRE(ring.write({expected, kSamples.size()}).acceptedFrames_ == kSamples.size());

    const auto first{pump.pump_once().write_};
    REQUIRE(first.status_ == WriteStatus::WouldBlock);
    REQUIRE(first.acceptedFrames_ == 2);
    /* en: Refill the two released slots immediately. The device must own its prefix and the pump
       must leave the two replacement frames queued behind the original suffix.
       zh_CN: 立即复用刚释放的两个槽位。设备必须持有已接收前缀，泵须把替换帧留在原后缀之后。 */
    REQUIRE(ring.write({std::as_bytes(std::span{kReplacement}), kReplacement.size()}).acceptedFrames_ == 2);
    const auto blocked{pump.pump_once().write_};
    REQUIRE(blocked.status_ == WriteStatus::WouldBlock);
    REQUIRE(blocked.acceptedFrames_ == 0);
    CHECK(ring.readable_frames() == kSamples.size());
    CHECK(std::ranges::equal(output.captured_bytes(), expected.first(2 * kMonoFormat.bytes_per_frame())));

    const auto resumed{pump.pump_once().write_};
    REQUIRE((resumed.status_ == WriteStatus::WouldBlock || resumed.status_ == WriteStatus::Ok));
    REQUIRE(resumed.acceptedFrames_ == 2);
    CHECK(std::ranges::equal(output.captured_bytes(), expected));
    REQUIRE(ring.readable_frames() == kReplacement.size());
    for (const auto sample : kReplacement)
    {
        const auto queued{ring.peek()};
        REQUIRE(queued.frameCount_ > 0);
        CHECK(std::ranges::equal(queued.bytes_.first(kMonoFormat.bytes_per_frame()),
                                 std::as_bytes(std::span{&sample, 1})));
        REQUIRE(ring.consume(1));
    }
}

TEST_CASE("audio.output.short_writes_and_timing", "[audio][mock]")
{
    constexpr std::size_t kFrameCount     = 4;
    constexpr std::size_t kHalfFrameCount = kFrameCount / 2;
    MockAudioOutput       output{
        kFrameCount, {kHalfFrameCount, 0, kHalfFrameCount}
    };
    REQUIRE(output.open(DeviceSelection{}, kMonoFormat) == kMonoFormat);
    REQUIRE(output.start().has_value());

    std::array<std::byte, kFrameCount * kMonoFormat.bytes_per_frame()> pcm{};
    for (std::size_t index = 0; index < pcm.size(); ++index)
    {
        pcm[index] = static_cast<std::byte>(index + 1);
    }
    const auto     expected     = pcm;
    constexpr auto kPrefixBytes = kHalfFrameCount * kMonoFormat.bytes_per_frame();
    const auto     result       = output.submit_pcm({pcm, kFrameCount});
    REQUIRE((result.acceptedFrames_ == kHalfFrameCount && result.status_ == WriteStatus::WouldBlock));
    // 复用已接收前缀的内存；若后端错误借用输入，捕获结果就会被破坏。
    // Reuse memory for the accepted prefix; a backend that still borrows it will corrupt capture.
    std::ranges::fill(std::span{pcm}.first<kPrefixBytes>(), std::byte{});

    // 只重送未接收的尾部；零帧返回后使用同一个尾部继续提交。
    // Retry only the unaccepted tail; a zero-frame result leaves that tail unchanged.
    const PcmView tail{std::span{pcm}.subspan<kPrefixBytes>(), kFrameCount - kHalfFrameCount};
    const auto    blocked = output.submit_pcm(tail);
    REQUIRE((blocked.acceptedFrames_ == 0 && blocked.status_ == WriteStatus::WouldBlock));
    const auto last = output.submit_pcm(tail);
    REQUIRE((last.acceptedFrames_ == tail.frameCount_ && last.status_ == WriteStatus::Ok));
    std::ranges::fill(pcm, std::byte{});
    REQUIRE(std::ranges::equal(output.captured_bytes(), expected));
    REQUIRE(output.submit_pcm({kOneFrame, 1}).status_ == WriteStatus::WouldBlock);

    REQUIRE(output.advance_frames(1) == 1);
    const auto timing = output.query_timing();
    REQUIRE((timing && timing->precise_ && timing->renderedFrames_ == 1 && timing->queuedFrames_ == kFrameCount - 1 &&
             timing->latencyMs_ == kFrameCount - 1));
    REQUIRE((output.pause().has_value() && output.advance_frames(kFrameCount) == 0));
    REQUIRE(output.submit_pcm({kOneFrame, 1}).status_ == WriteStatus::InvalidState);
    const auto paused = output.query_timing();
    REQUIRE((paused && paused->renderedFrames_ == 1 && paused->queuedFrames_ == kFrameCount - 1));
    REQUIRE((output.start().has_value() && output.advance_frames(kFrameCount) == kFrameCount - 1));
    const auto drained = output.query_timing();
    REQUIRE((drained && drained->renderedFrames_ == kFrameCount && drained->queuedFrames_ == 0));
    REQUIRE((output.stop().has_value() && output.captured_bytes().empty()));
    const auto stopped = output.query_timing();
    REQUIRE((stopped && stopped->renderedFrames_ == 0 && stopped->queuedFrames_ == 0));
    output.close();
    REQUIRE(has_error(output.query_timing(), ErrorCode::InvalidState));
}

TEST_CASE("audio.output.device_routing", "[audio][mock]")
{
    MockAudioOutput output{
        1, {},
         {{"speaker", "Speaker", true}, {"headset", "Headset", false}}
    };
    const auto initial = output.default_device();
    REQUIRE((initial && initial->deviceId_ == "speaker" && output.enumerate_devices().size() == 2));
    REQUIRE((output.open(DeviceSelection{}, kMonoFormat).has_value() && output.active_device_id() == "speaker"));
    output.set_devices({
        {"speaker", "Speaker", false},
        {"headset", "Headset", true }
    });
    REQUIRE(output.active_device_id() == "speaker");
    output.close();
    REQUIRE((output.open(DeviceSelection{}, kMonoFormat).has_value() && output.active_device_id() == "headset"));
    output.close();

    const DeviceSelection fixed{.mode_ = DeviceRouteMode::Fixed, .deviceId_ = "headset"};
    REQUIRE((output.open(fixed, kMonoFormat).has_value() && output.start().has_value()));
    output.set_devices({
        {"speaker", "Speaker", true}
    });
    const auto write = output.submit_pcm({kOneFrame, 1});
    REQUIRE((write.status_ == WriteStatus::DeviceUnavailable && write.acceptedFrames_ == 0 &&
             output.active_device_id() == "headset"));
    REQUIRE(has_error(output.query_timing(), ErrorCode::AudioDeviceUnavailable));
    REQUIRE((output.pause().has_value() && output.advance_frames(1) == 0));
    output.close();
    REQUIRE(has_error(output.open(fixed, kMonoFormat), ErrorCode::AudioDeviceUnavailable));
}

TEST_CASE("audio.output.null_output", "[audio][null]")
{
    auto output = make_null_audio_output();
    REQUIRE(has_error(output->start(), ErrorCode::InvalidState));
    REQUIRE(has_error(output->open({.mode_ = DeviceRouteMode::Fixed, .deviceId_ = "null"}, kMonoFormat),
                      ErrorCode::Unsupported));
    REQUIRE(has_error(output->open(DeviceSelection{}, PcmFormat{}), ErrorCode::InvalidArgument));
    REQUIRE(output->open(DeviceSelection{}, kMonoFormat).has_value());
    REQUIRE(has_error(output->open(DeviceSelection{}, kMonoFormat), ErrorCode::InvalidState));
    REQUIRE(output->start().has_value());
    const auto malformed = output->submit_pcm({kOneFrame, std::numeric_limits<std::size_t>::max()});
    REQUIRE((malformed.status_ == WriteStatus::InvalidArgument && malformed.acceptedFrames_ == 0));
    const auto valid = output->submit_pcm({kOneFrame, 1});
    REQUIRE((valid.status_ == WriteStatus::Ok && valid.acceptedFrames_ == 1));
    const auto timing = output->query_timing();
    REQUIRE((timing && timing->precise_ && timing->renderedFrames_ == 1 && timing->queuedFrames_ == 0 &&
             timing->latencyMs_ == 0));
    REQUIRE((output->set_volume(1.0F).has_value() && output->set_volume(0.0F).has_value() &&
             has_error(output->set_volume(std::numeric_limits<float>::quiet_NaN()), ErrorCode::InvalidArgument) &&
             has_error(output->set_volume(std::numeric_limits<float>::infinity()), ErrorCode::InvalidArgument)));
    REQUIRE((output->pause().has_value() && output->submit_pcm({kOneFrame, 1}).status_ == WriteStatus::InvalidState));
    REQUIRE(output->stop().has_value());
    const auto stopped = output->query_timing();
    REQUIRE((stopped && stopped->renderedFrames_ == 0));
    output->close();
    output->close();
    REQUIRE(has_error(output->query_timing(), ErrorCode::InvalidState));
}

}  // namespace
