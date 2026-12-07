#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.FFmpeg.LocalFlacDecoder;
import ToneFerry.Test.MockAudioOutput;
import ToneFerry.Test.MockByteStream;

namespace
{

namespace audio  = tone_ferry::core::audio;
namespace domain = tone_ferry::core::domain;
using tone_ferry::platform::ffmpeg::decode_local_flac;
using tone_ferry::platform::ffmpeg::submit_local_flac;

TEST_CASE("local FLAC distinguishes short reads, EOF and stream errors", "[audio][ffmpeg]")
{
    std::ifstream file{TONE_FERRY_LOCAL_MEDIA_SAMPLE, std::ios::binary};
    REQUIRE(file.is_open());
    const std::vector<char> encoded{std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
    const auto              bytes{std::as_bytes(std::span{encoded})};
    REQUIRE(bytes.size() > 4096);

    std::size_t                     frames{};
    const auto                      collect{[&](audio::PcmFormat, audio::PcmView pcm) -> audio::Status {
        frames += pcm.frameCount_;
        return {};
    }};
    const domain::CancellationToken cancellation;

    SECTION("positive short reads decode the full file")
    {
        audio::test::MockByteStream stream{
            {bytes.begin(), bytes.end()},
            {1, 2, 1, 32, 64}
        };
        const auto result{decode_local_flac(stream, cancellation, collect)};
        INFO((result ? "Decoded FLAC" : result.error().messageKey_));
        REQUIRE(result);
        CHECK(frames == 79'380);
    }
    SECTION("would block is reported distinctly from end of stream")
    {
        audio::test::MockByteStream stream{
            {bytes.begin(), bytes.end()},
            {0}
        };
        const auto result{decode_local_flac(stream, cancellation, collect)};
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ == domain::ErrorCode::Busy);
        CHECK(frames == 0);
    }
    SECTION("truncation cannot complete playback")
    {
        const auto                  truncated{bytes.first(bytes.size() / 2)};
        audio::test::MockByteStream stream{
            {truncated.begin(), truncated.end()}
        };
        const auto result{decode_local_flac(stream, cancellation, collect)};
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ == domain::ErrorCode::DecodeFailed);
        CHECK(frames < 79'380);
    }
    SECTION("a cancelled stream preserves the adapter error")
    {
        audio::test::MockByteStream stream{
            std::vector<std::byte>{bytes.begin(), bytes.end()}
        };
        REQUIRE(stream.cancel());
        const auto result{decode_local_flac(stream, cancellation, collect)};
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ == domain::ErrorCode::Cancelled);
        CHECK(result.error().messageKey_ == "stream.cancelled");
        CHECK(frames == 0);
    }
}

TEST_CASE("local FLAC stops delivering PCM at cancellation or a sink error", "[audio][ffmpeg]")
{
    std::ifstream file{TONE_FERRY_LOCAL_MEDIA_SAMPLE, std::ios::binary};
    REQUIRE(file.is_open());
    const std::vector<char>     encoded{std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
    const auto                  bytes{std::as_bytes(std::span{encoded})};
    audio::test::MockByteStream stream{
        {bytes.begin(), bytes.end()}
    };
    const domain::CancellationToken cancellation;
    unsigned                        blocks{};
    const auto                      sinkError{
        domain::ServiceError{.code_        = domain::ErrorCode::AudioDeviceUnavailable,
                             .messageKey_  = "audio.test_sink_unavailable",
                             .safeDetails_ = {}}
    };
    bool reject{};
    SECTION("cancellation ends the decode after the current block")
    {
    }
    SECTION("the consumer error ends the decode and reaches the caller")
    {
        reject = true;
    }
    const auto result{decode_local_flac(stream, cancellation, [&](audio::PcmFormat, audio::PcmView) -> audio::Status {
        ++blocks;
        if (reject)
        {
            return std::unexpected(sinkError);
        }
        cancellation.cancel();
        return {};
    })};
    REQUIRE_FALSE(result);
    if (reject)
    {
        CHECK(result.error().code_ == sinkError.code_);
        CHECK(result.error().messageKey_ == sinkError.messageKey_);
    }
    else
    {
        CHECK(result.error().code_ == domain::ErrorCode::Cancelled);
    }
    CHECK(blocks == 1);
}

TEST_CASE("local FLAC limits parser read-ahead on damaged input", "[audio][ffmpeg]")
{
    std::ifstream file{TONE_FERRY_LOCAL_MEDIA_SAMPLE, std::ios::binary};
    REQUIRE(file.is_open());
    constexpr std::size_t  kStreamInfoEnd{42};
    constexpr std::size_t  kDamagedSize{33 * 1024 * 1024};
    std::vector<std::byte> encoded(kDamagedSize);
    REQUIRE(file.read(reinterpret_cast<char*>(encoded.data()), kStreamInfoEnd));
    REQUIRE(encoded[4] == std::byte{0});
    encoded[4] = std::byte{0x80}; /* Mark STREAMINFO as the last metadata block. */
    audio::test::MockByteStream stream{std::move(encoded)};
    const auto result{decode_local_flac(stream, {}, [](audio::PcmFormat, audio::PcmView) { return audio::Status{}; })};
    REQUIRE_FALSE(result);
    CHECK(result.error().code_ == domain::ErrorCode::DecodeFailed);
    CHECK(result.error().messageKey_ == "audio.flac_read_budget_exceeded");
}

TEST_CASE("local FLAC submits the complete resampled PCM through short writes", "[audio][ffmpeg]")
{
    std::ifstream file{TONE_FERRY_LOCAL_MEDIA_SAMPLE, std::ios::binary};
    REQUIRE(file.is_open());
    const std::vector<char>    encoded{std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
    const auto                 bytes{std::as_bytes(std::span{encoded})};
    constexpr std::size_t      kOutputFrames{86'400};
    constexpr audio::PcmFormat kFormat{
        .sampleRate_ = 48'000, .layout_ = audio::ChannelLayout::Mono, .sampleType_ = audio::SampleType::Float32};
    const auto                   submit{[&](audio::test::MockAudioOutput& output) {
        audio::test::MockByteStream stream{
            std::vector<std::byte>{bytes.begin(), bytes.end()}
        };
        const domain::OperationContext context{.operationId_ = domain::OperationId{domain::Uuid::random_v4()},
                                               .deadline_ =
                                                   domain::SteadyTimePoint::clock::now() + std::chrono::seconds{2},
                                               .cancellation_{},
                                               .retryBudget_{}};
        REQUIRE(output.open({}, kFormat) == kFormat);
        REQUIRE(output.start());
        unsigned    firstPcm{};
        std::size_t firstFrames{};
        const auto  result{submit_local_flac(stream, output, kFormat, context, [&] {
            ++firstPcm;
            firstFrames = output.captured_bytes().size() / kFormat.bytes_per_frame();
        })};
        CHECK(firstPcm == 1);
        CHECK(firstFrames > 0);
        CHECK(firstFrames < kOutputFrames);
        INFO((result ? "Submitted PCM" : result.error().messageKey_));
        REQUIRE(result);
        CHECK(output.captured_bytes().size() == kOutputFrames * sizeof(float));
    }};
    audio::test::MockAudioOutput uninterrupted{kOutputFrames, {}};
    audio::test::MockAudioOutput shortWrites{
        kOutputFrames, {0, 2, 0, 7, 1, 0, 3}
    };
    submit(uninterrupted);
    submit(shortWrites);
    REQUIRE_FALSE(uninterrupted.captured_bytes().empty());
    CHECK(std::ranges::any_of(uninterrupted.captured_bytes(), [](std::byte value) { return value != std::byte{}; }));
    CHECK(std::ranges::equal(uninterrupted.captured_bytes(), shortWrites.captured_bytes()));
}

TEST_CASE("local FLAC rejects a stalled output or an extreme rate ratio", "[audio][ffmpeg]")
{
    std::ifstream file{TONE_FERRY_LOCAL_MEDIA_SAMPLE, std::ios::binary};
    REQUIRE(file.is_open());
    const std::vector<char>     encoded{std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
    const auto                  bytes{std::as_bytes(std::span{encoded})};
    audio::test::MockByteStream stream{
        std::vector<std::byte>{bytes.begin(), bytes.end()}
    };
    audio::PcmFormat             format{.sampleRate_ = 44'100, .sampleType_ = audio::SampleType::Signed16};
    constexpr std::size_t        kAcceptedFrames{2};
    audio::test::MockAudioOutput output{kAcceptedFrames, {}};
    bool                         unsupportedRatio{};
    bool                         stalled{};
    SECTION("a permanently full output reaches the operation deadline")
    {
    }
    SECTION("a long playback operation exits when output stops accepting frames")
    {
        stalled = true;
    }
    SECTION("an extreme negotiated rate is rejected before submitting frames")
    {
        format.sampleRate_ = 1;
        unsupportedRatio   = true;
    }
    REQUIRE(output.open({}, format) == format);
    REQUIRE(output.start());
    const domain::OperationContext context{
        .operationId_ = domain::OperationId{domain::Uuid::random_v4()},
        .deadline_    = domain::SteadyTimePoint::clock::now() +
                        (stalled ? std::chrono::milliseconds{30'000} : std::chrono::milliseconds{250}),
        .cancellation_{},
        .retryBudget_{},
    };
    const auto started{domain::SteadyTimePoint::clock::now()};
    const auto result{submit_local_flac(stream, output, format, context)};
    if (stalled)
    {
        CHECK(domain::SteadyTimePoint::clock::now() - started < std::chrono::seconds{10});
        REQUIRE_FALSE(result);
        CHECK(result.error().messageKey_ == "audio.local_output_stalled");
    }
    REQUIRE_FALSE(result);
    CHECK(result.error().code_ ==
          (unsupportedRatio ? domain::ErrorCode::Unsupported : domain::ErrorCode::DeadlineExceeded));
    CHECK(result.error().operation_ == context.operationId_);
    CHECK(output.captured_bytes().size() == (unsupportedRatio ? 0 : kAcceptedFrames * format.bytes_per_frame()));
}

TEST_CASE("local FLAC rechecks operation after waiting for output control", "[audio][ffmpeg]")
{
    std::ifstream file{TONE_FERRY_LOCAL_MEDIA_SAMPLE, std::ios::binary};
    REQUIRE(file.is_open());
    const std::vector<char>     encoded{std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
    const auto                  bytes{std::as_bytes(std::span{encoded})};
    audio::test::MockByteStream stream{
        std::vector<std::byte>{bytes.begin(), bytes.end()}
    };
    constexpr audio::PcmFormat   kFormat{.sampleRate_ = 48000};
    audio::test::MockAudioOutput output{200'000, {}};
    REQUIRE(output.open({}, kFormat));
    REQUIRE(output.start());
    const auto                     expires{GENERATE(false, true)};
    const domain::OperationContext context{.operationId_ = domain::OperationId{domain::Uuid::random_v4()},
                                           .deadline_ =
                                               domain::SteadyTimePoint::clock::now() + std::chrono::milliseconds{500},
                                           .cancellation_{},
                                           .retryBudget_{}};
    const auto result{submit_local_flac(stream, output, kFormat, context, {}, [&]() -> audio::Status {
        if (expires)
        {
            std::this_thread::sleep_until(context.deadline_);
        }
        else
        {
            context.cancellation_.cancel();
        }
        return {};
    })};
    REQUIRE_FALSE(result);
    CHECK(result.error().code_ == (expires ? domain::ErrorCode::DeadlineExceeded : domain::ErrorCode::Cancelled));
    CHECK(output.captured_bytes().empty());
}

} /* namespace */
