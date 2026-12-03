#include "toneferry/core/audio/byte_stream.hpp"
#include "toneferry/core/plugin/local_media_host.hpp"
#include "toneferry/core/plugin/provider_manifest.hpp"
#include "virtual_clock.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

using namespace toneferry::core;
using plugin::ProviderCapability;
using plugin::ProviderManifest;
using plugin::ProviderMode;

TEST_CASE("byte stream contract distinguishes short reads from EOF", "[plugin][stream]") {
    const audio::ReadResult shortRead{.bytes = 3, .status = audio::ReadStatus::Progress};
    const audio::ReadResult wouldBlock{.bytes = 0, .status = audio::ReadStatus::WouldBlock};
    const audio::ReadResult eof{.bytes = 0, .status = audio::ReadStatus::EndOfStream};

    CHECK(shortRead.bytes == 3);
    CHECK(shortRead.status == audio::ReadStatus::Progress);
    CHECK(wouldBlock.status == audio::ReadStatus::WouldBlock);
    CHECK(eof.status == audio::ReadStatus::EndOfStream);
}

TEST_CASE("byte stream read results enforce progress and buffer invariants", "[plugin][stream]") {
    CHECK(audio::ReadResult{.bytes = 1, .status = audio::ReadStatus::Progress}.isValidFor(4));
    CHECK_FALSE(audio::ReadResult{.bytes = 0, .status = audio::ReadStatus::Progress}.isValidFor(4));
    CHECK(audio::ReadResult{.bytes = 0, .status = audio::ReadStatus::WouldBlock}.isValidFor(4));
    CHECK_FALSE(audio::ReadResult{.bytes = 1, .status = audio::ReadStatus::WouldBlock}.isValidFor(4));
    CHECK(audio::ReadResult{.bytes = 0, .status = audio::ReadStatus::EndOfStream}.isValidFor(4));
    CHECK_FALSE(audio::ReadResult{.bytes = 5, .status = audio::ReadStatus::Progress}.isValidFor(4));
}

TEST_CASE("validated byte stream reads reject invalid adapter results", "[plugin][stream]") {
    struct InvalidStream final : audio::IByteStream {
        domain::Result<audio::ReadResult> readRaw(std::span<std::byte>) override {
            return audio::ReadResult{.bytes = 0, .status = audio::ReadStatus::Progress};
        }
        domain::Result<audio::SeekResult> seek(audio::SeekTarget) override { return audio::SeekResult{}; }
        audio::StreamCapabilities capabilities() const noexcept override { return {}; }
        domain::Result<void> cancel() override { return {}; }
    } stream;

    std::array<std::byte, 4> buffer{};
    const auto               result = audio::readValidated(stream, buffer);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().messageKey == "stream.invalid_read_result");
}

class HostProbe final : public plugin::LocalMediaHost {
public:
    enum class Authorization { Staged, Active, CleanupPending, Revoked };
    struct StoredAsset {
        plugin::LocalMediaDescription description;
        domain::ProviderId            owner;
        Authorization                 authorization   = Authorization::Staged;
        bool                          identityMatches = true;
    };
    using Assets = std::vector<StoredAsset>;
    explicit HostProbe(std::shared_ptr<Assets>           saved = std::make_shared<Assets>(),
                       plugin::LocalMediaCapabilityStore store = plugin::LocalMediaCapabilityStore{})
        : LocalMediaHost([this]() noexcept { return clock.now(); }, std::move(store)), saved_(std::move(saved)),
          assets(*saved_) {}

    toneferry::test::VirtualClock clock;

private:
    std::shared_ptr<Assets> saved_;

public:
    Assets&               assets;
    bool                  failActivation                = false;
    bool                  unknownActivationBeforeCommit = false;
    bool                  unknownActivationAfterCommit  = false;
    unsigned              activationCalls               = 0;
    bool                  advanceDuringAuthorize        = false;
    bool                  failRollback                  = false;
    unsigned              rollbackCalls                 = 0;
    bool                  failRevoke                    = false;
    bool                  failPersistBeforeCommit       = false;
    bool                  failPersistAfterCommit        = false;
    bool                  failRevocationRead            = false;
    unsigned              revokeCalls                   = 0;
    unsigned              destroyedStreams              = 0;
    std::function<void()> afterOpen;
    std::function<void()> afterDescribe;
    std::function<void()> afterActivation;
    std::function<void()> afterRevocationRead;
    unsigned              persistCalls = 0;

private:
    class ProbeStream final : public audio::IByteStream {
    public:
        explicit ProbeStream(std::byte value, unsigned& destroyed) : value_(value), destroyed_(destroyed) {}
        ~ProbeStream() override { ++destroyed_; }
        domain::Result<audio::SeekResult> seek(audio::SeekTarget) override { return audio::SeekResult{}; }
        audio::StreamCapabilities capabilities() const noexcept override { return {}; }
        domain::Result<void> cancel() override { return {}; }

    private:
        domain::Result<audio::ReadResult> readRaw(std::span<std::byte> buffer) override {
            if (finished_ || buffer.empty()) {
                return audio::ReadResult{.status = audio::ReadStatus::EndOfStream};
            }
            buffer.front() = value_;
            finished_      = true;
            return audio::ReadResult{.bytes = 1};
        }
        std::byte value_;
        unsigned& destroyed_;
        bool      finished_ = false;
    };

