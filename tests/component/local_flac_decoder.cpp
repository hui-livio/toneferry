#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#if defined(__linux__)
#include <sys/resource.h>
#endif

import std;
import ToneFerry.Core.Application;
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

/* en: Count successful AVIO reads, including rereads after seeks. Preloading the encoded fixture
   is separate from decoder I/O and only contributes to the process high-water mark.
   zh_CN: 统计 AVIO 成功读取的字节，包含定位后的重读。预载压缩样本不计入解码器读取量，
   但会影响测试进程的内存峰值。 */
class MeasuredInput final : public audio::IByteStream
{
public:
    explicit MeasuredInput(audio::IByteStream& source) : source_{source}
    {
    }

    domain::Result<audio::SeekResult> seek(audio::SeekTarget target) override
    {
        return source_.seek(target);
    }

    audio::StreamCapabilities capabilities() const noexcept override
    {
        return source_.capabilities();
    }

    domain::Result<void> cancel() override
    {
        return source_.cancel();
    }

    std::uint64_t bytesRead_{};
    bool          failReads_{};

private:
    domain::Result<audio::ReadResult> read_raw(std::span<std::byte> buffer) override
    {
        if (failReads_)
            return std::unexpected(domain::ServiceError{.code_        = domain::ErrorCode::StreamOpenFailed,
                                                        .messageKey_  = "test.read_interrupted",
                                                        .safeDetails_ = {}});
        auto result{source_.read(buffer)};
        if (result)
            bytesRead_ += result->bytes_;
        return result;
    }

    audio::IByteStream& source_;
};

