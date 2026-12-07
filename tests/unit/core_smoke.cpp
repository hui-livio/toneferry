#include <catch2/catch_test_macros.hpp>

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Test.DomainProbe;

TEST_CASE("core.smoke", "[core][smoke]")
{
    using tone_ferry::core::domain::project_name;
    using tone_ferry::core::domain::project_version;

    CHECK(project_name() == "ToneFerry");
    CHECK(project_version() == TONE_FERRY_TEST_EXPECTED_VERSION);
}

TEST_CASE("core.modules.track_result", "[core][modules]")
{
    namespace domain     = tone_ferry::core::domain;
    constexpr auto kText = "a60fd755-149b-441e-a50c-8977e3084e30";
    const auto     track = tone_ferry::test::read_track_id(kText);
    static_assert(std::same_as<decltype(track), const domain::Result<domain::TrackId>>);
    REQUIRE(track.has_value());
    CHECK(track->value().to_string() == kText);

    const auto invalid = tone_ferry::test::read_track_id("not a UUID");
    REQUIRE_FALSE(invalid.has_value());
    CHECK(invalid.error().code_ == domain::ErrorCode::InvalidArgument);
    CHECK(invalid.error().messageKey_ == "test.invalid_track_id");
}
