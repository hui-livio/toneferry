#include <catch2/catch_test_macros.hpp>

#include <string_view>

namespace
{

// 只要执行到占位场景，就明确失败；普通开发构建在 CTest 层禁用纯占位用例。
// Always fail when a placeholder is reached; CTest disables placeholder-only cases in development.
void pending(std::string_view missingIntegration)
{
    FAIL(missingIntegration);
}

TEST_CASE("FIRST-01", "[.][offline-acceptance][offline][first-launch]")
{
    SECTION("A clean offline profile with no account can play the bundled sample")
    {
        pending("Requires a fresh installed profile, offline controls, and a signed bundled sample/provider");
    }
    SECTION("The same offline profile can pick and play a local file")
    {
        pending("Requires the file picker, local provider, and real playback pipeline");
    }
    SECTION("A disabled provider shows an enable prompt and can play only after being re-enabled")
    {
        pending("Requires observing disable, the home-page prompt, and re-enabled playback in the offline installed "
                "desktop");
    }
}

TEST_CASE("LOCAL-01", "[.][offline-acceptance][offline][local-media]")
{
    SECTION("The owning provider plays the selected file through a host-controlled stream")
    {
        pending("Requires LocalMediaHost authorization, the actual byte stream, and decoder integration");
    }
    SECTION("Another provider cannot use the same granted reference")
    {
        pending("Requires a second isolated provider fixture and host denial observation");
    }
    SECTION("A revoked reference does not open a stream")
    {
        pending("Requires grant revocation and a stale-reference assertion at the host boundary");
    }
    SECTION("A different file at the same path is rejected until explicitly reselected")
    {
        pending("Requires a managed temporary file fixture, identity recheck, and a new grant after reselection");
    }
    SECTION("A missing file produces a recoverable message and playback resumes after reselection")
    {
        pending("Requires a missing-file fixture, user-visible error observation, and a fresh local grant");
    }
}

}  // namespace