TEST_CASE("RAL-DEC-01 compares native interleaved S16 against an external reference",
          "[.][offline-acceptance][ral-dec-01]")
{
    const auto required = [](const char* name) {
        const auto* value{std::getenv(name)};
        CAPTURE(name);
        REQUIRE(value);
        REQUIRE(*value != '\0');
        return std::string_view{value};
    };
    const auto number = [&](const char* name) {
        const auto    text{required(name)};
        std::uint32_t value{};
        const auto [end, error]{std::from_chars(text.data(), text.data() + text.size(), value)};
        REQUIRE(error == std::errc{});
        REQUIRE(end == text.data() + text.size());
        return value;
    };
    const auto rate{number("TONEFERRY_RAL_RATE")};
    const auto channels{number("TONEFERRY_RAL_CHANNELS")};
    REQUIRE(rate > 0);
    REQUIRE((channels == 1 || channels == 2));
    REQUIRE(std::endian::native == std::endian::little);
    const audio::PcmFormat expected{rate, channels == 1 ? audio::ChannelLayout::Mono : audio::ChannelLayout::Stereo,
                                    audio::SampleType::Signed16};
    const auto             stride{expected.bytes_per_frame()};
    const std::filesystem::path input{required("TONEFERRY_RAL_INPUT")};
    const std::filesystem::path reference{required("TONEFERRY_RAL_REFERENCE")};
    std::ifstream               source{input, std::ios::binary};
    std::ifstream               oracle{reference, std::ios::binary};
    REQUIRE(source);
    REQUIRE(oracle);
    const auto referenceBytes{std::filesystem::file_size(reference)};
    REQUIRE(referenceBytes % stride == 0);
    std::vector<std::byte> encoded(std::filesystem::file_size(input));
    REQUIRE(source.read(reinterpret_cast<char*>(encoded.data()), static_cast<std::streamsize>(encoded.size())));
    audio::test::MockByteStream stream{std::move(encoded)};
    std::ofstream               output{std::filesystem::path{required("TONEFERRY_RAL_OUTPUT")},
                                       std::ios::binary | std::ios::noreplace};
    REQUIRE(output);

    /* en: Compare borrowed bytes before returning. Continue past the first difference to retain the full
       decoded stream and count. A missing suffix differs at channel zero of the first absent frame.
       zh_CN: 在回调返回前比较借用的字节。首差后继续解码以保留完整输出和总帧数。
       尾部缺失时，首差定位到首个缺失帧的零号声道。 */
    std::vector<std::byte>     block;
    std::size_t                frames{};
    std::optional<std::size_t> firstByte;
    const auto*                metrics{std::getenv("TONEFERRY_RAL_METRICS")};
    const bool                 measure{metrics && std::string_view{metrics} == "1"};
    MeasuredInput              measured{stream};
    using Clock = std::chrono::steady_clock;
    Clock::time_point started{};
    std::int64_t      firstFrameNs{-1};
    const auto        collect{[&](audio::PcmFormat format, audio::PcmView pcm) -> audio::Status {
        if (measure && firstFrameNs < 0 && pcm.frameCount_ != 0)
            firstFrameNs = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - started).count();
        REQUIRE(format == expected);
        REQUIRE(pcm.bytes_.size() == pcm.frameCount_ * stride);
        REQUIRE(output.write(reinterpret_cast<const char*>(pcm.bytes_.data()),
                             static_cast<std::streamsize>(pcm.bytes_.size())));
        if (!firstByte)
        {
            const auto offset{frames * stride};
            block.resize(std::min(pcm.bytes_.size(), referenceBytes - offset));
            REQUIRE(oracle.read(reinterpret_cast<char*>(block.data()), static_cast<std::streamsize>(block.size())));
            const auto diff{std::ranges::mismatch(pcm.bytes_, block)};
            if (diff.in1 != pcm.bytes_.end())
                firstByte = offset + static_cast<std::size_t>(diff.in1 - pcm.bytes_.begin());
        }
        frames += pcm.frameCount_;
        return {};
    }};
    /* en: Time the decoder alone through the first non-empty PCM callback, before reference I/O.
       zh_CN: 仅测量解码调用至首个非空 PCM 回调的时间，在读取参考数据之前结束计时。 */
    audio::IByteStream& inputStream{measure ? static_cast<audio::IByteStream&>(measured) : stream};
    started = Clock::now();
    const auto decoded{decode_local_flac(inputStream, {}, collect)};
    output.close();
    REQUIRE(output);
    if (!firstByte && frames * stride < referenceBytes)
        firstByte = frames * stride;
    std::println(
        "RAL-DEC-01 rate={} channels={} frames={} reference_frames={} first_diff_frame={} first_diff_channel={}", rate,
        channels, frames, referenceBytes / stride, firstByte ? static_cast<std::int64_t>(*firstByte / stride) : -1,
        firstByte ? static_cast<int>(*firstByte % stride / 2) : -1);
    if (measure)
    {
#if defined(__linux__)
        rusage usage{};
        REQUIRE(getrusage(RUSAGE_SELF, &usage) == 0);
        std::println("RAL-DEC-02 read_bytes={} first_frame_ns={} peak_rss_kib={} reason={}", measured.bytesRead_,
                     firstFrameNs, usage.ru_maxrss, decoded ? "ok" : decoded.error().messageKey_);
#else
        FAIL("RAL-DEC-02 process peak RSS requires Linux");
#endif
    }
    INFO((decoded ? "Decoded FLAC" : decoded.error().messageKey_));
    REQUIRE(decoded);
    REQUIRE(frames > 0);
    CHECK_FALSE(firstByte);
}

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

