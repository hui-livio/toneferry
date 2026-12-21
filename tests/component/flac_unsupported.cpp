#include <catch2/catch_test_macros.hpp>

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.FFmpeg.LocalFlacDecoder;
import ToneFerry.Test.MockByteStream;

namespace
{
namespace audio  = tone_ferry::core::audio;
namespace domain = tone_ferry::core::domain;
using tone_ferry::platform::ffmpeg::decode_local_flac;

TEST_CASE("RAL-DEC-03 rejects unsupported PCM before delivery and recovers in the same process",
          "[.][offline-acceptance][ral-dec-03]")
{
    const auto load = [](const char* name) {
        CAPTURE(name);
        const auto* path{std::getenv(name)};
        REQUIRE(path);
        REQUIRE(*path != '\0');
        std::ifstream source{path, std::ios::binary};
        REQUIRE(source);
        std::vector<std::byte> encoded(std::filesystem::file_size(path));
        REQUIRE_FALSE(encoded.empty());
        REQUIRE(source.read(reinterpret_cast<char*>(encoded.data()), static_cast<std::streamsize>(encoded.size())));
        return audio::test::MockByteStream{std::move(encoded)};
    };

    auto        input{load("TONEFERRY_RAL_INPUT")};
    std::size_t rejectedFrames{};
    const auto  rejected{decode_local_flac(input, {}, [&](audio::PcmFormat, audio::PcmView pcm) -> audio::Status {
        rejectedFrames += pcm.frameCount_;
        return {};
    })};
    REQUIRE_FALSE(rejected);
    REQUIRE(rejected.error().code_ == domain::ErrorCode::Unsupported);
    REQUIRE(rejected.error().messageKey_ == "audio.flac_pcm_format_unsupported");
    REQUIRE(rejectedFrames == 0);

    /* en: The pinned samplelib-6s FLAC has 281856 stereo frames. Count through EOF so a
       partial recovery cannot pass just because the first block arrived.
       zh_CN: 固定的 samplelib-6s FLAC 含 281856 帧立体声。计数至曲尾，避免仅恢复首块就通过。 */
    constexpr std::size_t  kRecoveryFrames{281'856};
    const audio::PcmFormat expected{44'100, audio::ChannelLayout::Stereo, audio::SampleType::Signed16};
    auto                   recovery{load("TONEFERRY_RAL_RECOVERY")};
    std::size_t            frames{};
    const auto             decoded{
        decode_local_flac(recovery, {}, [&](audio::PcmFormat format, audio::PcmView pcm) -> audio::Status {
            REQUIRE(format == expected);
            REQUIRE(pcm.bytes_.size() == pcm.frameCount_ * expected.bytes_per_frame());
            frames += pcm.frameCount_;
            return {};
        })};
    INFO((decoded ? "Decoded recovery FLAC" : decoded.error().messageKey_));
    REQUIRE(decoded);
    REQUIRE(frames == kRecoveryFrames);
    std::println("RAL-DEC-03 code=Unsupported reason={} frames={} recovery_frames={}", rejected.error().messageKey_,
                 rejectedFrames, frames);
}
} /* namespace */
