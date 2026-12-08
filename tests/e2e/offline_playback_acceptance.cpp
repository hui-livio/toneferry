#include <catch2/catch_test_macros.hpp>

#include <string_view>

#if defined(TONE_FERRY_LOCAL_PROVIDER_SOURCE)
#include <QCoreApplication>
#include <QProcess>
#include <QTemporaryDir>
#include <QtMultimedia/private/qplatformmediaintegration_p.h>

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;
import ToneFerry.Platform.Arch.LocalFileHost;
import ToneFerry.Platform.Arch.QtAudioOutput;
import ToneFerry.Platform.FFmpeg.LocalFlacDecoder;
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

enum class ReferenceCheck
{
    Playback,
    Revocation,
    ProviderIsolation,
    FileReplacement
};

#if defined(TONE_FERRY_LOCAL_PROVIDER_SOURCE)
namespace audio    = tone_ferry::core::audio;
namespace domain   = tone_ferry::core::domain;
namespace platform = tone_ferry::platform;
namespace plugin   = tone_ferry::core::plugin;

void check_flac_header(plugin::LocalMediaHost& host, const plugin::PlaybackRef& ref,
                       const domain::OperationContext& context)
{
    const auto stream{host.open_stream(ref, context)};
    REQUIRE(stream);
    std::array<std::byte, 4> header{};
    const auto               read{(*stream)->read(header)};
    REQUIRE(read);
    REQUIRE(read->bytes_ == header.size());
    REQUIRE(std::memcmp(header.data(), "fLaC", header.size()) == 0);
}

void check_output_consumption(plugin::LocalMediaHost& host, const plugin::PlaybackRef& ref,
                              const domain::OperationContext& context)
{
    const auto* socket{std::getenv("TONEFERRY_TEST_PIPEWIRE_SOCKET")};
    if (!socket)
    {
        FAIL("Set TONEFERRY_TEST_PIPEWIRE_SOCKET to the PipeWire socket for the intended output.");
    }
    const std::filesystem::path path{socket};
    REQUIRE(path.is_absolute());
    REQUIRE(std::filesystem::is_socket(path));

    int                    argc{1};
    char                   name[]{"local-acceptance"};
    char*                  argv[]{name, nullptr};
    const QCoreApplication app{argc, argv};
    const auto             output{platform::arch::make_qt_audio_output()};
    const auto             format{output->open({}, {.sampleRate_ = 48000})};
    INFO((format ? "Qt output opened" : format.error().messageKey_));
    REQUIRE(format);
    REQUIRE(QPlatformMediaIntegration::audioBackendName() == QLatin1StringView{"PipeWire"});
    const auto stream{host.open_stream(ref, context)};
    REQUIRE(stream);
    REQUIRE(output->start());
    const auto submitted{platform::ffmpeg::submit_local_flac(**stream, *output, *format, context)};
    INFO((submitted ? "FLAC submitted" : submitted.error().messageKey_));
    REQUIRE(submitted);

    const auto expected{audio::complete_pcm_frames(1800, format->sampleRate_)};
    CAPTURE(expected, format->sampleRate_);
    REQUIRE(expected > 0);
    const auto media{output->query_timing()};
    REQUIRE(media);
    REQUIRE(media->renderedFrames_ + media->queuedFrames_ == expected);

    /* en: Pad the tail before reset so the audible probe does not cut off the last note.
     * Qt callback consumption still does not prove hardware drain.
     * zh_CN: 重置前追加静音，避免听感验收截掉最后一个音符；Qt 回调消费仍不证明硬件排空。
     */
    const std::array<std::byte, 8192> silence{};
    const auto                        stride{format->bytes_per_frame()};
    REQUIRE(stride > 0);
    std::size_t remaining{format->sampleRate_};
    for (;;)
    {
        INFO("Qt did not consume the complete FLAC and silent tail before the deadline.");
        REQUIRE(context.check_active(domain::SteadyTimePoint::clock::now()));
        if (remaining != 0)
        {
            const auto chunk{std::min(remaining, silence.size() / stride)};
            const auto written{output->submit_pcm({std::span{silence}.first(chunk * stride), chunk})};
            REQUIRE((written.status_ == audio::WriteStatus::Ok || written.status_ == audio::WriteStatus::WouldBlock));
            REQUIRE(written.acceptedFrames_ <= chunk);
            remaining -= written.acceptedFrames_;
        }
        const auto timing{output->query_timing()};
        REQUIRE(timing);
        if (remaining == 0 && timing->queuedFrames_ == 0)
        {
            REQUIRE(timing->renderedFrames_ == expected + format->sampleRate_);
            break;
        }
        QCoreApplication::processEvents();
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
    }
    REQUIRE(output->stop());
}