TEST_CASE("RAL-PLAY-02 real FLAC seeks match the complete PCM suffix", "[.][offline-acceptance][ral-play-02]")
{
    const auto* root{std::getenv("TONEFERRY_RAL_DATASET")};
    REQUIRE(root);
    REQUIRE(*root);
    const auto    path{std::filesystem::path{root} / "audio/flac/filesamples-sample1.flac"};
    std::ifstream file{path, std::ios::binary};
    REQUIRE(file);
    std::vector<std::byte> encoded(std::filesystem::file_size(path));
    REQUIRE(file.read(reinterpret_cast<char*>(encoded.data()), static_cast<std::streamsize>(encoded.size())));
    audio::test::MockByteStream stream{std::move(encoded)};
    constexpr std::size_t       kFrames{5'384'326};
    constexpr audio::PcmFormat  kFormat{44'100, audio::ChannelLayout::Stereo, audio::SampleType::Signed16};
    const auto                  stride{kFormat.bytes_per_frame()};
    std::vector<std::byte>      full;
    full.reserve(kFrames * stride);
    /* en: Reopen decoding from byte zero for each request. Fractional frame targets distinguish
       rounding up from truncation, and comparing the entire suffix catches missing tail frames.
       zh_CN: 每次从字节零重新解码。用非整数帧落点区分向上取整和截断，比较完整后缀以发现尾帧丢失。 */
    for (const auto target : {0U, 60'001U, 120'007U, 10'003U})
    {
        CAPTURE(target);
        REQUIRE(stream.seek({audio::SeekOrigin::Begin, 0}));
        const auto  first{(target * 44'100ULL + 999) / 1000};
        std::size_t frame{static_cast<std::size_t>(first)};
        const auto  collect = [&](audio::PcmFormat format, audio::PcmView pcm) {
            REQUIRE(format == kFormat);
            REQUIRE(pcm.frameCount_ <= kFrames - frame);
            REQUIRE(pcm.bytes_.size() == pcm.frameCount_ * stride);
            if (target == 0)
                full.insert(full.end(), pcm.bytes_.begin(), pcm.bytes_.end());
            else
            {
                CAPTURE(frame);
                REQUIRE(std::ranges::equal(pcm.bytes_, std::span{full}.subspan(frame * stride, pcm.bytes_.size())));
            }
            frame += pcm.frameCount_;
            return audio::Status{};
        };
        const auto result{decode_local_flac(stream, {}, collect, domain::SteadyTimePoint::max(), {target, {}})};
        INFO((result ? "decoded" : result.error().messageKey_));
        REQUIRE(result);
        REQUIRE(frame == kFrames);
        std::println("RAL-PLAY-02 target_ms={} first_frame={} frames={}", target, first, frame - first);
    }
}

TEST_CASE("local FLAC seeks to the first sample at or after the requested millisecond", "[audio][ffmpeg]")
{
    std::ifstream           file{TONE_FERRY_LOCAL_MEDIA_SAMPLE, std::ios::binary};
    const std::vector<char> encoded{std::istreambuf_iterator<char>{file}, {}};
    const auto              bytes{std::as_bytes(std::span{encoded})};
    auto                    decode = [&](std::uint32_t target) {
        audio::test::MockByteStream stream{
            {bytes.begin(), bytes.end()}
        };
        std::vector<std::byte> samples;
        std::uint32_t          duration{};
        const auto             result{decode_local_flac(stream, {},
                                                        [&](audio::PcmFormat format, audio::PcmView pcm) {
                                                REQUIRE(format.sampleRate_ == 44'100);
                                                REQUIRE(format.bytes_per_frame() == 4);
                                                samples.insert(samples.end(), pcm.bytes_.begin(), pcm.bytes_.end());
                                                return audio::Status{};
                                                        },
                                                        domain::SteadyTimePoint::max(), {target, [&](auto ms) { duration = ms; }})};
        INFO((result ? "decoded" : result.error().messageKey_));
        REQUIRE(result);
        REQUIRE(duration == 1800);
        return samples;
    };
    const auto full{decode(0)};
    for (const unsigned target : {1U, 713U, 1799U, 1800U})
    {
        const auto offset{(target * 44'100U + 999U) / 1000U};
        CHECK(std::ranges::equal(decode(target), std::span{full}.subspan(offset * 4)));
    }
    const auto reject = [&](std::span<const std::byte> input, bool seekable, unsigned target) {
        audio::test::MockByteStream stream{
            {input.begin(), input.end()},
            {},
            seekable
        };
        unsigned   delivered{};
        const auto result{decode_local_flac(stream, {},
                                            [&](auto, auto) {
                                                ++delivered;
                                                return audio::Status{};
                                            },
                                            domain::SteadyTimePoint::max(), {target})};
        REQUIRE_FALSE(result);
        CHECK(delivered == 0);
        return result.error().code_;
    };
    CHECK(reject(bytes, false, 300) == domain::ErrorCode::Unsupported);
    CHECK(reject(bytes, true, 1801) == domain::ErrorCode::Unsupported);
    CHECK(reject(bytes.first(bytes.size() / 2), true, 1800) == domain::ErrorCode::DecodeFailed);
}

TEST_CASE("local FLAC ignores attached cover art without changing PCM", "[audio][ffmpeg]")
{
    const auto decode = [](const char* name, std::uint32_t targetMs, bool seekable) {
        std::ifstream file{std::filesystem::path{TONE_FERRY_FLAC_FIXTURES} / name, std::ios::binary};
        REQUIRE(file.is_open());
        const std::vector<char>     encoded{std::istreambuf_iterator<char>{file}, {}};
        const auto                  bytes{std::as_bytes(std::span{encoded})};
        audio::test::MockByteStream stream{
            {bytes.begin(), bytes.end()},
            {},
            seekable
        };
        std::vector<std::byte> samples;
        std::uint32_t          duration{};
        const auto             result{decode_local_flac(stream, {},
                                                        [&](audio::PcmFormat format, audio::PcmView pcm) {
                                                REQUIRE(format.sampleRate_ == 44'100);
                                                REQUIRE(format.bytes_per_frame() == 4);
                                                samples.insert(samples.end(), pcm.bytes_.begin(), pcm.bytes_.end());
                                                return audio::Status{};
                                                        },
                                                        domain::SteadyTimePoint::max(),
                                                        {targetMs, [&](auto ms) { duration = ms; }})};
        INFO((result ? "Decoded FLAC" : result.error().messageKey_));
        REQUIRE(result);
        CHECK(duration == (seekable ? 650 : 0));
        return samples;
    };
    const auto reference{decode("offline_local.flac", 0, true)};
    REQUIRE(reference.size() == 28'665 * 4);
    CHECK(decode("offline_local_with_cover.flac", 0, false) == reference);
    constexpr std::uint32_t kTargetMs{250};
    constexpr auto          kOffset{11'025 * 4};
    CHECK(std::ranges::equal(decode("offline_local_with_cover.flac", kTargetMs, true),
                             std::span{reference}.subspan(kOffset)));
    CHECK(decode("offline_local_with_cover.flac", 650, true).empty());
}

TEST_CASE("local FLAC preserves a short seek tail through a long downsampling filter", "[audio][ffmpeg]")
{
    std::ifstream               file{TONE_FERRY_LOCAL_MEDIA_SAMPLE, std::ios::binary};
    const std::vector<char>     encoded{std::istreambuf_iterator<char>{file}, {}};
    const auto                  bytes{std::as_bytes(std::span{encoded})};
    audio::test::MockByteStream stream{
        {bytes.begin(), bytes.end()}
    };
    const audio::PcmFormat format{
        .sampleRate_ = 1500, .layout_ = audio::ChannelLayout::Mono, .sampleType_ = audio::SampleType::Signed16};
    audio::test::MockAudioOutput output{
        8, {1, 0, 1}
    };
    REQUIRE(output.open({}, format) == format);
    REQUIRE(output.start());
    unsigned                       starts{};
    const domain::OperationContext operation{.operationId_ = domain::OperationId{domain::Uuid::random_v4()},
                                             .deadline_ =
                                                 domain::SteadyTimePoint::clock::now() + std::chrono::seconds{2},
                                             .cancellation_{},
                                             .retryBudget_{}};
    REQUIRE(submit_local_flac(stream, output, format, operation, [&] { ++starts; }, {}, {.targetMs_ = 1799}));
    CHECK(starts == 1);
    CHECK(output.captured_bytes().size() == 2 * format.bytes_per_frame());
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

TEST_CASE("RAL-AUDIO-02 compares complete 48 kHz PCM across short writes and delayed consumption",
          "[.][offline-acceptance][ral-audio-02]")
{
    const auto* input{std::getenv("TONEFERRY_RAL_INPUT")};
    REQUIRE(input);
    std::ifstream source{input, std::ios::binary};
    REQUIRE(source);
    std::vector<std::byte> encoded(std::filesystem::file_size(input));
    REQUIRE(source.read(reinterpret_cast<char*>(encoded.data()), static_cast<std::streamsize>(encoded.size())));
    audio::test::MockByteStream stream{std::move(encoded)};

    /* en: Count native frames without retaining decoded PCM. Bound both captures to the actual
       duration of A, C or E and check the rounded-up total independently of both resampler runs.
       zh_CN: 只统计原始帧数，不保留解码 PCM。两份捕获按 A、C 或 E 的实际时长分配，
       独立计算向上取整的总帧数，以检测两轮重采样都缺失滤波尾部的情况。 */
    audio::PcmFormat native{};
    std::size_t      decodedFrames{};
    const auto       decoded{decode_local_flac(stream, {}, [&](audio::PcmFormat format, audio::PcmView pcm) {
        if (!decodedFrames)
            native = format;
        REQUIRE(format == native);
        decodedFrames += pcm.frameCount_;
        return audio::Status{};
    })};
    INFO((decoded ? "Decoded FLAC" : decoded.error().messageKey_));
    REQUIRE(decoded);
    REQUIRE(decodedFrames > 0);
    REQUIRE(native.sampleType_ == audio::SampleType::Signed16);
    REQUIRE((native.sampleRate_ == 44'100 || native.sampleRate_ == 48'000));
    REQUIRE((native.layout_ == audio::ChannelLayout::Mono || native.layout_ == audio::ChannelLayout::Stereo));
    constexpr audio::PcmFormat kOutput{48'000, audio::ChannelLayout::Stereo, audio::SampleType::Signed16};
    const auto expected{(decodedFrames * kOutput.sampleRate_ + native.sampleRate_ - 1) / native.sampleRate_};
    const auto stride{kOutput.bytes_per_frame()};
    const auto submit{[&](audio::test::MockAudioOutput& output, bool limited) {
        REQUIRE(stream.seek({audio::SeekOrigin::Begin, 0}));
        REQUIRE(output.open({}, kOutput) == kOutput);
        REQUIRE(output.start());
        const domain::OperationContext operation{.operationId_ = domain::OperationId{domain::Uuid::random_v4()},
                                                 .deadline_ =
                                                     domain::SteadyTimePoint::clock::now() + std::chrono::seconds{30},
                                                 .cancellation_{},
                                                 .retryBudget_{}};
        unsigned                       starts{};
        const auto                     submitted{submit_local_flac(stream, output, kOutput, operation, [&] {
            ++starts;
            if (limited)
                REQUIRE(output.captured_bytes().size() == 2 * stride);
        })};
        INFO((submitted ? "Submitted PCM" : submitted.error().messageKey_));
        REQUIRE(submitted);
        REQUIRE(starts == 1);
        REQUIRE(output.captured_bytes().size() == expected * stride);
    }};
    audio::test::MockAudioOutput reference{expected + 1, {}};
    submit(reference, false);
    std::vector<std::size_t> limits(expected / 128 + 4, 257);
    limits[0] = 0;
    limits[1] = 2;
    limits[2] = 0;
    audio::test::MockAudioOutput shortWrites{expected + 1, std::move(limits)};
    submit(shortWrites, true);
    REQUIRE(std::ranges::equal(reference.captured_bytes(), shortWrites.captured_bytes()));

    /* en: The mock inserts no silence. Hold the last accepted frame until a separate clock advance.
       zh_CN: 输出替身不补静音。最后一帧已接收，须另推进一次时钟才消费。 */
    const auto accepted{shortWrites.captured_bytes().size() / stride};
    REQUIRE(shortWrites.advance_frames(accepted - 1) == accepted - 1);
    const auto pending{shortWrites.query_timing()};
    REQUIRE(pending);
    REQUIRE(pending->queuedFrames_ == 1);
    REQUIRE(pending->renderedFrames_ == accepted - 1);
    REQUIRE(shortWrites.advance_frames(2) == 1);
    const auto drained{shortWrites.query_timing()};
    REQUIRE(drained);
    REQUIRE(drained->queuedFrames_ == 0);
    REQUIRE(drained->renderedFrames_ == accepted);
    std::println("RAL-AUDIO-02 input_rate={} input_channels={} input_format=s16 output_rate={} output_channels=2 "
                 "output_format=s16 decoded_frames={} resampled_frames={} silence_frames=0 accepted_frames={} "
                 "queued_before_drain={} consumed_frames={}",
                 native.sampleRate_, native.layout_ == audio::ChannelLayout::Mono ? 1 : 2, kOutput.sampleRate_,
                 decodedFrames, reference.captured_bytes().size() / stride, accepted, pending->queuedFrames_,
                 drained->renderedFrames_);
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
    const auto                   submit{[&](audio::test::MockAudioOutput& output, bool limited) {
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
        if (limited)
            CHECK(firstFrames == 2);
        CHECK(firstFrames < kOutputFrames);
        INFO((result ? "Submitted PCM" : result.error().messageKey_));
        REQUIRE(result);
        CHECK(output.captured_bytes().size() == kOutputFrames * sizeof(float));
    }};
    audio::test::MockAudioOutput uninterrupted{kOutputFrames, {}};
    audio::test::MockAudioOutput shortWrites{
        kOutputFrames, {0, 2, 0, 7, 1, 0, 3}
    };
    submit(uninterrupted, false);
    submit(shortWrites, true);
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
    audio::PcmFormat      format{.sampleRate_ = 44'100, .sampleType_ = audio::SampleType::Signed16};
    constexpr std::size_t kAcceptedFrames{2};
    std::size_t           capacity{kAcceptedFrames};
    bool                  unsupportedRatio{};
    bool                  stalled{};
    SECTION("a permanently full output reaches the operation deadline")
    {
    }
    SECTION("a long playback operation exits when output stops accepting frames")
    {
        stalled = true;
    }
    SECTION("zero progress from the start never announces a first frame")
    {
        capacity = 0;
        stalled  = true;
    }
    SECTION("an extreme negotiated rate is rejected before submitting frames")
    {
        format.sampleRate_ = 1;
        unsupportedRatio   = true;
    }
    audio::test::MockAudioOutput output{capacity, {}};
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
    unsigned   starts{};
    const auto result{submit_local_flac(stream, output, format, context, [&] { ++starts; })};
    const auto elapsed{domain::SteadyTimePoint::clock::now() - started};
    CHECK(starts == (unsupportedRatio || !capacity ? 0U : 1U));
    if (stalled)
    {
        CHECK(elapsed >= std::chrono::seconds{5});
        CHECK(elapsed < std::chrono::seconds{10});
        REQUIRE_FALSE(result);
        CHECK(result.error().messageKey_ == "audio.local_output_stalled");
    }
    REQUIRE_FALSE(result);
    CHECK(result.error().code_ ==
          (unsupportedRatio ? domain::ErrorCode::Unsupported : domain::ErrorCode::DeadlineExceeded));
    CHECK(result.error().operation_ == context.operationId_);
    CHECK(output.captured_bytes().size() == (unsupportedRatio ? 0 : capacity * format.bytes_per_frame()));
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

TEST_CASE("RAL-RACE-01 queue navigation cancels decoded FLAC before the first write", "[audio][ffmpeg]")
{
    namespace app = tone_ferry::core::application;
    app::PlayerService player{[] { return domain::SteadyTimePoint::clock::now(); }};
    const auto         makeItem{[] {
        return app::PlaybackItem{
            domain::QueueItemId{domain::Uuid::random_v4()},
            domain::TrackId{domain::Uuid::random_v4()},
            1800,
            app::PlaybackSource{domain::SourceId{domain::Uuid::random_v4()}, true}
        };
    }};
    const auto         first{makeItem()};
    const auto         second{makeItem()};
    player.set_queue({
        {first,  false},
        {second, false}
    });
    REQUIRE(player.handle(app::LoadCommand{first, true}));
    const auto old{player.event_context()};
    REQUIRE(player.handle(app::BufferingStarted{old}));
    std::ifstream file{TONE_FERRY_LOCAL_MEDIA_SAMPLE, std::ios::binary};
    REQUIRE(file.is_open());
    const std::vector<char>     encoded{std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
    const auto                  bytes{std::as_bytes(std::span{encoded})};
    audio::test::MockByteStream stream{
        std::vector<std::byte>{bytes.begin(), bytes.end()}
    };
    constexpr audio::PcmFormat   kFormat{.sampleRate_ = 48000};
    audio::test::MockAudioOutput output{200000, {}};
    REQUIRE(output.open({}, kFormat));
    REQUIRE(output.start());
    const domain::OperationContext context{.operationId_ = domain::OperationId{domain::Uuid::random_v4()},
                                           .deadline_ = domain::SteadyTimePoint::clock::now() + std::chrono::seconds{2},
                                           .cancellation_ = old.cancellation_.child(),
                                           .retryBudget_{}};
    const bool                     beforeWrite{GENERATE(false, true)};
    CAPTURE(beforeWrite);
    unsigned    starts{};
    bool        switched{};
    std::size_t bytesAtSwitch{};
    /* en: Use the output gate and first accepted write to order Next without timing assumptions.
       zh_CN: 通过输出检查点和首次接收写入控制切歌顺序，避免依赖运行时长。 */
    const auto advance{[&] {
        bytesAtSwitch = output.captured_bytes().size();
        switched      = player.handle(app::NextCommand{}).has_value();
    }};
    const auto result{submit_local_flac(
        stream, output, kFormat, context,
        [&] {
            ++starts;
            if (!beforeWrite)
                advance();
        },
        [&]() -> audio::Status {
            if (beforeWrite && !switched)
                advance();
            return {};
        })};
    REQUIRE(switched);
    REQUIRE_FALSE(result);
    CHECK(result.error().code_ == domain::ErrorCode::Cancelled);
    CHECK(player.snapshot().currentItem_ == second.queueItem_);
    CHECK(starts == (beforeWrite ? 0U : 1U));
    CHECK(output.captured_bytes().empty() == beforeWrite);
    CHECK(output.captured_bytes().size() == bytesAtSwitch);
}

TEST_CASE("RAL-ERR-01 faulty FLAC reports the expected decoder and metadata outcomes", "[.][ral-err-01]")
{
    const auto* root{std::getenv("TONEFERRY_RAL_DATASET")};
    REQUIRE(root);
    const std::string name{GENERATE("03 - wrong bit depth.flac", "06 - missing streaminfo metadata block.flac",
                                    "10 - invalid vorbis comment metadata block.flac")};
    CAPTURE(name);
    const auto    path{std::filesystem::path{root} / "edge_cases/faulty" / name};
    std::ifstream source{path, std::ios::binary};
    REQUIRE(source);
    std::vector<std::byte> encoded(std::filesystem::file_size(path));
    REQUIRE(source.read(reinterpret_cast<char*>(encoded.data()), static_cast<std::streamsize>(encoded.size())));
    audio::test::MockByteStream stream{std::move(encoded)};
    constexpr audio::PcmFormat  kMono{24000, audio::ChannelLayout::Mono, audio::SampleType::Signed16};
    std::size_t                 frames{};
    const auto                  decoded{decode_local_flac(stream, {}, [&](audio::PcmFormat format, audio::PcmView pcm) {
        REQUIRE(format == kMono);
        frames += pcm.frameCount_;
        return audio::Status{};
    })};
    if (!name.starts_with("10"))
    {
        REQUIRE_FALSE(decoded);
        CHECK(decoded.error().code_ == domain::ErrorCode::DecodeFailed);
        CHECK(decoded.error().messageKey_ ==
              (name.starts_with("03") ? "audio.flac_decode_failed" : "audio.flac_open_failed"));
        CHECK(frames == 0);
        return;
    }
    /* en: A malformed comment must not become lyrics even when the entire audio stream decodes.
       zh_CN: 即使音频流完整解码，也不能将损坏的评论作为歌词返回。 */
    REQUIRE(decoded);
    CHECK(frames == 119279);
    REQUIRE(stream.seek({audio::SeekOrigin::Begin, 0}));
    const domain::OperationContext context{.operationId_ = domain::OperationId{domain::Uuid::random_v4()},
                                           .deadline_ = domain::SteadyTimePoint::clock::now() + std::chrono::seconds{2},
                                           .cancellation_{},
                                           .retryBudget_{}};
    const auto                     lyrics{tone_ferry::platform::ffmpeg::read_local_flac_lyrics(stream, context, 65536)};
    REQUIRE_FALSE(lyrics);
    CHECK(lyrics.error().code_ == domain::ErrorCode::NotFound);
    CHECK(lyrics.error().messageKey_ == "lyrics.embedded_missing");
}

TEST_CASE("RAL-ERR-02 interrupted reads and short FLAC preserve first frame and recovery", "[.][ral-err-02]")
{
    const auto* root{std::getenv("TONEFERRY_RAL_DATASET")};
    REQUIRE(root);
    REQUIRE(*root);
    const auto                   base{std::filesystem::path{root} / "audio/flac"};
    const auto                   recovery{base / "samplelib-6s.flac"};
    constexpr audio::PcmFormat   kFormat{48000, audio::ChannelLayout::Stereo, audio::SampleType::Signed16};
    audio::test::MockAudioOutput output{
        8 * 48000, {2, 0, 7}
    };
    REQUIRE(output.open({}, kFormat) == kFormat);
    const auto submit = [&](const std::filesystem::path& path, bool interrupt, std::size_t expected) {
        CAPTURE(path);
        std::ifstream file{path, std::ios::binary};
        REQUIRE(file);
        std::vector<std::byte> bytes(std::filesystem::file_size(path));
        REQUIRE(file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())));
        audio::test::MockByteStream    source{std::move(bytes)};
        MeasuredInput                  stream{source};
        const domain::OperationContext context{.operationId_ = domain::OperationId{domain::Uuid::random_v4()},
                                               .deadline_ =
                                                   domain::SteadyTimePoint::clock::now() + std::chrono::seconds{3},
                                               .cancellation_{},
                                               .retryBudget_{}};
        REQUIRE(output.start());
        unsigned starts{};
        /* en: Arm the next read failure only after real PCM reaches the output, independent of AVIO read-ahead.
           zh_CN: 仅在实际输出接收 PCM 后才让下一次读取失败，避免依赖 AVIO 的预读量。 */
        const auto result{submit_local_flac(stream, output, kFormat, context, [&] {
            ++starts;
            stream.failReads_ = interrupt;
        })};
        CHECK(starts == 1);
        const auto frames{output.captured_bytes().size() / kFormat.bytes_per_frame()};
        if (interrupt)
        {
            REQUIRE_FALSE(result);
            CHECK(result.error().code_ == domain::ErrorCode::StreamOpenFailed);
            CHECK(result.error().messageKey_ == "test.read_interrupted");
            CHECK(frames > 0);
        }
        else
        {
            REQUIRE(result);
            CHECK(frames == expected);
            CHECK(output.advance_frames(frames) == frames);
        }
        REQUIRE(output.stop());
    };
    submit(recovery, false, 306783);
    SECTION("read failure after first frame")
    {
        submit(base / "filesamples-sample1.flac", true, 0);
    }
    SECTION("a complete ten millisecond stream")
    {
        submit(std::filesystem::path{TONE_FERRY_FLAC_FIXTURES} / "ten_ms.flac", false, 480);
    }
    submit(recovery, false, 306783);
    output.close();
}
