#include <catch2/catch_test_macros.hpp>

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Audio.SampleDecoder;
import ToneFerry.Core.Domain;

namespace
{

using tone_ferry::core::audio::decode_bundled_sample;
using tone_ferry::core::domain::ErrorCode;

TEST_CASE("sample.decode_bundled_flac", "[component][sample]")
{
    std::ifstream file(TONE_FERRY_SAMPLE_ASSET, std::ios::binary);
    REQUIRE(file.is_open());
    const std::vector<char> encoded{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    const auto              input = std::as_bytes(std::span(encoded));
    REQUIRE(input.size() > 4);

    SECTION("The bundled asset yields complete, non-silent PCM")
    {
        const auto result = decode_bundled_sample(input);
        INFO((result ? "Decoded sample" : result.error().messageKey_));
        REQUIRE(result.has_value());
        CHECK(result->frame_count() == 79'380);
        CHECK(result->pcm_.size() == 79'380 * 4);
        CHECK(std::ranges::any_of(result->pcm_, [](std::byte value) { return value != std::byte{}; }));
    }
    SECTION("The FLAC marker alone does not provide a decodable stream")
    {
        const auto result = decode_bundled_sample(input.first(5));
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().code_ == ErrorCode::DecodeFailed);
    }
    SECTION("The decoder rejects an incomplete FLAC instead of playing a partial sample")
    {
        const auto result = decode_bundled_sample(input.first(input.size() / 2));
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().code_ == ErrorCode::DecodeFailed);
    }
}

TEST_CASE("sample.reject_other_input", "[component][sample]")
{
    const auto empty = decode_bundled_sample({});
    REQUIRE_FALSE(empty.has_value());
    CHECK(empty.error().code_ == ErrorCode::DecodeFailed);

    constexpr std::array kOtherFormat = {std::byte{'R'}, std::byte{'I'}, std::byte{'F'}, std::byte{'F'}, std::byte{0}};
    const auto           result       = decode_bundled_sample(kOtherFormat);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().code_ == ErrorCode::DecodeFailed);
}

}  // namespace