    domain::Result<plugin::LocalMediaDescription>
    doPrepareAuthorization(const plugin::LocalFileSelection& selection,
                           const domain::OperationContext&   context) override {
        plugin::LocalMediaDescription description{
            .asset       = domain::LocalAssetId{domain::Uuid::randomV4()},
            .displayName = selection.displayName,
            .mediaType   = "audio/flac",
        };
        assets.emplace_back(std::move(description), *context.provider);
        if (advanceDuringAuthorize) {
            clock.advanceBy(std::chrono::seconds{1});
        }
        return assets.back().description;
    }
    domain::Result<void> doActivateAuthorization(domain::LocalAssetId            id,
                                                 const domain::OperationContext& context) override {
        ++activationCalls;
        const auto unconfirmed = [&] {
            return std::unexpected(domain::ServiceError{
                .code        = domain::ErrorCode::OutcomeUnknown,
                .messageKey  = "test.activation_unconfirmed",
                .provider    = context.provider,
                .operation   = context.operationId,
                .safeDetails = {{"reason", "acknowledgement_lost"}},
            });
        };
        for (auto& asset : assets) {
            if (asset.description.asset == id && asset.owner == *context.provider &&
                asset.authorization == Authorization::Staged && !failActivation) {
                if (unknownActivationBeforeCommit) {
                    return unconfirmed();
                }
                asset.authorization = Authorization::Active;
                if (afterActivation) {
                    afterActivation();
                }
                if (unknownActivationAfterCommit) {
                    return unconfirmed();
                }
                return {};
            }
        }
        return std::unexpected(domain::ServiceError{
            .code = domain::ErrorCode::StorageFailure, .messageKey = "test.activation_failed", .safeDetails = {}});
    }
    domain::Result<void> doRollbackAuthorize(const plugin::LocalMediaDescription& description,
                                             const domain::OperationContext&) override {
        ++rollbackCalls;
        if (failRollback) {
            return std::unexpected(domain::ServiceError{.messageKey = "test.rollback_failed", .safeDetails = {}});
        }
        forget(description.asset);
        return {};
    }
    domain::Result<void> doCheckAuthorization(domain::LocalAssetId            id,
                                              const domain::OperationContext& context) override {
        for (const auto& asset : assets) {
            if (asset.description.asset == id) {
                if (asset.owner != *context.provider || asset.authorization != Authorization::Active) {
                    return std::unexpected(domain::ServiceError{
                        .code = domain::ErrorCode::Forbidden, .messageKey = "test.not_authorized", .safeDetails = {}});
                }
                if (!asset.identityMatches) {
                    return std::unexpected(domain::ServiceError{
                        .code = domain::ErrorCode::NotFound, .messageKey = "test.file_unavailable", .safeDetails = {}});
                }
                return {};
            }
        }
        return std::unexpected(domain::ServiceError{
            .code = domain::ErrorCode::NotFound, .messageKey = "test.not_found", .safeDetails = {}});
    }
    domain::Result<plugin::LocalMediaDescription> doDescribe(domain::LocalAssetId            id,
                                                             const domain::OperationContext& context) override {
        const auto authorized = doCheckAuthorization(id, context);
        if (!authorized) {
            return std::unexpected(authorized.error());
        }
        for (const auto& asset : assets) {
            if (asset.description.asset == id) {
                auto result = asset.description;
                if (afterDescribe) {
                    afterDescribe();
                }
                return result;
            }
        }
        return std::unexpected(domain::ServiceError{
            .code = domain::ErrorCode::NotFound, .messageKey = "test.not_found", .safeDetails = {}});
    }
    domain::Result<ByteStream> doOpenStream(domain::LocalAssetId id, const domain::OperationContext& context) override {
        const auto description = doDescribe(id, context);
        if (!description) {
            return std::unexpected(description.error());
        }
        auto stream =
            std::make_unique<ProbeStream>(static_cast<std::byte>(description->displayName.front()), destroyedStreams);
        if (afterOpen) {
            afterOpen();
        }
        return stream;
    }
    domain::Result<void> doPersistRevocation(domain::LocalAssetId            id,
                                             const domain::OperationContext& context) override {
        ++persistCalls;
        for (auto& asset : assets) {
            if (asset.description.asset != id) {
                continue;
            }
            if (asset.owner != *context.provider) {
                return std::unexpected(domain::ServiceError{
                    .code = domain::ErrorCode::Forbidden, .messageKey = "test.not_owner", .safeDetails = {}});
            }
            if (!failPersistBeforeCommit &&
                (asset.authorization == Authorization::Active || asset.authorization == Authorization::Staged)) {
                asset.authorization = Authorization::CleanupPending;
            }
            if (failPersistBeforeCommit || failPersistAfterCommit) {
                return std::unexpected(domain::ServiceError{
                    .code = domain::ErrorCode::StorageFailure, .messageKey = "test.persist_failed", .safeDetails = {}});
            }
            return {};
        }
        return std::unexpected(domain::ServiceError{
            .code = domain::ErrorCode::NotFound, .messageKey = "test.not_found", .safeDetails = {}});
    }
    domain::Result<bool> doIsRevocationPersisted(domain::LocalAssetId            id,
                                                 const domain::OperationContext& context) override {
        if (failRevocationRead) {
            return std::unexpected(domain::ServiceError{
                .code = domain::ErrorCode::StorageFailure, .messageKey = "test.read_failed", .safeDetails = {}});
        }
        for (const auto& asset : assets) {
            if (asset.description.asset != id) {
                continue;
            }
            if (asset.owner != *context.provider) {
                return std::unexpected(domain::ServiceError{
                    .code = domain::ErrorCode::Forbidden, .messageKey = "test.not_owner", .safeDetails = {}});
            }
            const bool persisted =
                asset.authorization == Authorization::CleanupPending || asset.authorization == Authorization::Revoked;
            if (afterRevocationRead) {
                afterRevocationRead();
            }
            return persisted;
        }
        return std::unexpected(domain::ServiceError{
            .code = domain::ErrorCode::NotFound, .messageKey = "test.not_found", .safeDetails = {}});
    }
    domain::Result<void> doCleanupRevokedAsset(domain::LocalAssetId id, const domain::OperationContext&) override {
        ++revokeCalls;
        if (failRevoke) {
            return std::unexpected(domain::ServiceError{
                .code = domain::ErrorCode::OutcomeUnknown, .messageKey = "test.revoke_failed", .safeDetails = {}});
        }
        for (auto& asset : assets) {
            if (asset.description.asset == id && (asset.authorization == Authorization::CleanupPending ||
                                                  asset.authorization == Authorization::Revoked)) {
                asset.authorization = Authorization::Revoked;
                return {};
            }
        }
        return std::unexpected(domain::ServiceError{
            .code = domain::ErrorCode::InvalidState, .messageKey = "test.not_persisted", .safeDetails = {}});
    }
    void forget(domain::LocalAssetId id) {
        std::erase_if(assets, [&](const auto& asset) { return asset.description.asset == id; });
    }
};

domain::OperationContext hostContext(domain::SteadyTimePoint deadline = domain::SteadyTimePoint::max()) {
    return {
        .operationId        = domain::OperationId{domain::Uuid::randomV4()},
        .playbackSessionId  = domain::PlaybackSessionId{domain::Uuid::randomV4()},
        .playbackGeneration = 3,
        .deadline           = deadline,
        .cancellation       = {},
        .retryBudget        = {},
        .provider           = domain::ProviderId{"toneferry.local-file"},
    };
}

TEST_CASE("LocalMediaHost routes each validated reference to its own asset", "[plugin][local-media]") {
    HostProbe  host;
    const auto context = hostContext();
    const auto a       = host.authorize({.path = "a.flac", .displayName = "a"}, context);
    const auto b       = host.authorize({.path = "b.flac", .displayName = "b"}, context);
    REQUIRE(a);
    REQUIRE(b);
    for (const auto* grant : {&*a, &*b}) {
        const auto description = host.describe(grant->assetRef, context);
        REQUIRE(description);
        CHECK(description->asset == grant->asset);
        CHECK(description->displayName == grant->description.displayName);
        const auto playback = host.createPlaybackRef(grant->assetRef, context);
        REQUIRE(playback);
        const auto stream = host.openStream(*playback, context);
        REQUIRE(stream);
        REQUIRE(*stream);
        std::array<std::byte, 1> data{};
        const auto               read = (*stream)->read(data);
        REQUIRE(read);
        CHECK(read->bytes == 1);
        CHECK(data.front() == static_cast<std::byte>(grant->description.displayName.front()));
    }
    const auto playback = host.createPlaybackRef(a->assetRef, context);
    REQUIRE(playback);
    REQUIRE(host.revoke(a->assetRef, context));
    CHECK_FALSE(host.describe(a->assetRef, context));
    CHECK_FALSE(host.openStream(*playback, context));
    CHECK(host.describe(b->assetRef, context));
}

TEST_CASE("LocalMediaHost issues new references from saved authorization", "[plugin][local-media]") {
    HostProbe  host;
    const auto import  = hostContext(host.clock.now() + std::chrono::seconds{1});
    const auto granted = host.authorize({.path = "a.flac", .displayName = "a"}, import);
    REQUIRE(granted);
    host.clock.advanceBy(std::chrono::seconds{2});
    const auto play = hostContext();
    CHECK_FALSE(host.createPlaybackRef(granted->assetRef, play));
    auto other        = play;
    other.provider    = domain::ProviderId{"other.provider"};
    const auto denied = host.reissueAssetRef(granted->asset, other);
    REQUIRE_FALSE(denied);
    CHECK(denied.error().code == domain::ErrorCode::Forbidden);

    const auto fresh = host.reissueAssetRef(granted->asset, play);
    REQUIRE(fresh);
    CHECK(*fresh != granted->assetRef);
    CHECK(host.assets.size() == 1);
    const auto playback = host.createPlaybackRef(*fresh, play);
    REQUIRE(playback);
    CHECK(host.openStream(*playback, play));
}

TEST_CASE("LocalMediaHost does not hand off streams after an operation becomes invalid", "[plugin][local-media]") {
    HostProbe  host;
    const auto context = hostContext(host.clock.now() + std::chrono::seconds{1});
    const auto grant   = host.authorize({.path = "a.flac", .displayName = "a"}, context);
    REQUIRE(grant);
    const auto playback = host.createPlaybackRef(grant->assetRef, context);
    REQUIRE(playback);
    auto expected = domain::ErrorCode::Cancelled;
    SECTION("cancellation during file I/O") {
        host.afterOpen = [&] { context.cancellation.cancel(); };
    }
    SECTION("deadline during file I/O") {
        expected       = domain::ErrorCode::DeadlineExceeded;
        host.afterOpen = [&] { host.clock.advanceTo(context.deadline); };
    }
    SECTION("revocation while file I/O is outstanding") {
        expected       = domain::ErrorCode::Forbidden;
        host.afterOpen = [&] {
            domain::Result<void> revoked;
            std::jthread         revoker([&] { revoked = host.revoke(grant->assetRef, context); });
            revoker.join();
            REQUIRE(revoked);
        };
    }
    const auto stream = host.openStream(*playback, context);
    REQUIRE_FALSE(stream);
    if (expected == domain::ErrorCode::Forbidden) {
        // Cleanup may already have erased the revoked reference.
        CHECK((stream.error().code == expected || stream.error().code == domain::ErrorCode::NotFound));
    } else {
        CHECK(stream.error().code == expected);
    }
    CHECK(host.destroyedStreams == 1);
}

