#include "toneferry/core/domain/build_info.hpp"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("core.smoke", "[core][smoke]") {
    using toneferry::core::domain::project_name;
    using toneferry::core::domain::project_version;

    CHECK(project_name() == "ToneFerry");
    CHECK(project_version() == TONEFERRY_TEST_EXPECTED_VERSION);
}
