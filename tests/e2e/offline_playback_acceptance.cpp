#include <catch2/catch_test_macros.hpp>

#include <string_view>

#if defined(TONE_FERRY_LOCAL_PROVIDER_SOURCE)
import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;
import ToneFerry.Platform.Arch.LocalFileHost;
import ToneFerry.Platform.QuickJS;
import ToneFerry.Test.OfficialPluginFixture;
#endif

namespace
{

/* en: Unwired scenarios must fail the strict gate, never skip.
 * zh_CN: 未接入的场景必须使严格门禁失败，不得跳过。
 */
void pending(std::string_view missingIntegration)
{
    FAIL(missingIntegration);
}

void check_revoked_reference()
{
#if defined(TONE_FERRY_LOCAL_PROVIDER_SOURCE)
    namespace domain   = tone_ferry::core::domain;
    namespace fixture  = tone_ferry::test::official_plugin;
    namespace platform = tone_ferry::platform;
    const auto* installBin{std::getenv("TONEFERRY_TEST_INSTALL_BIN")};
    REQUIRE(installBin);
    const std::filesystem::path bin{installBin};
    REQUIRE(bin.is_absolute());
    std::ifstream source{TONE_FERRY_LOCAL_PROVIDER_SOURCE, std::ios::binary};
    REQUIRE(source.is_open());
    const std::string         code{std::istreambuf_iterator<char>{source}, {}};
    const fixture::FixtureKey key{1};
    fixture::Files            payload{
        {"index.js", code}
    };
    const auto                     archive{fixture::archive_bytes(fixture::sign_files(key, std::move(payload)))};
    const domain::OperationContext context{
        .operationId_        = domain::OperationId{domain::Uuid::random_v4()},
        .playbackSessionId_  = domain::PlaybackSessionId{domain::Uuid::random_v4()},
        .playbackGeneration_ = 1,
        .deadline_           = domain::SteadyTimePoint::clock::now() + std::chrono::seconds{10},
        .cancellation_       = {},
        .retryBudget_        = {},
        .provider_           = domain::ProviderId{std::string{fixture::plugin::kOfficialLocalPluginId}}};
    const auto provider{platform::quickjs::LocalProviderSession::start(bin / "toneferry_quickjs_startup_worker",
                                                                       archive, key.publicKey_, context)};
    REQUIRE(provider);
    const auto host{platform::arch::make_local_file_host()};
    const auto grant{host->authorize({TONE_FERRY_LOCAL_MEDIA_SAMPLE, "Selected FLAC"}, context)};
    REQUIRE(grant);
    const auto imported{(*provider)->import_local(*host, grant->assetRef_, context)};
    REQUIRE(imported);
    REQUIRE(imported->asset_ == grant->asset_);
    const auto ref{(*provider)->resolve_playback(*host, grant->assetRef_, context)};
    REQUIRE(ref);
    {
        const auto stream{host->open_stream(*ref, context)};
        REQUIRE(stream);
        std::array<std::byte, 4> header{};
        const auto               read{(*stream)->read(header)};
        REQUIRE(read);
        REQUIRE(read->bytes_ == header.size());
        REQUIRE(std::memcmp(header.data(), "fLaC", header.size()) == 0);
    }
    /* en: Keep the file, provider and operation unchanged: revocation alone must deny the next open.
     * zh_CN: 文件、音源和操作保持不变；再次开流被拒绝的唯一变量应为授权撤销。
     */
    REQUIRE(host->revoke_asset(grant->asset_, context));
    const auto stale{host->open_stream(*ref, context)};
    REQUIRE_FALSE(stale);
    CHECK(stale.error().code_ == domain::ErrorCode::NotFound);
    CHECK(stale.error().messageKey_ == "local_media.reference_not_found");
    const auto fresh{host->reissue_asset_ref(grant->asset_, context)};
    REQUIRE_FALSE(fresh);
    CHECK(fresh.error().code_ == domain::ErrorCode::Forbidden);
    REQUIRE((*provider)->shutdown(context));
#else
    FAIL("LOCAL-01 revocation requires a full desktop install including the QuickJS worker");
#endif
}

#if defined(TONE_FERRY_LOCAL_PROVIDER_SOURCE)
TEST_CASE("LOCAL-01 revoked playback reference", "[.][offline-acceptance]")
{
    check_revoked_reference();
}
#endif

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
        check_revoked_reference();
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

} /* namespace */