TEST_CASE("LocalMediaHost retries failed revocation without reactivating references", "[plugin][local-media]") {
    HostProbe  host;
    const auto context = hostContext(host.clock.now() + std::chrono::seconds{1});
    const auto grant   = host.authorize({.path = "a.flac", .displayName = "a"}, context);
    REQUIRE(grant);
    const auto next    = hostContext();
    const auto sibling = host.reissueAssetRef(grant->asset, next);
    REQUIRE(sibling);
    const auto siblingPlayback = host.createPlaybackRef(*sibling, next);
    REQUIRE(siblingPlayback);
    host.failRevoke   = true;
    const auto failed = host.revoke(grant->assetRef, context);
    REQUIRE_FALSE(failed);
    CHECK(failed.error().code == domain::ErrorCode::StorageFailure);
    CHECK(failed.error().messageKey == "local_media.revoked_cleanup_pending");
    CHECK(failed.error().retryable);
    CHECK(host.revokeCalls == 1);
    CHECK_FALSE(host.describe(grant->assetRef, context));
    CHECK_FALSE(host.openStream(*siblingPlayback, next));
    const auto renewal = host.reissueAssetRef(grant->asset, next);
    REQUIRE_FALSE(renewal);
    CHECK(renewal.error().code == domain::ErrorCode::Forbidden);

    host.clock.advanceTo(context.deadline);
    auto other     = next;
    other.provider = domain::ProviderId{"other.provider"};
    CHECK_FALSE(host.revoke(grant->assetRef, other));
    CHECK(host.revokeCalls == 1);
    host.failRevoke              = false;
    host.failPersistBeforeCommit = true;  // This live alias remembers that the denial is durable.
    REQUIRE(host.revoke(grant->assetRef, next));
    CHECK(host.revokeCalls == 2);
    CHECK(host.assets.front().authorization == HostProbe::Authorization::Revoked);
    CHECK_FALSE(host.reissueAssetRef(grant->asset, next));
    CHECK_FALSE(host.revoke(grant->assetRef, next));
    CHECK(host.revokeCalls == 2);
}

TEST_CASE("trusted Core can revoke an unavailable asset after its reference expires", "[plugin][local-media]") {
    HostProbe  host;
    const auto initial = hostContext(host.clock.now() + std::chrono::seconds{1});
    const auto grant   = host.authorize({.path = "a.flac", .displayName = "a"}, initial);
    REQUIRE(grant);
    host.assets.front().identityMatches = false;
    host.clock.advanceTo(initial.deadline);
    const auto management = hostContext();
    CHECK_FALSE(host.reissueAssetRef(grant->asset, management));
    auto other        = management;
    other.provider    = domain::ProviderId{"other.provider"};
    const auto denied = host.revokeAsset(grant->asset, other);
    REQUIRE_FALSE(denied);
    CHECK(denied.error().code == domain::ErrorCode::Forbidden);
    CHECK(host.assets.front().authorization == HostProbe::Authorization::Active);
    REQUIRE(host.revokeAsset(grant->asset, management));
    CHECK(host.assets.front().authorization == HostProbe::Authorization::Revoked);
}

TEST_CASE("stable-ID cleanup retries do not repeat a committed denial write", "[plugin][local-media]") {
    HostProbe  host;
    const auto context = hostContext();
    const auto grant   = host.authorize({.path = "a.flac", .displayName = "a"}, context);
    REQUIRE(grant);
    const auto playback = host.createPlaybackRef(grant->assetRef, context);
    REQUIRE(playback);
    host.failRevoke  = true;
    const auto first = host.revokeAsset(grant->asset, context);
    REQUIRE_FALSE(first);
    CHECK(first.error().messageKey == "local_media.revoked_cleanup_pending");
    REQUIRE(host.persistCalls == 1);
    CHECK(host.revokeCalls == 1);

    host.failPersistBeforeCommit        = true;
    host.assets.front().identityMatches = false;
    auto other                          = hostContext();
    other.provider                      = domain::ProviderId{"other.provider"};
    const auto denied                   = host.revokeAsset(grant->asset, other);
    REQUIRE_FALSE(denied);
    CHECK(denied.error().code == domain::ErrorCode::Forbidden);
    CHECK(host.persistCalls == 1);
    CHECK(host.revokeCalls == 1);

    const auto pending = host.revokeAsset(grant->asset, hostContext());
    REQUIRE_FALSE(pending);
    CHECK(pending.error().messageKey == "local_media.revoked_cleanup_pending");
    CHECK(host.persistCalls == 1);
    CHECK(host.revokeCalls == 2);
    host.failRevoke = false;
    REQUIRE(host.revokeAsset(grant->asset, hostContext()));
    CHECK(host.persistCalls == 1);
    CHECK(host.revokeCalls == 3);
    CHECK_FALSE(host.describe(grant->assetRef, context));
    CHECK_FALSE(host.openStream(*playback, context));
    CHECK_FALSE(host.reissueAssetRef(grant->asset, hostContext()));
}

TEST_CASE("revocation checks saved denial before starting a persistence write", "[plugin][local-media]") {
    HostProbe  host;
    const auto context = hostContext(host.clock.now() + std::chrono::seconds{1});
    const auto grant   = host.authorize({.path = "a.flac", .displayName = "a"}, context);
    REQUIRE(grant);
    SECTION("a saved-state read fails") { host.failRevocationRead = true; }
    SECTION("cancellation during the read") {
        host.afterRevocationRead = [&] { context.cancellation.cancel(); };
    }
    SECTION("deadline during the read") {
        host.afterRevocationRead = [&] { host.clock.advanceTo(context.deadline); };
    }
    const auto result = host.revokeAsset(grant->asset, context);
    REQUIRE_FALSE(result);
    CHECK(result.error().messageKey == "local_media.revocation_not_confirmed");
    CHECK(host.persistCalls == 0);
    CHECK(host.revokeCalls == 0);
    REQUIRE(host.assets.front().authorization == HostProbe::Authorization::Active);
    CHECK_FALSE(host.reissueAssetRef(grant->asset, hostContext()));

    host.failRevocationRead  = false;
    host.afterRevocationRead = {};
    REQUIRE(host.revokeAsset(grant->asset, hostContext()));
    CHECK(host.assets.front().authorization == HostProbe::Authorization::Revoked);
    CHECK(host.persistCalls == 1);
    CHECK(host.revokeCalls == 1);
}

TEST_CASE("revocation durability and cleanup are distinguished across host restart", "[plugin][local-media]") {
    auto                                saved = std::make_shared<HostProbe::Assets>();
    std::optional<domain::LocalAssetId> id;
    bool                                committed = true;
    {
        HostProbe  host(saved);
        const auto context = hostContext();
        const auto grant   = host.authorize({.path = "a.flac", .displayName = "a"}, context);
        REQUIRE(grant);
        id = grant->asset;
        SECTION("cleanup failure after committed denial") { host.failRevoke = true; }
        SECTION("storage acknowledgement lost after commit") { host.failPersistAfterCommit = true; }
        SECTION("storage write failed before commit") {
            host.failPersistBeforeCommit = true;
            committed                    = false;
        }
        const auto result = host.revokeAsset(*id, context);
        REQUIRE_FALSE(result);
        CHECK(result.error().code ==
              (host.failRevoke ? domain::ErrorCode::StorageFailure : domain::ErrorCode::OutcomeUnknown));
        CHECK(result.error().messageKey ==
              (host.failRevoke ? "local_media.revoked_cleanup_pending" : "local_media.revocation_not_confirmed"));
        CHECK_FALSE(host.describe(grant->assetRef, context));
        CHECK_FALSE(host.reissueAssetRef(*id, context));
        CHECK(host.revokeCalls == (host.failRevoke ? 1U : 0U));
    }

    HostProbe  restarted(saved);
    const auto context = hostContext();
    if (committed) {
        CHECK_FALSE(restarted.reissueAssetRef(*id, context));
        CHECK(saved->front().authorization == HostProbe::Authorization::CleanupPending);
        restarted.failPersistBeforeCommit = true;
    } else {
        // No durable write means no promise of revocation across restart. Retry the unconfirmed operation by ID.
        CHECK(saved->front().authorization == HostProbe::Authorization::Active);
    }
    REQUIRE(restarted.revokeAsset(*id, context));
    CHECK(restarted.persistCalls == (committed ? 0U : 1U));
    CHECK(saved->front().authorization == HostProbe::Authorization::Revoked);
    CHECK_FALSE(restarted.reissueAssetRef(*id, context));
}