/* en: A test-only second provider. Its host binding fixes the caller identity; it never gets a path or a stream.
 * zh_CN: 仅用于测试的第二个音源。宿主绑定固定其调用身份，不向它提供路径或媒体流。
 */
struct LocalProviderFixture
{
    plugin::LocalMediaHost&        host_;
    const domain::OperationContext context_;

    auto import_local(const plugin::AssetRef& asset) const
    {
        return host_.describe(asset, context_);
    }

    auto resolve_playback(const plugin::AssetRef& asset) const
    {
        return host_.create_playback_ref(asset, context_);
    }
};

void check_provider_isolation(plugin::LocalMediaHost& host, const plugin::AssetRef& asset,
                              const plugin::PlaybackRef& playback, const domain::OperationContext& owner)
{
    /* en: Change only the caller. A different operation, session or generation would reject even the owner's reference.
     * zh_CN: 只改变调用者；若改变操作、会话或代次，即使原音源也会被拒绝。
     */
    auto scope{owner};
    scope.provider_ = domain::ProviderId{"fixture.other-local"};
    const LocalProviderFixture other{host, std::move(scope)};
    const auto ownGrant{host.authorize({TONE_FERRY_LOCAL_MEDIA_SAMPLE, "Selected FLAC"}, other.context_)};
    REQUIRE(ownGrant);
    const auto imported{other.import_local(ownGrant->assetRef_)};
    REQUIRE(imported);
    CHECK(imported->asset_ == ownGrant->asset_);
    const auto ownRef{other.resolve_playback(ownGrant->assetRef_)};
    REQUIRE(ownRef);
    check_flac_header(host, *ownRef, other.context_);

    const auto checkForbidden = [&](const auto& result) {
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ == domain::ErrorCode::Forbidden);
        CHECK(result.error().messageKey_ == "local_media.reference_forbidden");
        CHECK(result.error().provider_ == other.context_.provider_);
    };
    checkForbidden(other.import_local(asset));
    checkForbidden(other.resolve_playback(asset));
    checkForbidden(host.open_stream(playback, other.context_));
    check_flac_header(host, playback, owner);
}
void check_file_replacement(plugin::LocalMediaHost& host, platform::quickjs::LocalProviderSession& provider,
                            const plugin::LocalMediaGrant& original, const plugin::PlaybackRef& playback,
                            const std::filesystem::path& path, const domain::OperationContext& context)
{
    check_flac_header(host, playback, context);
    /* en: Keep the original inode alive and replace only its directory entry, so this is not a missing-file test.
     * zh_CN: 保留原 inode，仅替换原路径的目录项；此处验证的是同路径替换，而非文件丢失。
     */
    const std::filesystem::path replacement{TONE_FERRY_LOCAL_REPLACEMENT_SAMPLE};
    const auto                  incoming{path.parent_path() / "incoming.flac"};
    REQUIRE(std::filesystem::copy_file(replacement, incoming));
    std::filesystem::rename(path, path.parent_path() / "original.flac");
    std::filesystem::rename(incoming, path);

    auto reselection{context};
    reselection.operationId_        = domain::OperationId{domain::Uuid::random_v4()};
    reselection.playbackGeneration_ = 2;
    const auto check_changed        = [](const auto& result) {
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ == domain::ErrorCode::IntegrityFailure);
        CHECK(result.error().messageKey_ == "local_media.file_identity_changed");
    };
    check_changed(host.open_stream(playback, context));
    check_changed(host.reissue_asset_ref(original.asset_, reselection));

    const auto grant{host.authorize({path, "Selected replacement"}, reselection)};
    REQUIRE(grant);
    CHECK(grant->asset_ != original.asset_);
    const auto imported{provider.import_local(host, grant->assetRef_, reselection)};
    REQUIRE(imported);
    CHECK(imported->asset_ == grant->asset_);
    const auto ref{provider.resolve_playback(host, grant->assetRef_, reselection)};
    REQUIRE(ref);
    const auto stream{host.open_stream(*ref, reselection)};
    REQUIRE(stream);

    std::ifstream fixture{replacement, std::ios::binary};
    REQUIRE(fixture.is_open());
    const std::string bytes{std::istreambuf_iterator<char>{fixture}, {}};
    REQUIRE_FALSE(bytes.empty());
    REQUIRE((*stream)->capabilities().size_ == bytes.size());
    std::vector<std::byte> received(bytes.size());
    auto                   unread{std::span{received}};
    while (!unread.empty())
    {
        const auto read{(*stream)->read(unread)};
        REQUIRE(read);
        REQUIRE(read->is_valid_for(unread.size()));
        REQUIRE(read->status_ == audio::ReadStatus::Progress);
        unread = unread.subspan(read->bytes_);
    }
    CHECK(std::ranges::equal(received, std::as_bytes(std::span{bytes})));
    check_changed(host.open_stream(playback, context));
}

