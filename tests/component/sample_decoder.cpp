#include "toneferry/core/audio/sample_decoder.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <fstream>
#include <iterator>
#include <span>
#include <vector>

namespace {

using toneferry::core::audio::decodeBundledSample;
using toneferry::core::domain::ErrorCode;

TEST_CASE("sample.decode_bundled_flac", "[component][sample]") {
    std::ifstream file(TONEFERRY_SAMPLE_ASSET, std::ios::binary);
    REQUIRE(file.is_open());
    const std::vector<char> encoded{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    const auto              input = std::as_bytes(std::span(encoded));
    REQUIRE(input.size() > 4);

    SECTION("The bundled asset yields complete, non-silent PCM") {
        const auto result = decodeBundledSample(input);
        INFO((result ? "Decoded sample" : result.error().messageKey));
        REQUIRE(result.has_value());
        CHECK(result->frameCount() == 79'380);
        CHECK(result->pcm.size() == 79'380 * 4);
        CHECK(std::ranges::any_of(result->pcm, [](std::byte value) { return value != std::byte{}; }));
    }
    SECTION("The FLAC marker alone does not provide a decodable stream") {
        const auto result = decodeBundledSample(input.first(5));
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().code == ErrorCode::DecodeFailed);
    }
    SECTION("The decoder rejects an incomplete FLAC instead of playing a partial sample") {
        const auto result = decodeBundledSample(input.first(input.size() / 2));
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().code == ErrorCode::DecodeFailed);
    }
}

TEST_CASE("sample.reject_other_input", "[component][sample]") {
    const auto empty = decodeBundledSample({});
    REQUIRE_FALSE(empty.has_value());
    CHECK(empty.error().code == ErrorCode::DecodeFailed);

    constexpr std::array otherFormat = {std::byte{'R'}, std::byte{'I'}, std::byte{'F'}, std::byte{'F'}, std::byte{0}};
    const auto           result      = decodeBundledSample(otherFormat);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().code == ErrorCode::DecodeFailed);
}

}  // namespace