TEST_CASE("LocalMediaHost discards metadata returned after its operation becomes invalid", "[plugin][local-media]") {
    HostProbe  host;
    const auto context = hostContext(host.clock.now() + std::chrono::seconds{1});
    const auto grant   = host.authorize({.path = "a.flac", .displayName = "a"}, context);
    REQUIRE(grant);
    auto expected = domain::ErrorCode::Cancelled;
    SECTION("cancelled") {
        host.afterDescribe = [&] { context.cancellation.cancel(); };
    }
    SECTION("expired") {
        expected           = domain::ErrorCode::DeadlineExceeded;
        host.afterDescribe = [&] { host.clock.advanceTo(context.deadline); };
    }
    SECTION("revoked") {
        expected           = domain::ErrorCode::NotFound;
        host.afterDescribe = [&] { REQUIRE(host.revokeAsset(grant->asset, context)); };
    }
    const auto description = host.describe(grant->assetRef, context);
    REQUIRE_FALSE(description);
    CHECK((description.error().code == expected ||
           (expected == domain::ErrorCode::NotFound && description.error().code == domain::ErrorCode::Forbidden)));
}

TEST_CASE("failed authorization leaves no active record even when rollback fails", "[plugin][local-media]") {
    const auto saved = std::make_shared<HostProbe::Assets>();
    HostProbe  host(saved);
    host.advanceDuringAuthorize = true;
    host.failRollback           = true;
    const auto context          = hostContext(host.clock.now() + std::chrono::seconds{1});
    SECTION("preparation timeout") {
        host.failRollback = false;
        const auto result = host.authorize({.path = "a.flac", .displayName = "a"}, context);
        REQUIRE_FALSE(result);
        CHECK(result.error().code == domain::ErrorCode::DeadlineExceeded);
        CHECK(host.activationCalls == 0);
        CHECK(host.assets.empty());
        return;
    }
    SECTION("preparation timeout with rollback failure") {}
    SECTION("activation failure with rollback failure") {
        host.advanceDuringAuthorize = false;
        host.failActivation         = true;
    }
    const auto result = host.authorize({.path = "a.flac", .displayName = "a"}, context);
    REQUIRE_FALSE(result);
    CHECK(result.error().code == domain::ErrorCode::OutcomeUnknown);
    CHECK(host.activationCalls == (host.failActivation ? 1U : 0U));
    REQUIRE(host.assets.size() == 1);
    CHECK(host.assets.front().authorization == HostProbe::Authorization::Staged);
    CHECK_FALSE(host.reissueAssetRef(host.assets.front().description.asset, hostContext()));
    HostProbe restarted(saved);
    CHECK_FALSE(restarted.reissueAssetRef(saved->front().description.asset, hostContext()));
}

TEST_CASE("committed authorization is preserved without delivering an unusable reference", "[plugin][local-media]") {
    using namespace std::chrono_literals;
    // A single live slot also verifies that the unpublished reference is discarded.
    HostProbe host(std::make_shared<HostProbe::Assets>(), plugin::LocalMediaCapabilityStore{1s, 1s, 1});
    auto      context  = hostContext(host.clock.now() + 1s);
    auto      expected = domain::ErrorCode::DeadlineExceeded;
    SECTION("activation finishes at the deadline") {
        host.afterActivation = [&] { host.clock.advanceTo(context.deadline); };
    }
    SECTION("operation is cancelled during activation") {
        expected             = domain::ErrorCode::Cancelled;
        host.afterActivation = [&] { context.cancellation.cancel(); };
    }
    SECTION("reference TTL expires before the operation deadline") {
        context.deadline     = host.clock.now() + 2s;
        host.afterActivation = [&] { host.clock.advanceBy(1s); };
    }
    const auto result = host.authorize({.path = "a.flac", .displayName = "a"}, context);
    REQUIRE_FALSE(result);
    CHECK(result.error().code == expected);
    CHECK(result.error().messageKey == "local_media.authorization_committed_reference_unavailable");
    CHECK_FALSE(result.error().retryable);
    REQUIRE(host.assets.size() == 1);
    const auto& asset = host.assets.front();
    CHECK(asset.authorization == HostProbe::Authorization::Active);
    CHECK(result.error().safeDetails.at("localAssetId") == asset.description.asset.value().toString());
    REQUIRE(host.reissueAssetRef(asset.description.asset, hostContext()));
}

TEST_CASE("unconfirmed activation returns a stable ID for trusted recovery", "[plugin][local-media]") {
    HostProbe  host(std::make_shared<HostProbe::Assets>(),
                    plugin::LocalMediaCapabilityStore{std::chrono::minutes{5}, std::chrono::minutes{5}, 1});
    const auto context   = hostContext();
    bool       committed = false;
    SECTION("activation did not commit") { host.unknownActivationBeforeCommit = true; }
    SECTION("activation committed but its acknowledgement was lost") {
        committed                         = true;
        host.unknownActivationAfterCommit = true;
    }
    SECTION("activation committed and its operation was cancelled") {
        committed                         = true;
        host.unknownActivationAfterCommit = true;
        host.afterActivation              = [&] { context.cancellation.cancel(); };
    }
    const auto result = host.authorize({.path = "a.flac", .displayName = "a"}, context);
    REQUIRE_FALSE(result);
    CHECK(result.error().code == domain::ErrorCode::OutcomeUnknown);
    CHECK(result.error().messageKey == "test.activation_unconfirmed");
    CHECK(result.error().provider == context.provider);
    CHECK(result.error().operation == context.operationId);
    CHECK(result.error().safeDetails.at("reason") == "acknowledgement_lost");
    CHECK(host.activationCalls == 1);
    CHECK(host.rollbackCalls == 0);
    REQUIRE(host.assets.size() == 1);
    CHECK(host.assets.front().authorization ==
          (committed ? HostProbe::Authorization::Active : HostProbe::Authorization::Staged));
    REQUIRE(result.error().safeDetails.contains("localAssetId"));
    const auto uuid = domain::Uuid::parse(result.error().safeDetails.at("localAssetId"));
    REQUIRE(uuid);
    const domain::LocalAssetId id{*uuid};
    CHECK(id == host.assets.front().description.asset);

    auto other     = hostContext();
    other.provider = domain::ProviderId{"other.provider"};
    CHECK_FALSE(host.reissueAssetRef(id, other));
    CHECK_FALSE(host.revokeAsset(id, other));
    const auto recovered = host.reissueAssetRef(id, hostContext());
    CHECK(recovered.has_value() == committed);
    if (!committed) {
        // Even an inactive record must not retain the unpublished reference's only live slot.
        host.unknownActivationBeforeCommit = false;
        const auto otherGrant = host.authorize({.path = "other.flac", .displayName = "other"}, hostContext());
        REQUIRE(otherGrant);
        REQUIRE(host.revokeAsset(otherGrant->asset, hostContext()));
    }
    REQUIRE(host.revokeAsset(id, hostContext()));
    CHECK_FALSE(host.reissueAssetRef(id, hostContext()));

    host.unknownActivationBeforeCommit = false;
    host.unknownActivationAfterCommit  = false;
    host.afterActivation               = {};
    // Both recovery paths must leave the live slot reusable after revocation.
    REQUIRE(host.authorize({.path = "b.flac", .displayName = "b"}, hostContext()));
}

TEST_CASE("a full revocation retry cache does not block durable cleanup by asset ID", "[plugin][local-media]") {
    using namespace std::chrono_literals;
    HostProbe  host(std::make_shared<HostProbe::Assets>(), plugin::LocalMediaCapabilityStore{5s, 5s, 4, 4, 1});
    const auto context     = hostContext();
    const auto committed   = host.authorize({.path = "committed.flac", .displayName = "committed"}, context);
    const auto unconfirmed = host.authorize({.path = "unconfirmed.flac", .displayName = "unconfirmed"}, context);
    const auto active      = host.authorize({.path = "active.flac", .displayName = "active"}, context);
    REQUIRE(committed);
    REQUIRE(unconfirmed);
    REQUIRE(active);
    const auto playback = host.createPlaybackRef(committed->assetRef, context);
    REQUIRE(playback);
    // Recovery may find a committed denial with no local retry slot, even with stale in-memory references.
    REQUIRE(host.assets.front().description.asset == committed->asset);
    host.assets.front().authorization = HostProbe::Authorization::CleanupPending;
    host.failPersistBeforeCommit      = true;
    const auto uncertain              = host.revokeAsset(unconfirmed->asset, context);
    REQUIRE_FALSE(uncertain);
    CHECK(uncertain.error().code == domain::ErrorCode::OutcomeUnknown);
    REQUIRE(host.persistCalls == 1);

    const auto full = host.revokeAsset(active->asset, context);
    REQUIRE_FALSE(full);
    CHECK(full.error().messageKey == "local_media.revocation_capacity_exceeded");
    CHECK(host.describe(active->assetRef, context));
    auto other        = hostContext();
    other.provider    = domain::ProviderId{"other.provider"};
    const auto denied = host.revokeAsset(committed->asset, other);
    REQUIRE_FALSE(denied);
    CHECK(denied.error().code == domain::ErrorCode::Forbidden);
    CHECK(host.revokeCalls == 0);

    host.failRevoke           = true;
    const auto cleanupPending = host.revokeAsset(committed->asset, context);
    REQUIRE_FALSE(cleanupPending);
    CHECK(cleanupPending.error().messageKey == "local_media.revoked_cleanup_pending");
    host.failRevoke = false;
    REQUIRE(host.revokeAsset(committed->asset, context));
    CHECK(host.assets.front().authorization == HostProbe::Authorization::Revoked);
    CHECK(host.revokeCalls == 2);
    CHECK(host.persistCalls == 1);  // Never repeat the durable denial write.
    const auto stale = host.openStream(*playback, context);
    REQUIRE_FALSE(stale);
    CHECK(stale.error().code == domain::ErrorCode::NotFound);
    CHECK_FALSE(host.reissueAssetRef(unconfirmed->asset, context));  // Its unconfirmed slot is still intact.
}