#endif

void check_installed_reference(ReferenceCheck check)
{
#if defined(TONE_FERRY_LOCAL_PROVIDER_SOURCE)
    namespace fixture = tone_ferry::test::official_plugin;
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
    const auto                   host{platform::arch::make_local_file_host()};
    std::optional<QTemporaryDir> files;
    std::filesystem::path        selected{TONE_FERRY_LOCAL_MEDIA_SAMPLE};
    if (check == ReferenceCheck::FileReplacement)
    {
        files.emplace();
        REQUIRE(files->isValid());
        selected = std::filesystem::path{files->path().toStdString()} / "selected.flac";
        REQUIRE(std::filesystem::copy_file(TONE_FERRY_LOCAL_MEDIA_SAMPLE, selected));
    }
    const auto grant{host->authorize({selected, "Selected FLAC"}, context)};
    REQUIRE(grant);
    const auto imported{(*provider)->import_local(*host, grant->assetRef_, context)};
    REQUIRE(imported);
    REQUIRE(imported->asset_ == grant->asset_);
    const auto ref{(*provider)->resolve_playback(*host, grant->assetRef_, context)};
    REQUIRE(ref);
    switch (check)
    {
    case ReferenceCheck::Playback:
        check_output_consumption(*host, *ref, context);
        break;
    case ReferenceCheck::FileReplacement:
        check_file_replacement(*host, **provider, *grant, *ref, selected, context);
        break;
    case ReferenceCheck::ProviderIsolation:
        check_flac_header(*host, *ref, context);
        check_provider_isolation(*host, grant->assetRef_, *ref, context);
        REQUIRE((*provider)->resolve_playback(*host, grant->assetRef_, context));
        break;
    case ReferenceCheck::Revocation:
    {
        check_flac_header(*host, *ref, context);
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
        break;
    }
    }
    REQUIRE((*provider)->shutdown(context));
#else
    static_cast<void>(check);
    FAIL("LOCAL-01 installed checks require a full desktop install including the QuickJS worker");
#endif
}

void check_installed_missing_file_recovery()
{
#if defined(TONE_FERRY_LOCAL_PROVIDER_SOURCE)
    int                    argc{1};
    char                   name[]{"local-acceptance"};
    char*                  argv[]{name, nullptr};
    const QCoreApplication app{argc, argv};
    QProcess               desktop;
    /* en: Reuse the desktop test executable so the scenario has its own QApplication and inherits the staged install.
     * zh_CN: 复用桌面测试程序，使场景拥有自己的 QApplication，并继承同一临时安装环境。
     */
    desktop.setProcessChannelMode(QProcess::MergedChannels);
    desktop.start(QString::fromUtf8(TONE_FERRY_DESKTOP_ACCEPTANCE_RUNNER),
                  {QStringLiteral("LOCAL-01 installed missing file recovery"), QStringLiteral("--warn"),
                   QStringLiteral("NoAssertions")});
    const auto finished{desktop.waitForStarted(5000) && desktop.waitForFinished(30000)};
    INFO(desktop.errorString().toStdString());
    INFO(desktop.readAll().toStdString());
    REQUIRE(finished);
    REQUIRE(desktop.exitStatus() == QProcess::NormalExit);
    REQUIRE(desktop.exitCode() == 0);
#else
    FAIL("LOCAL-01 missing file recovery requires a full desktop install including the QuickJS worker");
#endif
}

#if defined(TONE_FERRY_LOCAL_PROVIDER_SOURCE)
TEST_CASE("LOCAL-01 installed controlled playback", "[.][offline-acceptance]")
{
    check_installed_reference(ReferenceCheck::Playback);
}
TEST_CASE("LOCAL-01 revoked playback reference", "[.][offline-acceptance]")
{
    check_installed_reference(ReferenceCheck::Revocation);
}
TEST_CASE("LOCAL-01 installed file replacement", "[.][offline-acceptance]")
{
    check_installed_reference(ReferenceCheck::FileReplacement);
}
TEST_CASE("LOCAL-01 provider isolation", "[.][offline-acceptance]")
{
    check_installed_reference(ReferenceCheck::ProviderIsolation);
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
        check_installed_reference(ReferenceCheck::Playback);
    }
    SECTION("Another provider cannot use the same granted reference")
    {
        check_installed_reference(ReferenceCheck::ProviderIsolation);
    }
    SECTION("A revoked reference does not open a stream")
    {
        check_installed_reference(ReferenceCheck::Revocation);
    }
    SECTION("A different file at the same path is rejected until explicitly reselected")
    {
        check_installed_reference(ReferenceCheck::FileReplacement);
    }
    SECTION("A missing file produces a recoverable message and playback resumes after reselection")
    {
        check_installed_missing_file_recovery();
    }
}

} /* namespace */
