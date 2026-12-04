#include <catch2/catch_test_macros.hpp>

import std;
import toneferry.core.domain;
import toneferry.test.domain_probe;

TEST_CASE("core.smoke", "[core][smoke]") {
    using toneferry::core::domain::project_name;
    using toneferry::core::domain::project_version;

    CHECK(project_name() == "ToneFerry");
    CHECK(project_version() == TONEFERRY_TEST_EXPECTED_VERSION);
}

TEST_CASE("core.modules.track_result", "[core][modules]") {
    namespace domain                                               = toneferry::core::domain;
    constexpr auto                                           text  = "a60fd755-149b-441e-a50c-8977e3084e30";
    const std::same_as<domain::Result<domain::TrackId>> auto track = toneferry::test::readTrackId(text);
    REQUIRE(track.has_value());
    CHECK(track->value().toString() == text);

    const auto invalid = toneferry::test::readTrackId("not a UUID");
    REQUIRE_FALSE(invalid.has_value());
    CHECK(invalid.error().code == domain::ErrorCode::InvalidArgument);
    CHECK(invalid.error().messageKey == "test.invalid_track_id");
}