TEST_CASE("playback references cannot outlive their parent asset reference", "[plugin][local-media]") {
    using namespace std::chrono_literals;
    const auto                        context = hostContext();
    const auto                        now     = domain::SteadyTimePoint{};
    plugin::LocalMediaCapabilityStore store{2s, 10s};
    const domain::LocalAssetId        id{domain::Uuid::randomV4()};
    const auto                        asset = store.grant(id, context, now);
    REQUIRE(asset);
    const auto playback = store.createPlaybackRef(*asset, context, now + 1s);
    REQUIRE(playback);
    const auto valid = store.validatePlaybackRef(*playback, context, now + 1999ms);
    REQUIRE(valid);
    CHECK(*valid == id);
    const auto expired = store.validatePlaybackRef(*playback, context, now + 2s);
    REQUIRE_FALSE(expired);
    CHECK(expired.error().messageKey == "local_media.reference_expired");
    CHECK_FALSE(store.validatePlaybackRef(*playback, context, now + 2s));
}

TEST_CASE("local media refs are opaque and comparable", "[plugin][local-media]") {
    struct RefProbe final : plugin::LocalMediaHost {
        using plugin::LocalMediaHost::issueAssetRef;
        using plugin::LocalMediaHost::issuePlaybackRef;

    protected:
        domain::Result<plugin::LocalMediaDescription> doPrepareAuthorization(const plugin::LocalFileSelection&,
                                                                             const domain::OperationContext&) override {
            return std::unexpected(domain::ServiceError{
                .code = domain::ErrorCode::Unsupported, .messageKey = "test.unsupported", .safeDetails = {}});
        }
        domain::Result<void> doActivateAuthorization(domain::LocalAssetId, const domain::OperationContext&) override {
            return std::unexpected(domain::ServiceError{
                .code = domain::ErrorCode::Unsupported, .messageKey = "test.unsupported", .safeDetails = {}});
        }
        domain::Result<void> doRollbackAuthorize(const plugin::LocalMediaDescription&,
                                                 const domain::OperationContext&) override {
            return {};
        }
        domain::Result<void> doCheckAuthorization(domain::LocalAssetId, const domain::OperationContext&) override {
            return std::unexpected(domain::ServiceError{
                .code = domain::ErrorCode::Unsupported, .messageKey = "test.unsupported", .safeDetails = {}});
        }
        domain::Result<plugin::LocalMediaDescription> doDescribe(domain::LocalAssetId,
                                                                 const domain::OperationContext&) override {
            return std::unexpected(domain::ServiceError{
                .code = domain::ErrorCode::Unsupported, .messageKey = "test.unsupported", .safeDetails = {}});
        }
        domain::Result<plugin::LocalMediaHost::ByteStream> doOpenStream(domain::LocalAssetId,
                                                                        const domain::OperationContext&) override {
            return std::unexpected(domain::ServiceError{
                .code = domain::ErrorCode::Unsupported, .messageKey = "test.unsupported", .safeDetails = {}});
        }
        domain::Result<void> doPersistRevocation(domain::LocalAssetId, const domain::OperationContext&) override {
            return std::unexpected(domain::ServiceError{
                .code = domain::ErrorCode::Unsupported, .messageKey = "test.unsupported", .safeDetails = {}});
        }
        domain::Result<bool> doIsRevocationPersisted(domain::LocalAssetId, const domain::OperationContext&) override {
            return std::unexpected(domain::ServiceError{
                .code = domain::ErrorCode::Unsupported, .messageKey = "test.unsupported", .safeDetails = {}});
        }
        domain::Result<void> doCleanupRevokedAsset(domain::LocalAssetId, const domain::OperationContext&) override {
            return std::unexpected(domain::ServiceError{
                .code = domain::ErrorCode::Unsupported, .messageKey = "test.unsupported", .safeDetails = {}});
        }
    };

    const auto assetResult    = RefProbe::issueAssetRef("asset-ref-1");
    const auto playbackResult = RefProbe::issuePlaybackRef("playback-ref-1");
    REQUIRE(assetResult.has_value());
    REQUIRE(playbackResult.has_value());
    const auto& asset    = *assetResult;
    const auto& playback = *playbackResult;

    CHECK_FALSE(asset.empty());
    CHECK_FALSE(std::is_constructible_v<plugin::AssetRef, std::string>);
    CHECK_FALSE(std::is_constructible_v<plugin::PlaybackRef, std::string>);
    const auto sameAsset         = RefProbe::issueAssetRef("asset-ref-1");
    const auto samePlayback      = RefProbe::issuePlaybackRef("playback-ref-1");
    const auto differentPlayback = RefProbe::issuePlaybackRef("asset-ref-1");
    REQUIRE(sameAsset.has_value());
    REQUIRE(samePlayback.has_value());
    REQUIRE(differentPlayback.has_value());
    CHECK(asset == *sameAsset);
    CHECK(playback == *samePlayback);
    CHECK(playback != *differentPlayback);

    const auto emptyAsset    = RefProbe::issueAssetRef("");
    const auto emptyPlayback = RefProbe::issuePlaybackRef("");
    REQUIRE_FALSE(emptyAsset.has_value());
    REQUIRE_FALSE(emptyPlayback.has_value());
    CHECK(emptyAsset.error().messageKey == "local_media.empty_ref");
    CHECK(emptyPlayback.error().messageKey == "local_media.empty_ref");
}

TEST_CASE("local media capability store enforces provider and playback scope", "[plugin][local-media]") {
    const auto               now = domain::SteadyTimePoint{};
    domain::OperationContext context{
        .operationId        = domain::OperationId{domain::Uuid::randomV4()},
        .playbackSessionId  = domain::PlaybackSessionId{domain::Uuid::randomV4()},
        .playbackGeneration = 7,
        .deadline           = domain::SteadyTimePoint::max(),
        .cancellation       = {},
        .retryBudget        = {},
        .provider           = domain::ProviderId{"toneferry.local-file"},
    };
    plugin::LocalMediaCapabilityStore store;
    const auto assetResult = store.grant(domain::LocalAssetId{domain::Uuid::randomV4()}, context, now);
    REQUIRE(assetResult.has_value());

    auto otherProvider       = context;
    otherProvider.provider   = domain::ProviderId{"other.provider"};
    const auto crossProvider = store.validateAssetRef(*assetResult, otherProvider, now);
    REQUIRE_FALSE(crossProvider.has_value());
    CHECK(crossProvider.error().code == domain::ErrorCode::Forbidden);

    const auto playbackResult = store.createPlaybackRef(*assetResult, context, now);
    REQUIRE(playbackResult.has_value());
    auto otherGeneration               = context;
    otherGeneration.playbackGeneration = 8;
    const auto stalePlayback           = store.validatePlaybackRef(*playbackResult, otherGeneration, now);
    REQUIRE_FALSE(stalePlayback.has_value());
    CHECK(stalePlayback.error().code == domain::ErrorCode::Forbidden);

    REQUIRE(store.revoke(*assetResult, context, now).has_value());
    CHECK_FALSE(store.validateAssetRef(*assetResult, context, now).has_value());
    CHECK_FALSE(store.validatePlaybackRef(*playbackResult, context, now).has_value());
}

TEST_CASE("revocation retry slots are bounded separately from live references", "[plugin][local-media]") {
    using namespace std::chrono_literals;
    const auto                        context = hostContext();
    const auto                        now     = domain::SteadyTimePoint{};
    plugin::LocalMediaCapabilityStore store{5s, 5s, 1, 1, 1};
    const domain::LocalAssetId        a{domain::Uuid::randomV4()};
    const domain::LocalAssetId        b{domain::Uuid::randomV4()};
    const domain::LocalAssetId        c{domain::Uuid::randomV4()};
    const auto                        first = store.grant(a, context, now);
    REQUIRE(first);
    REQUIRE(store.revoke(*first, context, now));

    const auto second = store.grant(b, context, now);
    REQUIRE(second);
    const auto full = store.suspendAsset(c, context, now);
    REQUIRE_FALSE(full);
    CHECK(full.error().messageKey == "local_media.revocation_capacity_exceeded");
    CHECK(full.error().retryable);
    CHECK_FALSE(store.grant(a, context, now));
    CHECK(store.validateAssetRef(*second, context, now));

    // Once committed, the old retry alias can be evicted safely. The durable backend handles retries by ID.
    store.confirmRevocation(a, *context.provider);
    REQUIRE(store.suspendAsset(c, context, now));
    CHECK_FALSE(store.revoke(*first, context, now));
    CHECK(store.validateAssetRef(*second, context, now));
    store.confirmRevocation(c, *context.provider);  // No alias to retain.
    REQUIRE(store.suspendAsset(b, context, now));
    CHECK_FALSE(store.validateAssetRef(*second, context, now));
}

TEST_CASE("local media capability store expires refs and enforces capacity", "[plugin][local-media]") {
    const auto               now = domain::SteadyTimePoint{};
    domain::OperationContext context{
        .operationId  = domain::OperationId{domain::Uuid::randomV4()},
        .deadline     = domain::SteadyTimePoint::max(),
        .cancellation = {},
        .retryBudget  = {},
        .provider     = domain::ProviderId{"toneferry.local-file"},
    };
    plugin::LocalMediaCapabilityStore store{std::chrono::seconds{1}, std::chrono::seconds{1}, 1, 1};
    const auto                        first = store.grant(domain::LocalAssetId{domain::Uuid::randomV4()}, context, now);
    REQUIRE(first.has_value());

    const auto full = store.grant(domain::LocalAssetId{domain::Uuid::randomV4()}, context, now);
    REQUIRE_FALSE(full.has_value());
    CHECK(full.error().code == domain::ErrorCode::Busy);

    const auto expired = store.validateAssetRef(*first, context, now + std::chrono::seconds{2});
    REQUIRE_FALSE(expired.has_value());
    CHECK(expired.error().messageKey == "local_media.reference_expired");

    const auto afterExpiry =
        store.grant(domain::LocalAssetId{domain::Uuid::randomV4()}, context, now + std::chrono::seconds{2});
    CHECK(afterExpiry.has_value());
}

TEST_CASE("local file identity supports metadata-only and fingerprint matching", "[plugin][local-media]") {
    const plugin::LocalFileIdentity expected{
        .deviceId           = "dev-1",
        .inode              = "inode-1",
        .size               = 1024,
        .modifiedNs         = 42,
        .contentFingerprint = std::string{"sha256-a"},
    };
    auto sameMetadata               = expected;
    sameMetadata.contentFingerprint = "sha256-b";
    auto differentFile              = expected;
    differentFile.inode             = "inode-2";
    auto missingFingerprint         = expected;
    missingFingerprint.contentFingerprint.reset();

    CHECK(plugin::matchesLocalFileIdentity(expected, sameMetadata));
    CHECK_FALSE(
        plugin::matchesLocalFileIdentity(expected, sameMetadata, plugin::LocalIdentityMatchMode::RequireFingerprint));
    CHECK_FALSE(plugin::matchesLocalFileIdentity(expected, differentFile));
    CHECK_FALSE(plugin::matchesLocalFileIdentity(expected, missingFingerprint,
                                                 plugin::LocalIdentityMatchMode::RequireFingerprint));
}

TEST_CASE("local media operations require a Provider-bound operation context", "[plugin][local-media]") {
    const domain::OperationContext withoutProvider{
        .operationId  = domain::OperationId{domain::Uuid::randomV4()},
        .deadline     = domain::SteadyTimePoint::max(),
        .cancellation = {},
        .retryBudget  = {},
    };
    const auto missing = plugin::requireProvider(withoutProvider);
    REQUIRE_FALSE(missing.has_value());
    CHECK(missing.error().messageKey == "operation.provider_required");

    auto withProvider     = withoutProvider;
    withProvider.provider = domain::ProviderId{"toneferry.local-file"};
    const auto provider   = plugin::requireProvider(withProvider);
    REQUIRE(provider.has_value());
    CHECK(provider->value() == "toneferry.local-file");
}

TEST_CASE("local media context validation rejects cancellation, expiry, and missing playback scope",
          "[plugin][local-media]") {
    domain::OperationContext context{
        .operationId  = domain::OperationId{domain::Uuid::randomV4()},
        .deadline     = domain::SteadyTimePoint::max(),
        .cancellation = {},
        .retryBudget  = {},
        .provider     = domain::ProviderId{"toneferry.local-file"},
    };

    CHECK(plugin::validateLocalMediaContext(context, domain::SteadyTimePoint{}).has_value());

    context.cancellation.cancel();
    const auto cancelled = plugin::validateLocalMediaContext(context, domain::SteadyTimePoint{});
    REQUIRE_FALSE(cancelled.has_value());
    CHECK(cancelled.error().code == domain::ErrorCode::Cancelled);

    context.cancellation = {};
    context.deadline     = domain::SteadyTimePoint{};
    const auto expired   = plugin::validateLocalMediaContext(context, domain::SteadyTimePoint{});
    REQUIRE_FALSE(expired.has_value());
    CHECK(expired.error().code == domain::ErrorCode::DeadlineExceeded);

    context.deadline        = domain::SteadyTimePoint::max();
    const auto missingScope = plugin::validateLocalPlaybackContext(context, domain::SteadyTimePoint{});
    REQUIRE_FALSE(missingScope.has_value());
    CHECK(missingScope.error().messageKey == "playback.scope_required");
}

TEST_CASE("manifest JSON parsing validates schema and canonicalizes fields", "[plugin][manifest]") {
    constexpr std::string_view json = R"json({
        "manifestVersion": 1,
        "id": "example.provider",
        "version": "1.0.0",
        "displayName": "例\/\u000f\n",
        "mode": "remote",
        "runtime": {"name": "quickjs-ng", "version": "0.18.0"},
        "api": {"host": "1.0", "provider": "1.0"},
        "entry": "dist/index.js",
        "capabilities": ["playback", "search"],
        "language": "typescript",
        "typeDefinitions": "toneferry-plugin-sdk-1",
        "auth": {"methods": []},
        "permissions": {
            "network": {"hosts": ["api.example.com:443"], "methods": ["GET"], "maxResponseBytes": 1024},
            "localMedia": false
        },
        "signer": {"keyId": "toneferry.release.2026"}
    })json";

    const auto parsed = plugin::parseManifestJson(json);
    REQUIRE(parsed.has_value());
    CHECK(parsed->mode == ProviderMode::Remote);
    REQUIRE(parsed->permissions.network.has_value());
    CHECK(parsed->permissions.network->hosts.front() == "api.example.com:443");

    const auto canonical = plugin::canonicalManifestJson(json);
    REQUIRE(canonical.has_value());
    constexpr std::string_view expected =
        R"json({"api":{"host":"1.0","provider":"1.0"},"auth":{"methods":[]},"capabilities":["playback","search"],)json"
        R"json("displayName":"例/\u000f\n","entry":"dist/index.js","id":"example.provider","language":"typescript",)json"
        R"json("manifestVersion":1,"mode":"remote","permissions":{"localMedia":false,"network":{"hosts":["api.example.com:443"],"maxResponseBytes":1024,"methods":["GET"]}},)json"
        R"json("runtime":{"name":"quickjs-ng","version":"0.18.0"},"signer":{"keyId":"toneferry.release.2026"},"typeDefinitions":"toneferry-plugin-sdk-1","version":"1.0.0"})json";
    CHECK(*canonical == expected);
    CHECK(parsed->language == "typescript");
    CHECK(parsed->typeDefinitions == "toneferry-plugin-sdk-1");

    SECTION("a single leading UTF-8 BOM preserves the parsed manifest and signing bytes") {
        const auto marked       = std::string{"\xef\xbb\xbf"} + std::string{json};
        const auto parsedMarked = plugin::parseManifestJson(marked);
        REQUIRE(parsedMarked);
        CHECK(parsedMarked->id == parsed->id);
        CHECK(plugin::canonicalManifestJson(marked) == expected);
    }

    SECTION("JSON whitespace and Unicode escapes preserve signing bytes") {
        auto equivalent = std::string{json};
        equivalent.replace(equivalent.find(R"("methods": [])"), std::string_view{R"("methods": [])"}.size(),
                           R"("methods" : [  ])");
        equivalent.replace(equivalent.find("例"), std::string_view{"例"}.size(), R"(\u4f8b\uD83C\uDFB5)");
        auto expectedUnicode = std::string{expected};
        expectedUnicode.insert(expectedUnicode.find("例") + std::string_view{"例"}.size(), "🎵");
        REQUIRE(plugin::canonicalManifestJson(equivalent) == expectedUnicode);
    }

    auto       overflow = std::string{json};
    const auto digit    = overflow.find("1,");
    REQUIRE(digit != std::string::npos);
    overflow.replace(digit, 1, "4294967297");
    const auto overflowResult = plugin::parseManifestJson(overflow);
    REQUIRE_FALSE(overflowResult);
    CHECK(overflowResult.error().messageKey == "plugin.manifest_json_invalid");
    CHECK(overflowResult.error().safeDetails.at("reason") == "manifest_version_range");
    CHECK_FALSE(plugin::canonicalManifestJson(overflow));

    SECTION("out-of-policy uint64 sizes retain the network permission error") {
        auto oversized = std::string{json};
        oversized.replace(oversized.find("1024"), 4, "18446744073709551615");
        const auto result = plugin::parseManifestJson(oversized);
        REQUIRE_FALSE(result);
        CHECK(result.error().messageKey == "plugin.manifest_network_permission_invalid");
        CHECK_FALSE(plugin::canonicalManifestJson(oversized));
    }

    const auto reparsed = plugin::parseManifestJson(*canonical);
    REQUIRE(reparsed.has_value());
    CHECK(reparsed->id == parsed->id);
    CHECK(reparsed->capabilities == parsed->capabilities);
}

TEST_CASE("signed Manifest parser rejects ambiguous documents before canonicalization", "[plugin][manifest]") {
    std::string                     json = R"json({"manifestVersion":1,"id":"example.provider","version":"1.0.0",
        "displayName":"Example","mode":"local_only","runtime":{"name":"quickjs-ng","version":"0.18.0"},
        "api":{"host":"1.0","provider":"1.0"},"entry":"index.js","capabilities":["importLocal"],
        "permissions":{"localMedia":true},"signer":{"keyId":"toneferry.release.2026"}})json";
    std::optional<std::string_view> reason;
    SECTION("floating point notation cannot supply an integer field") {
        json.replace(json.find(":1"), 2, ":1.0");
        reason = "required_field";
    }
    SECTION("scientific notation cannot supply an integer field") {
        json.replace(json.find(":1"), 2, ":1e0");
        reason = "required_field";
    }
    SECTION("a negative integer cannot supply an unsigned field") {
        json.replace(json.find(":1"), 2, ":-1");
        reason = "required_field";
    }
    SECTION("a required object cannot be null") {
        const std::string_view signer = R"({"keyId":"toneferry.release.2026"})";
        json.replace(json.find(signer), signer.size(), "null");
        reason = "required_field";
    }
    SECTION("null has the wrong type for a permission flag") {
        json.replace(json.find("true"), 4, "null");
        reason = "local_media_permission";
    }
    SECTION("a non-object root has the wrong type") {
        json   = "[]";
        reason = "manifest_object";
    }
    SECTION("a malformed decimal is a syntax error") {
        reason = "json_parse";
        json.replace(json.find(":1"), 2, ":1.");
    }
    SECTION("a malformed exponent is a syntax error") {
        reason = "json_parse";
        json.replace(json.find(":1"), 2, ":1e+");
    }
    SECTION("a repeated BOM is a syntax error") { json.insert(0, "\xef\xbb\xbf\xef\xbb\xbf"); }
    SECTION("a BOM after whitespace is a syntax error") { json.insert(0, " \xef\xbb\xbf"); }
    SECTION("leading zero is rejected") { json.replace(json.find(":1"), 2, ":01"); }
    SECTION("whitespace cannot join two numbers") { json.replace(json.find(":1"), 2, ":0 1"); }
    SECTION("comments are rejected") { json.insert(1, "/*comment*/"); }
    SECTION("non-JSON whitespace is rejected") { json.insert(1, 1, '\v'); }
    SECTION("missing required key is rejected") {
        reason = "required_field";
        json.erase(1, std::string_view{R"("manifestVersion":1,)"}.size());
    }
    SECTION("invalid UTF-8 is rejected") { json.insert(json.find("Example"), 1, static_cast<char>(0xff)); }
    SECTION("an unpaired surrogate is rejected") { json.insert(json.find("Example"), R"(\uD800)"); }
    SECTION("an invalid escape is rejected") { json.insert(json.find("Example"), R"(\q)"); }
    SECTION("an unescaped control is rejected") { json.insert(json.find("Example"), 1, '\t'); }
    SECTION("an incomplete document is rejected") { json.pop_back(); }
    SECTION("a second top-level value is rejected") { json += " {}"; }
    SECTION("a Unicode-escaped duplicate key is still a duplicate") {
        json.insert(1, R"("manifest\u0056ersion":1,)");
        reason = "manifest_object";
    }
    SECTION("duplicate nested keys are rejected") {
        const auto start = json.find(R"("localMedia":true)");
        REQUIRE(start != std::string::npos);
        json.insert(start, R"("localMedia":false,)");
        reason = "permissions_object";
    }
    SECTION("duplicate runtime keys report the nested field error") {
        json.insert(json.find(R"("name":"quickjs-ng")"), R"("name":"quickjs-ng",)");
        reason = "nested_field";
    }
    SECTION("duplicate keys in a specific permission retain that permission's error") {
        json.insert(json.find(R"("localMedia":true)"), R"("storage":{"quotaBytes":1,"quotaBytes":2,"maxKeys":3},)");
        reason = "storage_permission_keys";
    }
    SECTION("a malformed value following a duplicate key is still a JSON syntax error") {
        json.insert(1, R"("id":"example.provider","id":,)");
        reason = "json_parse";
    }
    SECTION("unknown nested keys are rejected") {
        const auto start = json.find(R"("localMedia":true)");
        REQUIRE(start != std::string::npos);
        json.insert(start, R"("extra":false,)");
        reason = "permissions_object";
    }
    const auto parsed    = plugin::parseManifestJson(json);
    const auto canonical = plugin::canonicalManifestJson(json);
    REQUIRE_FALSE(parsed);
    REQUIRE_FALSE(canonical);
    if (reason) {
        CHECK(parsed.error().safeDetails.at("reason") == *reason);
        CHECK(canonical.error().safeDetails.at("reason") == *reason);
    }
}

TEST_CASE("manifest JSON parsing rejects duplicate fields and unsafe network permissions", "[plugin][manifest]") {
    constexpr std::string_view duplicate = R"json({
        "manifestVersion": 1,
        "manifestVersion": 1,
        "id": "example.provider",
        "version": "1.0.0",
        "displayName": "Example",
        "mode": "remote",
        "runtime": {"name": "quickjs-ng", "version": "0.18.0"},
        "api": {"host": "1.0", "provider": "1.0"},
        "entry": "index.js",
        "capabilities": ["playback"],
        "permissions": {"network": {"hosts": ["*"], "methods": ["TRACE"], "maxResponseBytes": 1024}, "localMedia": false},
        "signer": {"keyId": "toneferry.release.2026"}
    })json";

    const auto duplicateResult = plugin::parseManifestJson(duplicate);
    REQUIRE_FALSE(duplicateResult.has_value());
    CHECK(duplicateResult.error().messageKey == "plugin.manifest_json_invalid");

    constexpr std::string_view unsafe = R"json({
        "manifestVersion": 1,
        "id": "example.provider",
        "version": "1.0.0",
        "displayName": "Example",
        "mode": "remote",
        "runtime": {"name": "quickjs-ng", "version": "0.18.0"},
        "api": {"host": "1.0", "provider": "1.0"},
        "entry": "index.js",
        "capabilities": ["playback"],
        "permissions": {"network": {"hosts": ["*"], "methods": ["GET"], "maxResponseBytes": 1024}, "localMedia": false},
        "signer": {"keyId": "toneferry.release.2026"}
    })json";

    const auto unsafeResult = plugin::parseManifestJson(unsafe);
    REQUIRE_FALSE(unsafeResult.has_value());
    CHECK(unsafeResult.error().messageKey == "plugin.manifest_network_permission_invalid");
}

TEST_CASE("manifest validation requires network permission for remote capabilities", "[plugin][manifest]") {
    ProviderManifest manifest{
        .manifestVersion = 1,
        .id              = "example.provider",
        .version         = "1.0.0",
        .displayName     = "Example",
        .runtime         = {.name = "quickjs-ng", .version = "0.18.0"},
        .api             = {.host = "1.0", .provider = "1.0", .auth = std::nullopt},
        .entry           = "index.js",
        .authEntry       = std::nullopt,
        .capabilities    = {ProviderCapability::Playback},
        .permissions     = {.network = std::nullopt, .storage = std::nullopt, .account = std::nullopt},
        .signerKeyId     = "toneferry.release.2026",
    };

    const auto denied = plugin::validateManifest(manifest);
    REQUIRE_FALSE(denied.has_value());
    CHECK(denied.error().messageKey == "plugin.manifest_network_permission_missing");

    manifest.permissions.network =
        plugin::NetworkPermission{.hosts = {"api.example.com:443"}, .methods = {"GET"}, .maxResponseBytes = 1024};
    const auto allowed = plugin::validateManifest(manifest);
    CHECK(allowed.has_value());
    for (const auto* address :
         {"192.0.2.1:443", "192.0.2.1.:443", "[2001:db8::1]:443", "12345:443", "0xc0000201:443"}) {
        CAPTURE(address);
        manifest.permissions.network->hosts = {address};
        const auto deniedAddress            = plugin::validateManifest(manifest);
        REQUIRE_FALSE(deniedAddress);
        CHECK(deniedAddress.error().messageKey == "plugin.manifest_network_permission_invalid");
    }
    manifest.permissions.network->hosts = {"api2.example.com:443"};
    CHECK(plugin::validateManifest(manifest));
}

TEST_CASE("official local provider manifest requires the local media permission", "[plugin][manifest]") {
    const ProviderManifest manifest{
        .manifestVersion = 1,
        .id              = "toneferry.local-file",
        .version         = "1.0.0",
        .displayName     = "Local files",
        .mode            = ProviderMode::LocalOnly,
        .runtime         = {.name = "quickjs-ng", .version = "0.18.0"},
        .api             = {.host = "1.0", .provider = "1.0", .auth = std::nullopt},
        .entry           = "index.js",
        .authEntry       = std::nullopt,
        .capabilities = {ProviderCapability::ImportLocal, ProviderCapability::Search, ProviderCapability::TrackDetail,
                            ProviderCapability::Playback},
        .permissions  = {.localMedia = true},
        .signerKeyId  = "toneferry.release.2026",
    };

    CHECK(plugin::validateManifest(manifest).has_value());

    auto invalid                   = manifest;
    invalid.permissions.localMedia = false;
    const auto result              = plugin::validateManifest(invalid);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().messageKey == "plugin.manifest_local_media_permission_missing");

    auto localWithNetwork = manifest;
    localWithNetwork.permissions.network =
        plugin::NetworkPermission{.hosts = {"api.example.com:443"}, .methods = {"GET"}, .maxResponseBytes = 1024};
    const auto networkResult = plugin::validateManifest(localWithNetwork);
    REQUIRE_FALSE(networkResult.has_value());
    CHECK(networkResult.error().messageKey == "plugin.manifest_network_permission_unexpected");
}

TEST_CASE("manifest validation keeps auth entry and capability in sync", "[plugin][manifest]") {
    ProviderManifest manifest{
        .manifestVersion = 1,
        .id              = "toneferry.local-file",
        .version         = "1.0.0",
        .displayName     = "Local files",
        .mode            = ProviderMode::LocalOnly,
        .runtime         = {.name = "quickjs-ng", .version = "0.18.0"},
        .api             = {.host = "1.0", .provider = "1.0", .auth = std::nullopt},
        .entry           = "index.js",
        .authEntry       = std::string{"auth.js"},
        .capabilities    = {ProviderCapability::ImportLocal},
        .permissions     = {.localMedia = true},
        .signerKeyId     = "toneferry.release.2026",
    };

    const auto result = plugin::validateManifest(manifest);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().messageKey == "plugin.manifest_auth_entry_capability_mismatch");
}

TEST_CASE("manifest validation requires runtime, API, and signer metadata", "[plugin][manifest]") {
    ProviderManifest manifest{
        .manifestVersion = 1,
        .id              = "toneferry.local-file",
        .version         = "1.0.0",
        .displayName     = "Local files",
        .mode            = ProviderMode::LocalOnly,
        .runtime         = {.name = "quickjs-ng", .version = "0.18.0"},
        .api             = {.host = "1.0", .provider = "1.0", .auth = std::nullopt},
        .entry           = "index.js",
        .authEntry       = std::nullopt,
        .capabilities    = {ProviderCapability::ImportLocal},
        .permissions     = {.localMedia = true},
        .signerKeyId     = "toneferry.release.2026",
    };

    manifest.runtime.name.clear();
    auto result = plugin::validateManifest(manifest);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().messageKey == "plugin.manifest_required_field_missing");

    manifest.runtime.name = "quickjs-ng";
    manifest.capabilities.push_back(ProviderCapability::ImportLocal);
    result = plugin::validateManifest(manifest);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().messageKey == "plugin.manifest_duplicate_capability");

    manifest.capabilities = {ProviderCapability::ImportLocal};
    manifest.version      = "1.0";
    result                = plugin::validateManifest(manifest);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().messageKey == "plugin.manifest_version_invalid");

    manifest.version = "01.2.3";
    result           = plugin::validateManifest(manifest);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().messageKey == "plugin.manifest_version_invalid");

    manifest.version = "1.0.0-01";
    result           = plugin::validateManifest(manifest);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().messageKey == "plugin.manifest_version_invalid");

    manifest.version      = "1.0.0";
    manifest.runtime.name = "node";
    result                = plugin::validateManifest(manifest);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().messageKey == "plugin.runtime_unsupported");

    manifest.runtime.name = "quickjs-ng";
    manifest.id           = "../invalid";
    result                = plugin::validateManifest(manifest);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().messageKey == "plugin.manifest_identifier_invalid");
}

TEST_CASE("manifest validation accepts nested bundle paths", "[plugin][manifest]") {
    const ProviderManifest manifest{
        .manifestVersion = 1,
        .id              = "toneferry.local-file",
        .version         = "1.0.0",
        .displayName     = "Local files",
        .mode            = ProviderMode::Hybrid,
        .runtime         = {.name = "quickjs-ng", .version = "0.18.0"},
        .api             = {.host = "1.0", .provider = "1.0", .auth = std::string{"1.0"}},
        .entry           = "dist/index.js",
        .authEntry       = std::string{"dist/auth.js"},
        .capabilities    = {ProviderCapability::ImportLocal, ProviderCapability::Auth},
        .permissions     = {.network    = plugin::NetworkPermission{.hosts            = {"api.example.com:443"},
                                                                    .methods          = {"GET"},
                                                                    .maxResponseBytes = 1024},
                            .account    = plugin::AccountPermission{.profile = true},
                            .localMedia = true},
        .signerKeyId     = "toneferry.release.2026",
    };

    CHECK(plugin::validateManifest(manifest).has_value());
}

TEST_CASE("manifest validation rejects unsafe bundle paths", "[plugin][manifest]") {
    ProviderManifest manifest{
        .manifestVersion = 1,
        .id              = "toneferry.local-file",
        .version         = "1.0.0",
        .displayName     = "Local files",
        .mode            = ProviderMode::LocalOnly,
        .runtime         = {.name = "quickjs-ng", .version = "0.18.0"},
        .api             = {.host = "1.0", .provider = "1.0", .auth = std::nullopt},
        .entry           = "index.js",
        .authEntry       = std::string{"../auth.js"},
        .capabilities    = {ProviderCapability::ImportLocal, ProviderCapability::Auth},
        .permissions     = {.localMedia = true},
        .signerKeyId     = "toneferry.release.2026",
    };

    SECTION("auth entry traversal is rejected") {
        const auto result = plugin::validateManifest(manifest);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().messageKey == "plugin.manifest_auth_entry_invalid");
    }

    SECTION("entry traversal is rejected") {
        manifest.entry = "dist/../../index.js";
        manifest.authEntry.reset();
        manifest.capabilities = {ProviderCapability::ImportLocal};
        const auto result     = plugin::validateManifest(manifest);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().messageKey == "plugin.manifest_entry_invalid");
    }

    SECTION("platform-specific separators are rejected") {
        manifest.entry = R"(dist\index.js)";
        manifest.authEntry.reset();
        manifest.capabilities = {ProviderCapability::ImportLocal};
        const auto result     = plugin::validateManifest(manifest);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().messageKey == "plugin.manifest_entry_invalid");
    }
}

}  // namespace
