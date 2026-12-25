#include <catch2/catch_test_macros.hpp>

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;
import ToneFerry.Test.MockByteStream;
import ToneFerry.Test.VirtualClock;

namespace
{

using namespace tone_ferry::core;
using plugin::ProviderCapability;
using plugin::ProviderManifest;
using plugin::ProviderMode;

TEST_CASE("storage JSON is checked independently at the host boundary", "[plugin][storage-json]")
{
    for (const auto json : {"null", "false", "-2.5e+3", R"([1,{"kind":"ordinary","note":"Cookie"}])"})
    {
        CAPTURE(json);
        CHECK(plugin::storage_json_allowed(json));
    }
    for (const auto json : {"", "00", "1.", "1 2", "[true,]", R"({"v":0,"v":1})",
                            R"([{"nested":{"\u0074ype":"SecretHandle"}}])", R"({"$TYPE":"cOoKiE"})"})
    {
        CAPTURE(json);
        CHECK_FALSE(plugin::storage_json_allowed(json));
    }
    const std::string atLimit{std::string(64, '[') + "0" + std::string(64, ']')};
    CHECK(plugin::storage_json_allowed(atLimit));
    CHECK_FALSE(plugin::storage_json_allowed("[" + atLimit + "]"));
}

TEST_CASE("byte stream read results enforce progress and buffer invariants", "[plugin][stream]")
{
    CHECK(audio::ReadResult{.bytes_ = 1, .status_ = audio::ReadStatus::Progress}.is_valid_for(4));
    CHECK_FALSE(audio::ReadResult{.bytes_ = 0, .status_ = audio::ReadStatus::Progress}.is_valid_for(4));
    CHECK(audio::ReadResult{.bytes_ = 0, .status_ = audio::ReadStatus::WouldBlock}.is_valid_for(4));
    CHECK_FALSE(audio::ReadResult{.bytes_ = 1, .status_ = audio::ReadStatus::WouldBlock}.is_valid_for(4));
    CHECK(audio::ReadResult{.bytes_ = 0, .status_ = audio::ReadStatus::EndOfStream}.is_valid_for(4));
    CHECK_FALSE(audio::ReadResult{.bytes_ = 5, .status_ = audio::ReadStatus::Progress}.is_valid_for(4));
}

TEST_CASE("validated byte stream reads reject invalid adapter results", "[plugin][stream]")
{
    struct InvalidStream final : audio::IByteStream
    {
        domain::Result<audio::ReadResult> read_raw(std::span<std::byte>) override
        {
            return audio::ReadResult{.bytes_ = 0, .status_ = audio::ReadStatus::Progress};
        }

        domain::Result<audio::SeekResult> seek(audio::SeekTarget) override
        {
            return audio::SeekResult{};
        }

        audio::StreamCapabilities capabilities() const noexcept override
        {
            return {};
        }

        domain::Result<void> cancel() override
        {
            return {};
        }
    } stream;

    std::array<std::byte, 4> buffer{};
    const auto               result = audio::read_validated(stream, buffer);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().messageKey_ == "stream.invalid_read_result");
}

class HostProbe final : public plugin::LocalMediaHost
{
public:
    enum class Authorization
    {
        Staged,
        Active,
        CleanupPending,
        Revoked
    };

    struct StoredAsset
    {
        plugin::LocalMediaDescription description_;
        domain::ProviderId            owner_;
        Authorization                 authorization_   = Authorization::Staged;
        bool                          identityMatches_ = true;
    };

    using Assets = std::vector<StoredAsset>;

    explicit HostProbe(std::shared_ptr<Assets>           saved = std::make_shared<Assets>(),
                       plugin::LocalMediaCapabilityStore store = plugin::LocalMediaCapabilityStore{})
        : LocalMediaHost([this]() noexcept { return clock_.now(); }, std::move(store)), saved_(std::move(saved)),
          assets_(*saved_)
    {
    }

    tone_ferry::test::VirtualClock clock_;

private:
    std::shared_ptr<Assets> saved_;

public:
    Assets&               assets_;
    bool                  failActivation_                = false;
    bool                  unknownActivationBeforeCommit_ = false;
    bool                  unknownActivationAfterCommit_  = false;
    unsigned              activationCalls_               = 0;
    bool                  advanceDuringAuthorize_        = false;
    bool                  failRollback_                  = false;
    unsigned              rollbackCalls_                 = 0;
    bool                  failRevoke_                    = false;
    bool                  failPersistBeforeCommit_       = false;
    bool                  failPersistAfterCommit_        = false;
    bool                  failRevocationRead_            = false;
    unsigned              revokeCalls_                   = 0;
    unsigned              destroyedStreams_              = 0;
    unsigned              openStreamCalls_{};
    std::function<void()> afterOpen_;
    std::function<void()> afterDescribe_;
    std::function<void()> afterActivation_;
    std::function<void()> afterRevocationRead_;
    unsigned              persistCalls_ = 0;

private:
    class ProbeStream final : public audio::test::MockByteStream
    {
    public:
        ProbeStream(std::byte value, unsigned& destroyed) : MockByteStream({value}), destroyed_(destroyed)
        {
        }

        ~ProbeStream() override
        {
            ++destroyed_;
        }

    private:
        unsigned& destroyed_;
    };

    domain::Result<plugin::LocalMediaDescription>
    do_prepare_authorization(const plugin::LocalFileSelection& selection,
                             const domain::OperationContext&   context) override
    {
        plugin::LocalMediaDescription description{
            .asset_       = domain::LocalAssetId{domain::Uuid::random_v4()},
            .displayName_ = selection.displayName_,
            .mediaType_   = "audio/flac",
        };
        assets_.emplace_back(std::move(description), *context.provider_);
        if (advanceDuringAuthorize_)
        {
            clock_.advance_by(std::chrono::seconds{1});
        }
        return assets_.back().description_;
    }

    domain::Result<void> do_activate_authorization(domain::LocalAssetId            id,
                                                   const domain::OperationContext& context) override
    {
        ++activationCalls_;
        const auto unconfirmed = [&] {
            return std::unexpected(domain::ServiceError{
                .code_        = domain::ErrorCode::OutcomeUnknown,
                .messageKey_  = "test.activation_unconfirmed",
                .provider_    = context.provider_,
                .operation_   = context.operationId_,
                .safeDetails_ = {{"reason", "acknowledgement_lost"}},
            });
        };
        for (auto& asset : assets_)
        {
            if (asset.description_.asset_ == id && asset.owner_ == *context.provider_ &&
                asset.authorization_ == Authorization::Staged && !failActivation_)
            {
                if (unknownActivationBeforeCommit_)
                {
                    return unconfirmed();
                }
                asset.authorization_ = Authorization::Active;
                if (afterActivation_)
                {
                    afterActivation_();
                }
                if (unknownActivationAfterCommit_)
                {
                    return unconfirmed();
                }
                return {};
            }
        }
        return std::unexpected(domain::ServiceError{
            .code_ = domain::ErrorCode::StorageFailure, .messageKey_ = "test.activation_failed", .safeDetails_ = {}});
    }

    domain::Result<void> do_rollback_authorize(const plugin::LocalMediaDescription& description,
                                               const domain::OperationContext&) override
    {
        ++rollbackCalls_;
        if (failRollback_)
        {
            return std::unexpected(domain::ServiceError{.messageKey_ = "test.rollback_failed", .safeDetails_ = {}});
        }
        forget(description.asset_);
        return {};
    }

    domain::Result<void> do_check_authorization(domain::LocalAssetId            id,
                                                const domain::OperationContext& context) override
    {
        for (const auto& asset : assets_)
        {
            if (asset.description_.asset_ == id)
            {
                if (asset.owner_ != *context.provider_ || asset.authorization_ != Authorization::Active)
                {
                    return std::unexpected(domain::ServiceError{.code_        = domain::ErrorCode::Forbidden,
                                                                .messageKey_  = "test.not_authorized",
                                                                .safeDetails_ = {}});
                }
                if (!asset.identityMatches_)
                {
                    return std::unexpected(domain::ServiceError{.code_        = domain::ErrorCode::NotFound,
                                                                .messageKey_  = "test.file_unavailable",
                                                                .safeDetails_ = {}});
                }
                return {};
            }
        }
        return std::unexpected(domain::ServiceError{
            .code_ = domain::ErrorCode::NotFound, .messageKey_ = "test.not_found", .safeDetails_ = {}});
    }

    domain::Result<plugin::LocalMediaDescription> do_describe(domain::LocalAssetId            id,
                                                              const domain::OperationContext& context) override
    {
        const auto authorized = do_check_authorization(id, context);
        if (!authorized)
        {
            return std::unexpected(authorized.error());
        }
        for (const auto& asset : assets_)
        {
            if (asset.description_.asset_ == id)
            {
                auto result = asset.description_;
                if (afterDescribe_)
                {
                    afterDescribe_();
                }
                return result;
            }
        }
        return std::unexpected(domain::ServiceError{
            .code_ = domain::ErrorCode::NotFound, .messageKey_ = "test.not_found", .safeDetails_ = {}});
    }

    domain::Result<ByteStream> do_open_stream(domain::LocalAssetId id, const domain::OperationContext& context) override
    {
        ++openStreamCalls_;
        const auto description = do_describe(id, context);
        if (!description)
        {
            return std::unexpected(description.error());
        }
        auto stream =
            std::make_unique<ProbeStream>(static_cast<std::byte>(description->displayName_.front()), destroyedStreams_);
        if (afterOpen_)
        {
            afterOpen_();
        }
        return stream;
    }

    domain::Result<void> do_persist_revocation(domain::LocalAssetId            id,
                                               const domain::OperationContext& context) override
    {
        ++persistCalls_;
        for (auto& asset : assets_)
        {
            if (asset.description_.asset_ != id)
            {
                continue;
            }
            if (asset.owner_ != *context.provider_)
            {
                return std::unexpected(domain::ServiceError{
                    .code_ = domain::ErrorCode::Forbidden, .messageKey_ = "test.not_owner", .safeDetails_ = {}});
            }
            if (!failPersistBeforeCommit_ &&
                (asset.authorization_ == Authorization::Active || asset.authorization_ == Authorization::Staged))
            {
                asset.authorization_ = Authorization::CleanupPending;
            }
            if (failPersistBeforeCommit_ || failPersistAfterCommit_)
            {
                return std::unexpected(domain::ServiceError{.code_        = domain::ErrorCode::StorageFailure,
                                                            .messageKey_  = "test.persist_failed",
                                                            .safeDetails_ = {}});
            }
            return {};
        }
        return std::unexpected(domain::ServiceError{
            .code_ = domain::ErrorCode::NotFound, .messageKey_ = "test.not_found", .safeDetails_ = {}});
    }

    domain::Result<bool> do_is_revocation_persisted(domain::LocalAssetId            id,
                                                    const domain::OperationContext& context) override
    {
        if (failRevocationRead_)
        {
            return std::unexpected(domain::ServiceError{
                .code_ = domain::ErrorCode::StorageFailure, .messageKey_ = "test.read_failed", .safeDetails_ = {}});
        }
        for (const auto& asset : assets_)
        {
            if (asset.description_.asset_ != id)
            {
                continue;
            }
            if (asset.owner_ != *context.provider_)
            {
                return std::unexpected(domain::ServiceError{
                    .code_ = domain::ErrorCode::Forbidden, .messageKey_ = "test.not_owner", .safeDetails_ = {}});
            }
            const bool persisted =
                asset.authorization_ == Authorization::CleanupPending || asset.authorization_ == Authorization::Revoked;
            if (afterRevocationRead_)
            {
                afterRevocationRead_();
            }
            return persisted;
        }
        return std::unexpected(domain::ServiceError{
            .code_ = domain::ErrorCode::NotFound, .messageKey_ = "test.not_found", .safeDetails_ = {}});
    }

    domain::Result<void> do_cleanup_revoked_asset(domain::LocalAssetId id, const domain::OperationContext&) override
    {
        ++revokeCalls_;
        if (failRevoke_)
        {
            return std::unexpected(domain::ServiceError{
                .code_ = domain::ErrorCode::OutcomeUnknown, .messageKey_ = "test.revoke_failed", .safeDetails_ = {}});
        }
        for (auto& asset : assets_)
        {
            if (asset.description_.asset_ == id && (asset.authorization_ == Authorization::CleanupPending ||
                                                    asset.authorization_ == Authorization::Revoked))
            {
                asset.authorization_ = Authorization::Revoked;
                return {};
            }
        }
        return std::unexpected(domain::ServiceError{
            .code_ = domain::ErrorCode::InvalidState, .messageKey_ = "test.not_persisted", .safeDetails_ = {}});
    }

    void forget(domain::LocalAssetId id)
    {
        std::erase_if(assets_, [&](const auto& asset) { return asset.description_.asset_ == id; });
    }
};

domain::OperationContext host_context(domain::SteadyTimePoint deadline = domain::SteadyTimePoint::max())
{
    return {
        .operationId_        = domain::OperationId{domain::Uuid::random_v4()},
        .playbackSessionId_  = domain::PlaybackSessionId{domain::Uuid::random_v4()},
        .playbackGeneration_ = 3,
        .deadline_           = deadline,
        .cancellation_       = {},
        .retryBudget_        = {},
        .provider_           = domain::ProviderId{"toneferry.local-file"},
    };
}

TEST_CASE("provider registry routes only to the requested active capability", "[plugin][provider-registry]")
{
    struct Probe : plugin::IProviderSession
    {
        domain::ProviderId              id_;
        std::vector<ProviderCapability> capabilities_;
        unsigned                        calls_{};

        Probe(domain::ProviderId id, std::vector<ProviderCapability> capabilities)
            : id_{std::move(id)}, capabilities_{std::move(capabilities)}
        {
        }

        const domain::ProviderId& provider_id() const noexcept override
        {
            return id_;
        }

        std::span<const ProviderCapability> capabilities() const noexcept override
        {
            return capabilities_;
        }

        domain::Result<void>
        search(const domain::OperationContext&,
               const std::function<domain::Result<void>(const domain::OperationContext&)>&) override
        {
            FAIL("local probe does not declare search");
            return {};
        }

        bool channel_open() const noexcept override
        {
            return true;
        }

        domain::Result<void> shutdown(const domain::OperationContext&) override
        {
            return {};
        }
    };

    struct Anonymous final : Probe
    {
        using Probe::Probe;

        domain::Result<void>
        search(const domain::OperationContext&                                             context,
               const std::function<domain::Result<void>(const domain::OperationContext&)>& loader) override
        {
            ++calls_;
            return loader(context);
        }
    };

    auto                     context{host_context()};
    const auto               local{*context.provider_};
    const domain::ProviderId remote{"fixture.anonymous"};
    auto                     first{std::make_unique<Probe>(local, std::vector{ProviderCapability::Playback})};
    std::unique_ptr<Probe>   second{
        std::make_unique<Anonymous>(remote, std::vector{ProviderCapability::Search, ProviderCapability::Playback})};
    plugin::ProviderRegistry registry;
    SECTION("local registered first")
    {
    }
    SECTION("remote registered first")
    {
        std::swap(first, second);
    }
    REQUIRE(registry.activate(std::move(first)));
    REQUIRE(registry.activate(std::move(second)));
    const auto dispatch{[&](ProviderCapability capability) {
        return registry.select(context, capability).transform([](plugin::ProviderSelection selected) {
            ++dynamic_cast<Probe&>(selected.session_).calls_;
            return selected.session_.provider_id();
        });
    }};
    const auto duplicate{registry.activate(std::make_unique<Probe>(local, std::vector{ProviderCapability::Search}))};
    REQUIRE_FALSE(duplicate);
    CHECK(duplicate.error().code_ == domain::ErrorCode::Conflict);
    const auto unsupported{dispatch(ProviderCapability::Search)};
    REQUIRE_FALSE(unsupported);
    CHECK(unsupported.error().code_ == domain::ErrorCode::Unsupported);
    CHECK(unsupported.error().provider_ == local);
    CHECK(unsupported.error().operation_ == context.operationId_);
    REQUIRE(dispatch(ProviderCapability::Playback) == local);
    const auto original{registry.select(context, ProviderCapability::Playback)};
    REQUIRE(original);
    context.provider_ = remote;
    auto page{registry.select(context, ProviderCapability::Search)};
    REQUIRE(page);
    auto       stale{page->generation_};
    const auto wrong{registry.select(context, ProviderCapability::Playback, &original->generation_)};
    REQUIRE_FALSE(wrong);
    CHECK(wrong.error().code_ == domain::ErrorCode::Cancelled);
    std::string published;
    const auto  load{[&](const auto& request) -> domain::Result<void> {
        CHECK(request.provider_ == remote);
        return {};
    }};
    REQUIRE(page->session_.search(context, load));
    REQUIRE(dispatch(ProviderCapability::Playback) == remote);

    auto retired{registry.remove(remote)};
    REQUIRE(retired);
    CHECK(dynamic_cast<Probe&>(*retired).calls_ == 2);
    CHECK_FALSE(stale.active());
    CHECK(original->generation_.active());
    CHECK_FALSE(registry.remove(remote));
    const auto unavailable{dispatch(ProviderCapability::Playback)};
    REQUIRE_FALSE(unavailable);
    CHECK(unavailable.error().code_ == domain::ErrorCode::ProviderUnavailable);
    REQUIRE(registry.activate(
        std::make_unique<Anonymous>(remote, std::vector{ProviderCapability::Search, ProviderCapability::Playback})));
    const auto replacement{registry.select(context, ProviderCapability::Search)};
    REQUIRE(replacement);
    REQUIRE(replacement->session_.search(context, load));
    /* en: Deliver the old page last while the removed session is still alive.
       zh_CN: 保持移除的旧会话存活，最后交付其旧页面。 */
    const auto publish{[&](const plugin::ProviderGeneration& source, std::string_view value) {
        if (source.active())
            published = value;
    }};
    publish(replacement->generation_, "new");
    publish(stale, "old");
    CHECK(published == "new");
    const auto obsolete{registry.select(context, ProviderCapability::Playback, &stale)};
    REQUIRE_FALSE(obsolete);
    CHECK(obsolete.error().code_ == domain::ErrorCode::Cancelled);
    REQUIRE(registry.select(context, ProviderCapability::Playback, &replacement->generation_));
    context.provider_.reset();
    const auto missing{dispatch(ProviderCapability::Playback)};
    REQUIRE_FALSE(missing);
    CHECK(missing.error().code_ == domain::ErrorCode::InvalidArgument);
    context.provider_ = local;
    REQUIRE(dispatch(ProviderCapability::Playback) == local);
    context.cancellation_.cancel();
    const auto cancelled{dispatch(ProviderCapability::Playback)};
    REQUIRE_FALSE(cancelled);
    CHECK(cancelled.error().code_ == domain::ErrorCode::Cancelled);
    auto remaining{registry.remove(local)};
    REQUIRE(remaining);
    CHECK(dynamic_cast<Probe&>(*remaining).calls_ == 2);
}

TEST_CASE("LocalMediaHost routes each validated reference to its own asset", "[plugin][local-media]")
{
    HostProbe  host;
    const auto context = host_context();
    const auto a       = host.authorize({.path_ = "a.flac", .displayName_ = "a"}, context);
    const auto b       = host.authorize({.path_ = "b.flac", .displayName_ = "b"}, context);
    REQUIRE(a);
    REQUIRE(b);
    for (const auto* grant : {&*a, &*b})
    {
        const auto description = host.describe(grant->assetRef_, context);
        REQUIRE(description);
        CHECK(description->asset_ == grant->asset_);
        CHECK(description->displayName_ == grant->description_.displayName_);
        const auto playback = host.create_playback_ref(grant->assetRef_, context);
        REQUIRE(playback);
        const auto stream = host.open_stream(*playback, context);
        REQUIRE(stream);
        REQUIRE(*stream);
        std::array<std::byte, 1> data{};
        const auto               read = (*stream)->read(data);
        REQUIRE(read);
        CHECK(read->bytes_ == 1);
        CHECK(data.front() == static_cast<std::byte>(grant->description_.displayName_.front()));
    }
    REQUIRE(host.openStreamCalls_ == 2);
    const auto playback = host.create_playback_ref(a->assetRef_, context);
    REQUIRE(playback);
    /* 保留操作、会话和代次，只改变 Provider，单独验证引用的归属检查。 */
    auto unrelatedProvider{context};
    unrelatedProvider.provider_ = domain::ProviderId{"other.provider"};
    const auto foreignStream{host.open_stream(*playback, unrelatedProvider)};
    REQUIRE_FALSE(foreignStream);
    CHECK(foreignStream.error().code_ == domain::ErrorCode::Forbidden);
    CHECK(foreignStream.error().messageKey_ == "local_media.reference_forbidden");
    CHECK(host.openStreamCalls_ == 2);
    REQUIRE(host.revoke(a->assetRef_, context));
    CHECK_FALSE(host.describe(a->assetRef_, context));
    CHECK_FALSE(host.open_stream(*playback, context));
    CHECK(host.openStreamCalls_ == 2);
    CHECK(host.describe(b->assetRef_, context));
}

TEST_CASE("LocalMediaHost issues new references from saved authorization", "[plugin][local-media]")
{
    HostProbe  host;
    const auto import  = host_context(host.clock_.now() + std::chrono::seconds{1});
    const auto granted = host.authorize({.path_ = "a.flac", .displayName_ = "a"}, import);
    REQUIRE(granted);
    host.clock_.advance_by(std::chrono::seconds{2});
    const auto play = host_context();
    CHECK_FALSE(host.create_playback_ref(granted->assetRef_, play));
    auto other        = play;
    other.provider_   = domain::ProviderId{"other.provider"};
    const auto denied = host.reissue_asset_ref(granted->asset_, other);
    REQUIRE_FALSE(denied);
    CHECK(denied.error().code_ == domain::ErrorCode::Forbidden);

    const auto fresh = host.reissue_asset_ref(granted->asset_, play);
    REQUIRE(fresh);
    CHECK(*fresh != granted->assetRef_);
    CHECK(host.assets_.size() == 1);
    const auto playback = host.create_playback_ref(*fresh, play);
    REQUIRE(playback);
    CHECK(host.open_stream(*playback, play));
}

TEST_CASE("LocalMediaHost does not hand off streams after an operation becomes invalid", "[plugin][local-media]")
{
    HostProbe  host;
    const auto context = host_context(host.clock_.now() + std::chrono::seconds{1});
    const auto grant   = host.authorize({.path_ = "a.flac", .displayName_ = "a"}, context);
    REQUIRE(grant);
    const auto playback = host.create_playback_ref(grant->assetRef_, context);
    REQUIRE(playback);
    auto expected = domain::ErrorCode::Cancelled;
    SECTION("cancellation during file I/O")
    {
        host.afterOpen_ = [&] { context.cancellation_.cancel(); };
    }
    SECTION("deadline during file I/O")
    {
        expected        = domain::ErrorCode::DeadlineExceeded;
        host.afterOpen_ = [&] { host.clock_.advance_to(context.deadline_); };
    }
    SECTION("revocation while file I/O is outstanding")
    {
        expected        = domain::ErrorCode::Forbidden;
        host.afterOpen_ = [&] {
            domain::Result<void> revoked;
            std::jthread         revoker([&] { revoked = host.revoke(grant->assetRef_, context); });
            revoker.join();
            REQUIRE(revoked);
        };
    }
    const auto stream = host.open_stream(*playback, context);
    REQUIRE_FALSE(stream);
    if (expected == domain::ErrorCode::Forbidden)
    {
        /* 清理可能已删除撤销的引用，因此也允许返回 NotFound。 */
        CHECK((stream.error().code_ == expected || stream.error().code_ == domain::ErrorCode::NotFound));
    }
    else
    {
        CHECK(stream.error().code_ == expected);
    }
    CHECK(host.destroyedStreams_ == 1);
}

TEST_CASE("LocalMediaHost retries failed revocation without reactivating references", "[plugin][local-media]")
{
    HostProbe  host;
    const auto context = host_context(host.clock_.now() + std::chrono::seconds{1});
    const auto grant   = host.authorize({.path_ = "a.flac", .displayName_ = "a"}, context);
    REQUIRE(grant);
    const auto next    = host_context();
    const auto sibling = host.reissue_asset_ref(grant->asset_, next);
    REQUIRE(sibling);
    const auto siblingPlayback = host.create_playback_ref(*sibling, next);
    REQUIRE(siblingPlayback);
    host.failRevoke_  = true;
    const auto failed = host.revoke(grant->assetRef_, context);
    REQUIRE_FALSE(failed);
    CHECK(failed.error().code_ == domain::ErrorCode::StorageFailure);
    CHECK(failed.error().messageKey_ == "local_media.revoked_cleanup_pending");
    CHECK(failed.error().retryable_);
    CHECK(host.revokeCalls_ == 1);
    CHECK_FALSE(host.describe(grant->assetRef_, context));
    CHECK_FALSE(host.open_stream(*siblingPlayback, next));
    const auto renewal = host.reissue_asset_ref(grant->asset_, next);
    REQUIRE_FALSE(renewal);
    CHECK(renewal.error().code_ == domain::ErrorCode::Forbidden);

    host.clock_.advance_to(context.deadline_);
    auto other      = next;
    other.provider_ = domain::ProviderId{"other.provider"};
    CHECK_FALSE(host.revoke(grant->assetRef_, other));
    CHECK(host.revokeCalls_ == 1);
    host.failRevoke_              = false;
    host.failPersistBeforeCommit_ = true; /* 保留的重试别名已记录拒绝状态持久化。 */
    REQUIRE(host.revoke(grant->assetRef_, next));
    CHECK(host.revokeCalls_ == 2);
    CHECK(host.assets_.front().authorization_ == HostProbe::Authorization::Revoked);
    CHECK_FALSE(host.reissue_asset_ref(grant->asset_, next));
    CHECK_FALSE(host.revoke(grant->assetRef_, next));
    CHECK(host.revokeCalls_ == 2);
}

TEST_CASE("trusted Core can revoke an unavailable asset after its reference expires", "[plugin][local-media]")
{
    HostProbe  host;
    const auto initial = host_context(host.clock_.now() + std::chrono::seconds{1});
    const auto grant   = host.authorize({.path_ = "a.flac", .displayName_ = "a"}, initial);
    REQUIRE(grant);
    host.assets_.front().identityMatches_ = false;
    host.clock_.advance_to(initial.deadline_);
    const auto management = host_context();
    CHECK_FALSE(host.reissue_asset_ref(grant->asset_, management));
    auto other        = management;
    other.provider_   = domain::ProviderId{"other.provider"};
    const auto denied = host.revoke_asset(grant->asset_, other);
    REQUIRE_FALSE(denied);
    CHECK(denied.error().code_ == domain::ErrorCode::Forbidden);
    CHECK(host.assets_.front().authorization_ == HostProbe::Authorization::Active);
    REQUIRE(host.revoke_asset(grant->asset_, management));
    CHECK(host.assets_.front().authorization_ == HostProbe::Authorization::Revoked);
}

TEST_CASE("stable-ID cleanup retries do not repeat a committed denial write", "[plugin][local-media]")
{
    HostProbe  host;
    const auto context = host_context();
    const auto grant   = host.authorize({.path_ = "a.flac", .displayName_ = "a"}, context);
    REQUIRE(grant);
    const auto playback = host.create_playback_ref(grant->assetRef_, context);
    REQUIRE(playback);
    host.failRevoke_ = true;
    const auto first = host.revoke_asset(grant->asset_, context);
    REQUIRE_FALSE(first);
    CHECK(first.error().messageKey_ == "local_media.revoked_cleanup_pending");
    REQUIRE(host.persistCalls_ == 1);
    CHECK(host.revokeCalls_ == 1);

    host.failPersistBeforeCommit_         = true;
    host.assets_.front().identityMatches_ = false;
    auto other                            = host_context();
    other.provider_                       = domain::ProviderId{"other.provider"};
    const auto denied                     = host.revoke_asset(grant->asset_, other);
    REQUIRE_FALSE(denied);
    CHECK(denied.error().code_ == domain::ErrorCode::Forbidden);
    CHECK(host.persistCalls_ == 1);
    CHECK(host.revokeCalls_ == 1);

    const auto pending = host.revoke_asset(grant->asset_, host_context());
    REQUIRE_FALSE(pending);
    CHECK(pending.error().messageKey_ == "local_media.revoked_cleanup_pending");
    CHECK(host.persistCalls_ == 1);
    CHECK(host.revokeCalls_ == 2);
    host.failRevoke_ = false;
    REQUIRE(host.revoke_asset(grant->asset_, host_context()));
    CHECK(host.persistCalls_ == 1);
    CHECK(host.revokeCalls_ == 3);
    CHECK_FALSE(host.describe(grant->assetRef_, context));
    CHECK_FALSE(host.open_stream(*playback, context));
    CHECK_FALSE(host.reissue_asset_ref(grant->asset_, host_context()));
}

TEST_CASE("revocation checks saved denial before starting a persistence write", "[plugin][local-media]")
{
    HostProbe  host;
    const auto context = host_context(host.clock_.now() + std::chrono::seconds{1});
    const auto grant   = host.authorize({.path_ = "a.flac", .displayName_ = "a"}, context);
    REQUIRE(grant);
    SECTION("a saved-state read fails")
    {
        host.failRevocationRead_ = true;
    }
    SECTION("cancellation during the read")
    {
        host.afterRevocationRead_ = [&] { context.cancellation_.cancel(); };
    }
    SECTION("deadline during the read")
    {
        host.afterRevocationRead_ = [&] { host.clock_.advance_to(context.deadline_); };
    }
    const auto result = host.revoke_asset(grant->asset_, context);
    REQUIRE_FALSE(result);
    CHECK(result.error().messageKey_ == "local_media.revocation_not_confirmed");
    CHECK(host.persistCalls_ == 0);
    CHECK(host.revokeCalls_ == 0);
    REQUIRE(host.assets_.front().authorization_ == HostProbe::Authorization::Active);
    CHECK_FALSE(host.reissue_asset_ref(grant->asset_, host_context()));

    host.failRevocationRead_  = false;
    host.afterRevocationRead_ = {};
    REQUIRE(host.revoke_asset(grant->asset_, host_context()));
    CHECK(host.assets_.front().authorization_ == HostProbe::Authorization::Revoked);
    CHECK(host.persistCalls_ == 1);
    CHECK(host.revokeCalls_ == 1);
}

TEST_CASE("revocation durability and cleanup are distinguished across host restart", "[plugin][local-media]")
{
    auto                                saved = std::make_shared<HostProbe::Assets>();
    std::optional<domain::LocalAssetId> id;
    bool                                committed = true;
    {
        HostProbe  host(saved);
        const auto context = host_context();
        const auto grant   = host.authorize({.path_ = "a.flac", .displayName_ = "a"}, context);
        REQUIRE(grant);
        id = grant->asset_;
        SECTION("cleanup failure after committed denial")
        {
            host.failRevoke_ = true;
        }
        SECTION("storage acknowledgement lost after commit")
        {
            host.failPersistAfterCommit_ = true;
        }
        SECTION("storage write failed before commit")
        {
            host.failPersistBeforeCommit_ = true;
            committed                     = false;
        }
        const auto result = host.revoke_asset(*id, context);
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ ==
              (host.failRevoke_ ? domain::ErrorCode::StorageFailure : domain::ErrorCode::OutcomeUnknown));
        CHECK(result.error().messageKey_ ==
              (host.failRevoke_ ? "local_media.revoked_cleanup_pending" : "local_media.revocation_not_confirmed"));
        CHECK_FALSE(host.describe(grant->assetRef_, context));
        CHECK_FALSE(host.reissue_asset_ref(*id, context));
        CHECK(host.revokeCalls_ == (host.failRevoke_ ? 1U : 0U));
    }

    HostProbe  restarted(saved);
    const auto context = host_context();
    if (committed)
    {
        CHECK_FALSE(restarted.reissue_asset_ref(*id, context));
        CHECK(saved->front().authorization_ == HostProbe::Authorization::CleanupPending);
        restarted.failPersistBeforeCommit_ = true;
    }
    else
    {
        /* 拒绝状态未持久化时，重启后需按资产 ID 重试未确认的撤销。 */
        CHECK(saved->front().authorization_ == HostProbe::Authorization::Active);
    }
    REQUIRE(restarted.revoke_asset(*id, context));
    CHECK(restarted.persistCalls_ == (committed ? 0U : 1U));
    CHECK(saved->front().authorization_ == HostProbe::Authorization::Revoked);
    CHECK_FALSE(restarted.reissue_asset_ref(*id, context));
}

TEST_CASE("LocalMediaHost discards metadata returned after its operation becomes invalid", "[plugin][local-media]")
{
    HostProbe  host;
    const auto context = host_context(host.clock_.now() + std::chrono::seconds{1});
    const auto grant   = host.authorize({.path_ = "a.flac", .displayName_ = "a"}, context);
    REQUIRE(grant);
    auto expected = domain::ErrorCode::Cancelled;
    SECTION("cancelled")
    {
        host.afterDescribe_ = [&] { context.cancellation_.cancel(); };
    }
    SECTION("expired")
    {
        expected            = domain::ErrorCode::DeadlineExceeded;
        host.afterDescribe_ = [&] { host.clock_.advance_to(context.deadline_); };
    }
    SECTION("revoked")
    {
        expected            = domain::ErrorCode::NotFound;
        host.afterDescribe_ = [&] { REQUIRE(host.revoke_asset(grant->asset_, context)); };
    }
    const auto description = host.describe(grant->assetRef_, context);
    REQUIRE_FALSE(description);
    CHECK((description.error().code_ == expected ||
           (expected == domain::ErrorCode::NotFound && description.error().code_ == domain::ErrorCode::Forbidden)));
}

TEST_CASE("failed authorization leaves no active record even when rollback fails", "[plugin][local-media]")
{
    const auto saved = std::make_shared<HostProbe::Assets>();
    HostProbe  host(saved);
    host.advanceDuringAuthorize_ = true;
    host.failRollback_           = true;
    const auto context           = host_context(host.clock_.now() + std::chrono::seconds{1});
    SECTION("preparation timeout")
    {
        host.failRollback_ = false;
        const auto result  = host.authorize({.path_ = "a.flac", .displayName_ = "a"}, context);
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ == domain::ErrorCode::DeadlineExceeded);
        CHECK(host.activationCalls_ == 0);
        CHECK(host.assets_.empty());
        return;
    }
    SECTION("preparation timeout with rollback failure")
    {
    }
    SECTION("activation failure with rollback failure")
    {
        host.advanceDuringAuthorize_ = false;
        host.failActivation_         = true;
    }
    const auto result = host.authorize({.path_ = "a.flac", .displayName_ = "a"}, context);
    REQUIRE_FALSE(result);
    CHECK(result.error().code_ == domain::ErrorCode::OutcomeUnknown);
    CHECK(host.activationCalls_ == (host.failActivation_ ? 1U : 0U));
    REQUIRE(host.assets_.size() == 1);
    CHECK(host.assets_.front().authorization_ == HostProbe::Authorization::Staged);
    CHECK_FALSE(host.reissue_asset_ref(host.assets_.front().description_.asset_, host_context()));
    HostProbe restarted(saved);
    CHECK_FALSE(restarted.reissue_asset_ref(saved->front().description_.asset_, host_context()));
}

TEST_CASE("finished playback operations release only their own local references", "[plugin][local-media]")
{
    using namespace std::chrono_literals;
    HostProbe host{
        std::make_shared<HostProbe::Assets>(), plugin::LocalMediaCapabilityStore{5min, 5min, 2, 2}
    };
    const auto live{host_context()};
    const auto grant{host.authorize({.path_ = "a.flac", .displayName_ = "a"}, live)};
    REQUIRE(grant);
    const auto livePlayback{host.create_playback_ref(grant->assetRef_, live)};
    REQUIRE(livePlayback);
    for (int i{}; i < 3; ++i)
    {
        const auto current{host_context()};
        const auto asset{host.reissue_asset_ref(grant->asset_, current)};
        REQUIRE(asset);
        const auto playback{host.create_playback_ref(*asset, current)};
        REQUIRE(playback);
        REQUIRE(host.open_stream(*playback, current));
        host.release_operation_refs(current.operationId_);
        CHECK_FALSE(host.describe(*asset, current));
        CHECK_FALSE(host.open_stream(*playback, current));
    }
    CHECK(host.describe(grant->assetRef_, live));
    CHECK(host.open_stream(*livePlayback, live));
}

TEST_CASE("committed authorization is preserved without delivering an unusable reference", "[plugin][local-media]")
{
    using namespace std::chrono_literals;
    /* 只留一个活动引用配额，以便确认未交付的引用已被释放。 */
    HostProbe host(std::make_shared<HostProbe::Assets>(), plugin::LocalMediaCapabilityStore{1s, 1s, 1});
    auto      context  = host_context(host.clock_.now() + 1s);
    auto      expected = domain::ErrorCode::DeadlineExceeded;
    SECTION("activation finishes at the deadline")
    {
        host.afterActivation_ = [&] { host.clock_.advance_to(context.deadline_); };
    }
    SECTION("operation is cancelled during activation")
    {
        expected              = domain::ErrorCode::Cancelled;
        host.afterActivation_ = [&] { context.cancellation_.cancel(); };
    }
    SECTION("reference TTL expires before the operation deadline")
    {
        context.deadline_     = host.clock_.now() + 2s;
        host.afterActivation_ = [&] { host.clock_.advance_by(1s); };
    }
    const auto result = host.authorize({.path_ = "a.flac", .displayName_ = "a"}, context);
    REQUIRE_FALSE(result);
    CHECK(result.error().code_ == expected);
    CHECK(result.error().messageKey_ == "local_media.authorization_committed_reference_unavailable");
    CHECK_FALSE(result.error().retryable_);
    REQUIRE(host.assets_.size() == 1);
    const auto& asset = host.assets_.front();
    CHECK(asset.authorization_ == HostProbe::Authorization::Active);
    CHECK(result.error().safeDetails_.at("localAssetId") == asset.description_.asset_.value().to_string());
    REQUIRE(host.reissue_asset_ref(asset.description_.asset_, host_context()));
}

TEST_CASE("unconfirmed activation returns a stable ID for trusted recovery", "[plugin][local-media]")
{
    HostProbe  host(std::make_shared<HostProbe::Assets>(),
                    plugin::LocalMediaCapabilityStore{std::chrono::minutes{5}, std::chrono::minutes{5}, 1});
    const auto context   = host_context();
    bool       committed = false;
    SECTION("activation did not commit")
    {
        host.unknownActivationBeforeCommit_ = true;
    }
    SECTION("activation committed but its acknowledgement was lost")
    {
        committed                          = true;
        host.unknownActivationAfterCommit_ = true;
    }
    SECTION("activation committed and its operation was cancelled")
    {
        committed                          = true;
        host.unknownActivationAfterCommit_ = true;
        host.afterActivation_              = [&] { context.cancellation_.cancel(); };
    }
    const auto result = host.authorize({.path_ = "a.flac", .displayName_ = "a"}, context);
    REQUIRE_FALSE(result);
    CHECK(result.error().code_ == domain::ErrorCode::OutcomeUnknown);
    CHECK(result.error().messageKey_ == "test.activation_unconfirmed");
    CHECK(result.error().provider_ == context.provider_);
    CHECK(result.error().operation_ == context.operationId_);
    CHECK(result.error().safeDetails_.at("reason") == "acknowledgement_lost");
    CHECK(host.activationCalls_ == 1);
    CHECK(host.rollbackCalls_ == 0);
    REQUIRE(host.assets_.size() == 1);
    CHECK(host.assets_.front().authorization_ ==
          (committed ? HostProbe::Authorization::Active : HostProbe::Authorization::Staged));
    REQUIRE(result.error().safeDetails_.contains("localAssetId"));
    const auto uuid = domain::Uuid::parse(result.error().safeDetails_.at("localAssetId"));
    REQUIRE(uuid);
    const domain::LocalAssetId id{*uuid};
    CHECK(id == host.assets_.front().description_.asset_);

    auto other      = host_context();
    other.provider_ = domain::ProviderId{"other.provider"};
    CHECK_FALSE(host.reissue_asset_ref(id, other));
    CHECK_FALSE(host.revoke_asset(id, other));
    const auto recovered = host.reissue_asset_ref(id, host_context());
    CHECK(recovered.has_value() == committed);
    if (!committed)
    {
        /* 未激活的记录也要释放未交付引用占用的活动配额。 */
        host.unknownActivationBeforeCommit_ = false;
        const auto otherGrant = host.authorize({.path_ = "other.flac", .displayName_ = "other"}, host_context());
        REQUIRE(otherGrant);
        REQUIRE(host.revoke_asset(otherGrant->asset_, host_context()));
    }
    REQUIRE(host.revoke_asset(id, host_context()));
    CHECK_FALSE(host.reissue_asset_ref(id, host_context()));

    host.unknownActivationBeforeCommit_ = false;
    host.unknownActivationAfterCommit_  = false;
    host.afterActivation_               = {};
    /* 两条恢复路径都必须在撤销后归还活动引用配额。 */
    REQUIRE(host.authorize({.path_ = "b.flac", .displayName_ = "b"}, host_context()));
}

TEST_CASE("a full revocation retry cache does not block durable cleanup by asset ID", "[plugin][local-media]")
{
    using namespace std::chrono_literals;
    HostProbe  host(std::make_shared<HostProbe::Assets>(), plugin::LocalMediaCapabilityStore{5s, 5s, 4, 4, 1});
    const auto context     = host_context();
    const auto committed   = host.authorize({.path_ = "committed.flac", .displayName_ = "committed"}, context);
    const auto unconfirmed = host.authorize({.path_ = "unconfirmed.flac", .displayName_ = "unconfirmed"}, context);
    const auto active      = host.authorize({.path_ = "active.flac", .displayName_ = "active"}, context);
    REQUIRE(committed);
    REQUIRE(unconfirmed);
    REQUIRE(active);
    const auto playback = host.create_playback_ref(committed->assetRef_, context);
    REQUIRE(playback);
    /* 恢复时可能已有持久化拒绝和尚未清理的内存引用，但没有本地重试条目。 */
    REQUIRE(host.assets_.front().description_.asset_ == committed->asset_);
    host.assets_.front().authorization_ = HostProbe::Authorization::CleanupPending;
    host.failPersistBeforeCommit_       = true;
    const auto uncertain                = host.revoke_asset(unconfirmed->asset_, context);
    REQUIRE_FALSE(uncertain);
    CHECK(uncertain.error().code_ == domain::ErrorCode::OutcomeUnknown);
    REQUIRE(host.persistCalls_ == 1);

    const auto full = host.revoke_asset(active->asset_, context);
    REQUIRE_FALSE(full);
    CHECK(full.error().messageKey_ == "local_media.revocation_capacity_exceeded");
    CHECK(host.describe(active->assetRef_, context));
    auto other        = host_context();
    other.provider_   = domain::ProviderId{"other.provider"};
    const auto denied = host.revoke_asset(committed->asset_, other);
    REQUIRE_FALSE(denied);
    CHECK(denied.error().code_ == domain::ErrorCode::Forbidden);
    CHECK(host.revokeCalls_ == 0);

    host.failRevoke_          = true;
    const auto cleanupPending = host.revoke_asset(committed->asset_, context);
    REQUIRE_FALSE(cleanupPending);
    CHECK(cleanupPending.error().messageKey_ == "local_media.revoked_cleanup_pending");
    host.failRevoke_ = false;
    REQUIRE(host.revoke_asset(committed->asset_, context));
    CHECK(host.assets_.front().authorization_ == HostProbe::Authorization::Revoked);
    CHECK(host.revokeCalls_ == 2);
    CHECK(host.persistCalls_ == 1); /* 已确认的拒绝只写入一次。 */
    const auto stale = host.open_stream(*playback, context);
    REQUIRE_FALSE(stale);
    CHECK(stale.error().code_ == domain::ErrorCode::NotFound);
    CHECK_FALSE(host.reissue_asset_ref(unconfirmed->asset_, context)); /* 未确认的撤销条目仍保留。 */
}

TEST_CASE("playback references cannot outlive their parent asset reference", "[plugin][local-media]")
{
    using namespace std::chrono_literals;
    const auto                        context = host_context();
    const auto                        now     = domain::SteadyTimePoint{};
    plugin::LocalMediaCapabilityStore store{2s, 10s};
    const domain::LocalAssetId        id{domain::Uuid::random_v4()};
    const auto                        asset = store.grant(id, context, now);
    REQUIRE(asset);
    const auto playback = store.create_playback_ref(*asset, context, now + 1s);
    REQUIRE(playback);
    const auto valid = store.validate_playback_ref(*playback, context, now + 1999ms);
    REQUIRE(valid);
    CHECK(*valid == id);
    const auto expired = store.validate_playback_ref(*playback, context, now + 2s);
    REQUIRE_FALSE(expired);
    CHECK(expired.error().messageKey_ == "local_media.reference_expired");
    CHECK_FALSE(store.validate_playback_ref(*playback, context, now + 2s));
}

TEST_CASE("local media refs are opaque and comparable", "[plugin][local-media]")
{
    struct RefProbe final : plugin::LocalMediaHost
    {
        using plugin::LocalMediaHost::issue_asset_ref;
        using plugin::LocalMediaHost::issue_playback_ref;

    protected:
        domain::Result<plugin::LocalMediaDescription> do_prepare_authorization(const plugin::LocalFileSelection&,
                                                                               const domain::OperationContext&) override
        {
            return std::unexpected(domain::ServiceError{
                .code_ = domain::ErrorCode::Unsupported, .messageKey_ = "test.unsupported", .safeDetails_ = {}});
        }

        domain::Result<void> do_activate_authorization(domain::LocalAssetId, const domain::OperationContext&) override
        {
            return std::unexpected(domain::ServiceError{
                .code_ = domain::ErrorCode::Unsupported, .messageKey_ = "test.unsupported", .safeDetails_ = {}});
        }

        domain::Result<void> do_rollback_authorize(const plugin::LocalMediaDescription&,
                                                   const domain::OperationContext&) override
        {
            return {};
        }

        domain::Result<void> do_check_authorization(domain::LocalAssetId, const domain::OperationContext&) override
        {
            return std::unexpected(domain::ServiceError{
                .code_ = domain::ErrorCode::Unsupported, .messageKey_ = "test.unsupported", .safeDetails_ = {}});
        }

        domain::Result<plugin::LocalMediaDescription> do_describe(domain::LocalAssetId,
                                                                  const domain::OperationContext&) override
        {
            return std::unexpected(domain::ServiceError{
                .code_ = domain::ErrorCode::Unsupported, .messageKey_ = "test.unsupported", .safeDetails_ = {}});
        }

        domain::Result<plugin::LocalMediaHost::ByteStream> do_open_stream(domain::LocalAssetId,
                                                                          const domain::OperationContext&) override
        {
            return std::unexpected(domain::ServiceError{
                .code_ = domain::ErrorCode::Unsupported, .messageKey_ = "test.unsupported", .safeDetails_ = {}});
        }

        domain::Result<void> do_persist_revocation(domain::LocalAssetId, const domain::OperationContext&) override
        {
            return std::unexpected(domain::ServiceError{
                .code_ = domain::ErrorCode::Unsupported, .messageKey_ = "test.unsupported", .safeDetails_ = {}});
        }

        domain::Result<bool> do_is_revocation_persisted(domain::LocalAssetId, const domain::OperationContext&) override
        {
            return std::unexpected(domain::ServiceError{
                .code_ = domain::ErrorCode::Unsupported, .messageKey_ = "test.unsupported", .safeDetails_ = {}});
        }

        domain::Result<void> do_cleanup_revoked_asset(domain::LocalAssetId, const domain::OperationContext&) override
        {
            return std::unexpected(domain::ServiceError{
                .code_ = domain::ErrorCode::Unsupported, .messageKey_ = "test.unsupported", .safeDetails_ = {}});
        }
    };

    const auto assetResult    = RefProbe::issue_asset_ref("asset-ref-1");
    const auto playbackResult = RefProbe::issue_playback_ref("playback-ref-1");
    REQUIRE(assetResult.has_value());
    REQUIRE(playbackResult.has_value());
    const auto& asset    = *assetResult;
    const auto& playback = *playbackResult;

    CHECK_FALSE(asset.empty());
    CHECK_FALSE(std::is_constructible_v<plugin::AssetRef, std::string>);
    CHECK_FALSE(std::is_constructible_v<plugin::PlaybackRef, std::string>);
    const auto sameAsset         = RefProbe::issue_asset_ref("asset-ref-1");
    const auto samePlayback      = RefProbe::issue_playback_ref("playback-ref-1");
    const auto differentPlayback = RefProbe::issue_playback_ref("asset-ref-1");
    REQUIRE(sameAsset.has_value());
    REQUIRE(samePlayback.has_value());
    REQUIRE(differentPlayback.has_value());
    CHECK(asset == *sameAsset);
    CHECK(playback == *samePlayback);
    CHECK(playback != *differentPlayback);

    const auto emptyAsset    = RefProbe::issue_asset_ref("");
    const auto emptyPlayback = RefProbe::issue_playback_ref("");
    REQUIRE_FALSE(emptyAsset.has_value());
    REQUIRE_FALSE(emptyPlayback.has_value());
    CHECK(emptyAsset.error().messageKey_ == "local_media.empty_ref");
    CHECK(emptyPlayback.error().messageKey_ == "local_media.empty_ref");
}

TEST_CASE("local media capability store enforces provider and playback scope", "[plugin][local-media]")
{
    const auto               now = domain::SteadyTimePoint{};
    domain::OperationContext context{
        .operationId_        = domain::OperationId{domain::Uuid::random_v4()},
        .playbackSessionId_  = domain::PlaybackSessionId{domain::Uuid::random_v4()},
        .playbackGeneration_ = 7,
        .deadline_           = domain::SteadyTimePoint::max(),
        .cancellation_       = {},
        .retryBudget_        = {},
        .provider_           = domain::ProviderId{"toneferry.local-file"},
    };
    plugin::LocalMediaCapabilityStore store;
    const auto assetResult = store.grant(domain::LocalAssetId{domain::Uuid::random_v4()}, context, now);
    REQUIRE(assetResult.has_value());

    auto otherProvider       = context;
    otherProvider.provider_  = domain::ProviderId{"other.provider"};
    const auto crossProvider = store.validate_asset_ref(*assetResult, otherProvider, now);
    REQUIRE_FALSE(crossProvider.has_value());
    CHECK(crossProvider.error().code_ == domain::ErrorCode::Forbidden);

    const auto playbackResult = store.create_playback_ref(*assetResult, context, now);
    REQUIRE(playbackResult.has_value());
    auto otherGeneration                = context;
    otherGeneration.playbackGeneration_ = 8;
    const auto stalePlayback            = store.validate_playback_ref(*playbackResult, otherGeneration, now);
    REQUIRE_FALSE(stalePlayback.has_value());
    CHECK(stalePlayback.error().code_ == domain::ErrorCode::Forbidden);

    REQUIRE(store.revoke(*assetResult, context, now).has_value());
    CHECK_FALSE(store.validate_asset_ref(*assetResult, context, now).has_value());
    CHECK_FALSE(store.validate_playback_ref(*playbackResult, context, now).has_value());
}

TEST_CASE("revocation retry slots are bounded separately from live references", "[plugin][local-media]")
{
    using namespace std::chrono_literals;
    const auto                        context = host_context();
    const auto                        now     = domain::SteadyTimePoint{};
    plugin::LocalMediaCapabilityStore store{5s, 5s, 1, 1, 1};
    const domain::LocalAssetId        a{domain::Uuid::random_v4()};
    const domain::LocalAssetId        b{domain::Uuid::random_v4()};
    const domain::LocalAssetId        c{domain::Uuid::random_v4()};
    const auto                        first = store.grant(a, context, now);
    REQUIRE(first);
    REQUIRE(store.revoke(*first, context, now));

    const auto second = store.grant(b, context, now);
    REQUIRE(second);
    const auto full = store.suspend_asset(c, context, now);
    REQUIRE_FALSE(full);
    CHECK(full.error().messageKey_ == "local_media.revocation_capacity_exceeded");
    CHECK(full.error().retryable_);
    CHECK_FALSE(store.grant(a, context, now));
    CHECK(store.validate_asset_ref(*second, context, now));

    /* 拒绝状态持久化后可淘汰旧别名，后端仍支持按资产 ID 重试。 */
    store.confirm_revocation(a, *context.provider_);
    REQUIRE(store.suspend_asset(c, context, now));
    CHECK_FALSE(store.revoke(*first, context, now));
    CHECK(store.validate_asset_ref(*second, context, now));
    store.confirm_revocation(c, *context.provider_); /* 该资产没有需要保留的别名。 */
    REQUIRE(store.suspend_asset(b, context, now));
    CHECK_FALSE(store.validate_asset_ref(*second, context, now));
}

TEST_CASE("local media capability store expires refs and enforces capacity", "[plugin][local-media]")
{
    const auto               now = domain::SteadyTimePoint{};
    domain::OperationContext context{
        .operationId_  = domain::OperationId{domain::Uuid::random_v4()},
        .deadline_     = domain::SteadyTimePoint::max(),
        .cancellation_ = {},
        .retryBudget_  = {},
        .provider_     = domain::ProviderId{"toneferry.local-file"},
    };
    plugin::LocalMediaCapabilityStore store{std::chrono::seconds{1}, std::chrono::seconds{1}, 1, 1};
    const auto first = store.grant(domain::LocalAssetId{domain::Uuid::random_v4()}, context, now);
    REQUIRE(first.has_value());

    const auto full = store.grant(domain::LocalAssetId{domain::Uuid::random_v4()}, context, now);
    REQUIRE_FALSE(full.has_value());
    CHECK(full.error().code_ == domain::ErrorCode::Busy);

    const auto expired = store.validate_asset_ref(*first, context, now + std::chrono::seconds{2});
    REQUIRE_FALSE(expired.has_value());
    CHECK(expired.error().messageKey_ == "local_media.reference_expired");

    const auto afterExpiry =
        store.grant(domain::LocalAssetId{domain::Uuid::random_v4()}, context, now + std::chrono::seconds{2});
    CHECK(afterExpiry.has_value());
}

TEST_CASE("local file identity supports metadata-only and fingerprint matching", "[plugin][local-media]")
{
    const plugin::LocalFileIdentity expected{
        .deviceId_           = "dev-1",
        .inode_              = "inode-1",
        .size_               = 1024,
        .modifiedNs_         = 42,
        .contentFingerprint_ = std::string{"sha256-a"},
    };
    auto sameMetadata                = expected;
    sameMetadata.contentFingerprint_ = "sha256-b";
    auto differentFile               = expected;
    differentFile.inode_             = "inode-2";
    auto missingFingerprint          = expected;
    missingFingerprint.contentFingerprint_.reset();

    CHECK(plugin::matches_local_file_identity(expected, sameMetadata));
    CHECK_FALSE(plugin::matches_local_file_identity(expected, sameMetadata,
                                                    plugin::LocalIdentityMatchMode::RequireFingerprint));
    CHECK_FALSE(plugin::matches_local_file_identity(expected, differentFile));
    CHECK_FALSE(plugin::matches_local_file_identity(expected, missingFingerprint,
                                                    plugin::LocalIdentityMatchMode::RequireFingerprint));
}

TEST_CASE("local media operations require a Provider-bound operation context", "[plugin][local-media]")
{
    const domain::OperationContext withoutProvider{
        .operationId_  = domain::OperationId{domain::Uuid::random_v4()},
        .deadline_     = domain::SteadyTimePoint::max(),
        .cancellation_ = {},
        .retryBudget_  = {},
    };
    const auto missing = plugin::require_provider(withoutProvider);
    REQUIRE_FALSE(missing.has_value());
    CHECK(missing.error().messageKey_ == "operation.provider_required");

    auto withProvider      = withoutProvider;
    withProvider.provider_ = domain::ProviderId{"toneferry.local-file"};
    const auto provider    = plugin::require_provider(withProvider);
    REQUIRE(provider.has_value());
    CHECK(provider->value() == "toneferry.local-file");
}

TEST_CASE("local media context validation rejects cancellation, expiry, and missing playback scope",
          "[plugin][local-media]")
{
    domain::OperationContext context{
        .operationId_  = domain::OperationId{domain::Uuid::random_v4()},
        .deadline_     = domain::SteadyTimePoint::max(),
        .cancellation_ = {},
        .retryBudget_  = {},
        .provider_     = domain::ProviderId{"toneferry.local-file"},
    };

    CHECK(plugin::validate_local_media_context(context, domain::SteadyTimePoint{}).has_value());

    context.cancellation_.cancel();
    const auto cancelled = plugin::validate_local_media_context(context, domain::SteadyTimePoint{});
    REQUIRE_FALSE(cancelled.has_value());
    CHECK(cancelled.error().code_ == domain::ErrorCode::Cancelled);

    context.cancellation_ = {};
    context.deadline_     = domain::SteadyTimePoint{};
    const auto expired    = plugin::validate_local_media_context(context, domain::SteadyTimePoint{});
    REQUIRE_FALSE(expired.has_value());
    CHECK(expired.error().code_ == domain::ErrorCode::DeadlineExceeded);

    context.deadline_       = domain::SteadyTimePoint::max();
    const auto missingScope = plugin::validate_local_playback_context(context, domain::SteadyTimePoint{});
    REQUIRE_FALSE(missingScope.has_value());
    CHECK(missingScope.error().messageKey_ == "playback.scope_required");
}

TEST_CASE("manifest JSON parsing validates schema and canonicalizes fields", "[plugin][manifest]")
{
    constexpr std::string_view kJson = R"json({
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

    const auto parsed = plugin::parse_manifest_json(kJson);
    REQUIRE(parsed.has_value());
    CHECK(parsed->mode_ == ProviderMode::Remote);
    REQUIRE(parsed->permissions_.network_.has_value());
    CHECK(parsed->permissions_.network_->hosts_.front() == "api.example.com:443");

    const auto canonical = plugin::canonical_manifest_json(kJson);
    REQUIRE(canonical.has_value());
    constexpr std::string_view kExpected =
        R"json({"api":{"host":"1.0","provider":"1.0"},"auth":{"methods":[]},"capabilities":["playback","search"],)json"
        R"json("displayName":"例/\u000f\n","entry":"dist/index.js","id":"example.provider","language":"typescript",)json"
        R"json("manifestVersion":1,"mode":"remote","permissions":{"localMedia":false,"network":{"hosts":["api.example.com:443"],"maxResponseBytes":1024,"methods":["GET"]}},)json"
        R"json("runtime":{"name":"quickjs-ng","version":"0.18.0"},"signer":{"keyId":"toneferry.release.2026"},"typeDefinitions":"toneferry-plugin-sdk-1","version":"1.0.0"})json";
    CHECK(*canonical == kExpected);
    CHECK(parsed->language_ == "typescript");
    CHECK(parsed->typeDefinitions_ == "toneferry-plugin-sdk-1");

    SECTION("a single leading UTF-8 BOM preserves the parsed manifest and signing bytes")
    {
        const auto marked       = std::string{"\xef\xbb\xbf"} + std::string{kJson};
        const auto parsedMarked = plugin::parse_manifest_json(marked);
        REQUIRE(parsedMarked);
        CHECK(parsedMarked->id_ == parsed->id_);
        CHECK(plugin::canonical_manifest_json(marked) == kExpected);
    }

    SECTION("JSON whitespace and Unicode escapes preserve signing bytes")
    {
        auto equivalent = std::string{kJson};
        equivalent.replace(equivalent.find(R"("methods": [])"), std::string_view{R"("methods": [])"}.size(),
                           R"("methods" : [  ])");
        equivalent.replace(equivalent.find("例"), std::string_view{"例"}.size(), R"(\u4f8b\uD83C\uDFB5)");
        auto expectedUnicode = std::string{kExpected};
        expectedUnicode.insert(expectedUnicode.find("例") + std::string_view{"例"}.size(), "🎵");
        REQUIRE(plugin::canonical_manifest_json(equivalent) == expectedUnicode);
    }

    auto       overflow = std::string{kJson};
    const auto digit    = overflow.find("1,");
    REQUIRE(digit != std::string::npos);
    overflow.replace(digit, 1, "4294967297");
    const auto overflowResult = plugin::parse_manifest_json(overflow);
    REQUIRE_FALSE(overflowResult);
    CHECK(overflowResult.error().messageKey_ == "plugin.manifest_json_invalid");
    CHECK(overflowResult.error().safeDetails_.at("reason") == "manifest_version_range");
    CHECK_FALSE(plugin::canonical_manifest_json(overflow));

    SECTION("out-of-policy uint64 sizes retain the network permission error")
    {
        auto oversized = std::string{kJson};
        oversized.replace(oversized.find("1024"), 4, "18446744073709551615");
        const auto result = plugin::parse_manifest_json(oversized);
        REQUIRE_FALSE(result);
        CHECK(result.error().messageKey_ == "plugin.manifest_network_permission_invalid");
        CHECK_FALSE(plugin::canonical_manifest_json(oversized));
    }

    const auto reparsed = plugin::parse_manifest_json(*canonical);
    REQUIRE(reparsed.has_value());
    CHECK(reparsed->id_ == parsed->id_);
    CHECK(reparsed->capabilities_ == parsed->capabilities_);
}

TEST_CASE("signed Manifest parser rejects ambiguous documents before canonicalization", "[plugin][manifest]")
{
    std::string                     json = R"json({"manifestVersion":1,"id":"example.provider","version":"1.0.0",
        "displayName":"Example","mode":"local_only","runtime":{"name":"quickjs-ng","version":"0.18.0"},
        "api":{"host":"1.0","provider":"1.0"},"entry":"index.js","capabilities":["importLocal"],
        "permissions":{"localMedia":true},"signer":{"keyId":"toneferry.release.2026"}})json";
    std::optional<std::string_view> reason;
    SECTION("floating point notation cannot supply an integer field")
    {
        json.replace(json.find(":1"), 2, ":1.0");
        reason = "required_field";
    }
    SECTION("scientific notation cannot supply an integer field")
    {
        json.replace(json.find(":1"), 2, ":1e0");
        reason = "required_field";
    }
    SECTION("a negative integer cannot supply an unsigned field")
    {
        json.replace(json.find(":1"), 2, ":-1");
        reason = "required_field";
    }
    SECTION("a required object cannot be null")
    {
        const std::string_view signer = R"({"keyId":"toneferry.release.2026"})";
        json.replace(json.find(signer), signer.size(), "null");
        reason = "required_field";
    }
    SECTION("null has the wrong type for a permission flag")
    {
        json.replace(json.find("true"), 4, "null");
        reason = "local_media_permission";
    }
    SECTION("a non-object root has the wrong type")
    {
        json   = "[]";
        reason = "manifest_object";
    }
    SECTION("a malformed decimal is a syntax error")
    {
        reason = "json_parse";
        json.replace(json.find(":1"), 2, ":1.");
    }
    SECTION("a malformed exponent is a syntax error")
    {
        reason = "json_parse";
        json.replace(json.find(":1"), 2, ":1e+");
    }
    SECTION("a repeated BOM is a syntax error")
    {
        json.insert(0, "\xef\xbb\xbf\xef\xbb\xbf");
    }
    SECTION("a BOM after whitespace is a syntax error")
    {
        json.insert(0, " \xef\xbb\xbf");
    }
    SECTION("leading zero is rejected")
    {
        json.replace(json.find(":1"), 2, ":01");
    }
    SECTION("whitespace cannot join two numbers")
    {
        json.replace(json.find(":1"), 2, ":0 1");
    }
    SECTION("comments are rejected")
    {
        json.insert(1, "/*comment*/");
    }
    SECTION("non-JSON whitespace is rejected")
    {
        json.insert(1, 1, '\v');
    }
    SECTION("missing required key is rejected")
    {
        reason = "required_field";
        json.erase(1, std::string_view{R"("manifestVersion":1,)"}.size());
    }
    SECTION("invalid UTF-8 is rejected")
    {
        json.insert(json.find("Example"), 1, static_cast<char>(0xff));
    }
    SECTION("an unpaired surrogate is rejected")
    {
        json.insert(json.find("Example"), R"(\uD800)");
    }
    SECTION("an invalid escape is rejected")
    {
        json.insert(json.find("Example"), R"(\q)");
    }
    SECTION("an unescaped control is rejected")
    {
        json.insert(json.find("Example"), 1, '\t');
    }
    SECTION("an incomplete document is rejected")
    {
        json.pop_back();
    }
    SECTION("a second top-level value is rejected")
    {
        json += " {}";
    }
    SECTION("a Unicode-escaped duplicate key is still a duplicate")
    {
        json.insert(1, R"("manifest\u0056ersion":1,)");
        reason = "manifest_object";
    }
    SECTION("duplicate nested keys are rejected")
    {
        const auto start = json.find(R"("localMedia":true)");
        REQUIRE(start != std::string::npos);
        json.insert(start, R"("localMedia":false,)");
        reason = "permissions_object";
    }
    SECTION("duplicate runtime keys report the nested field error")
    {
        json.insert(json.find(R"("name":"quickjs-ng")"), R"("name":"quickjs-ng",)");
        reason = "nested_field";
    }
    SECTION("duplicate keys in a specific permission retain that permission's error")
    {
        json.insert(json.find(R"("localMedia":true)"), R"("storage":{"quotaBytes":1,"quotaBytes":2,"maxKeys":3},)");
        reason = "storage_permission_keys";
    }
    SECTION("a malformed value following a duplicate key is still a JSON syntax error")
    {
        json.insert(1, R"("id":"example.provider","id":,)");
        reason = "json_parse";
    }
    SECTION("unknown nested keys are rejected")
    {
        const auto start = json.find(R"("localMedia":true)");
        REQUIRE(start != std::string::npos);
        json.insert(start, R"("extra":false,)");
        reason = "permissions_object";
    }
    const auto parsed    = plugin::parse_manifest_json(json);
    const auto canonical = plugin::canonical_manifest_json(json);
    REQUIRE_FALSE(parsed);
    REQUIRE_FALSE(canonical);
    if (reason)
    {
        CHECK(parsed.error().safeDetails_.at("reason") == *reason);
        CHECK(canonical.error().safeDetails_.at("reason") == *reason);
    }
}

TEST_CASE("manifest JSON parsing rejects duplicate fields and unsafe network permissions", "[plugin][manifest]")
{
    constexpr std::string_view kDuplicate = R"json({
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

    const auto duplicateResult = plugin::parse_manifest_json(kDuplicate);
    REQUIRE_FALSE(duplicateResult.has_value());
    CHECK(duplicateResult.error().messageKey_ == "plugin.manifest_json_invalid");

    constexpr std::string_view kUnsafe = R"json({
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

    const auto unsafeResult = plugin::parse_manifest_json(kUnsafe);
    REQUIRE_FALSE(unsafeResult.has_value());
    CHECK(unsafeResult.error().messageKey_ == "plugin.manifest_network_permission_invalid");
}

TEST_CASE("manifest validation requires network permission for remote capabilities", "[plugin][manifest]")
{
    ProviderManifest manifest{
        .manifestVersion = 1,
        .id_             = "example.provider",
        .version_        = "1.0.0",
        .displayName_    = "Example",
        .runtime_        = {.name_ = "quickjs-ng", .version_ = "0.18.0"},
        .api_            = {.host_ = "1.0", .provider_ = "1.0", .auth_ = std::nullopt},
        .entry_          = "index.js",
        .authEntry_      = std::nullopt,
        .capabilities_   = {ProviderCapability::Playback},
        .permissions_    = {.network_ = std::nullopt, .storage_ = std::nullopt, .account_ = std::nullopt},
        .signerKeyId_    = "toneferry.release.2026",
    };

    const auto denied = plugin::validate_manifest(manifest);
    REQUIRE_FALSE(denied.has_value());
    CHECK(denied.error().messageKey_ == "plugin.manifest_network_permission_missing");

    manifest.permissions_.network_ =
        plugin::NetworkPermission{.hosts_ = {"api.example.com:443"}, .methods_ = {"GET"}, .maxResponseBytes_ = 1024};
    const auto allowed = plugin::validate_manifest(manifest);
    CHECK(allowed.has_value());
    for (const auto* address : {"192.0.2.1:443", "192.0.2.1.:443", "[2001:db8::1]:443", "12345:443", "0xc0000201:443"})
    {
        CAPTURE(address);
        manifest.permissions_.network_->hosts_ = {address};
        const auto deniedAddress               = plugin::validate_manifest(manifest);
        REQUIRE_FALSE(deniedAddress);
        CHECK(deniedAddress.error().messageKey_ == "plugin.manifest_network_permission_invalid");
    }
    manifest.permissions_.network_->hosts_ = {"api2.example.com:443"};
    CHECK(plugin::validate_manifest(manifest));
}

TEST_CASE("official local provider manifest requires the local media permission", "[plugin][manifest]")
{
    const ProviderManifest manifest{
        .manifestVersion = 1,
        .id_             = "toneferry.local-file",
        .version_        = "1.0.0",
        .displayName_    = "Local files",
        .mode_           = ProviderMode::LocalOnly,
        .runtime_        = {.name_ = "quickjs-ng", .version_ = "0.18.0"},
        .api_            = {.host_ = "1.0", .provider_ = "1.0", .auth_ = std::nullopt},
        .entry_          = "index.js",
        .authEntry_      = std::nullopt,
        .capabilities_ = {ProviderCapability::ImportLocal, ProviderCapability::Search, ProviderCapability::TrackDetail,
                            ProviderCapability::Playback},
        .permissions_  = {.localMedia_ = true},
        .signerKeyId_  = "toneferry.release.2026",
    };

    CHECK(plugin::validate_manifest(manifest).has_value());

    auto invalid                     = manifest;
    invalid.permissions_.localMedia_ = false;
    const auto result                = plugin::validate_manifest(invalid);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().messageKey_ == "plugin.manifest_local_media_permission_missing");

    auto localWithNetwork = manifest;
    localWithNetwork.permissions_.network_ =
        plugin::NetworkPermission{.hosts_ = {"api.example.com:443"}, .methods_ = {"GET"}, .maxResponseBytes_ = 1024};
    const auto networkResult = plugin::validate_manifest(localWithNetwork);
    REQUIRE_FALSE(networkResult.has_value());
    CHECK(networkResult.error().messageKey_ == "plugin.manifest_network_permission_unexpected");
}

TEST_CASE("manifest validation keeps auth entry and capability in sync", "[plugin][manifest]")
{
    ProviderManifest manifest{
        .manifestVersion = 1,
        .id_             = "toneferry.local-file",
        .version_        = "1.0.0",
        .displayName_    = "Local files",
        .mode_           = ProviderMode::LocalOnly,
        .runtime_        = {.name_ = "quickjs-ng", .version_ = "0.18.0"},
        .api_            = {.host_ = "1.0", .provider_ = "1.0", .auth_ = std::nullopt},
        .entry_          = "index.js",
        .authEntry_      = std::string{"auth.js"},
        .capabilities_   = {ProviderCapability::ImportLocal},
        .permissions_    = {.localMedia_ = true},
        .signerKeyId_    = "toneferry.release.2026",
    };

    const auto result = plugin::validate_manifest(manifest);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().messageKey_ == "plugin.manifest_auth_entry_capability_mismatch");
}

TEST_CASE("manifest validation requires runtime, API, and signer metadata", "[plugin][manifest]")
{
    ProviderManifest manifest{
        .manifestVersion = 1,
        .id_             = "toneferry.local-file",
        .version_        = "1.0.0",
        .displayName_    = "Local files",
        .mode_           = ProviderMode::LocalOnly,
        .runtime_        = {.name_ = "quickjs-ng", .version_ = "0.18.0"},
        .api_            = {.host_ = "1.0", .provider_ = "1.0", .auth_ = std::nullopt},
        .entry_          = "index.js",
        .authEntry_      = std::nullopt,
        .capabilities_   = {ProviderCapability::ImportLocal},
        .permissions_    = {.localMedia_ = true},
        .signerKeyId_    = "toneferry.release.2026",
    };

    manifest.runtime_.name_.clear();
    auto result = plugin::validate_manifest(manifest);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().messageKey_ == "plugin.manifest_required_field_missing");

    manifest.runtime_.name_ = "quickjs-ng";
    manifest.capabilities_.push_back(ProviderCapability::ImportLocal);
    result = plugin::validate_manifest(manifest);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().messageKey_ == "plugin.manifest_duplicate_capability");

    manifest.capabilities_ = {ProviderCapability::ImportLocal};
    manifest.version_      = "1.0";
    result                 = plugin::validate_manifest(manifest);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().messageKey_ == "plugin.manifest_version_invalid");

    manifest.version_ = "01.2.3";
    result            = plugin::validate_manifest(manifest);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().messageKey_ == "plugin.manifest_version_invalid");

    manifest.version_ = "1.0.0-01";
    result            = plugin::validate_manifest(manifest);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().messageKey_ == "plugin.manifest_version_invalid");

    manifest.version_       = "1.0.0";
    manifest.runtime_.name_ = "node";
    result                  = plugin::validate_manifest(manifest);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().messageKey_ == "plugin.runtime_unsupported");

    manifest.runtime_.name_ = "quickjs-ng";
    manifest.id_            = "../invalid";
    result                  = plugin::validate_manifest(manifest);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().messageKey_ == "plugin.manifest_identifier_invalid");
}

TEST_CASE("manifest validation accepts nested bundle paths", "[plugin][manifest]")
{
    const ProviderManifest manifest{
        .manifestVersion = 1,
        .id_             = "toneferry.local-file",
        .version_        = "1.0.0",
        .displayName_    = "Local files",
        .mode_           = ProviderMode::Hybrid,
        .runtime_        = {.name_ = "quickjs-ng", .version_ = "0.18.0"},
        .api_            = {.host_ = "1.0", .provider_ = "1.0", .auth_ = std::string{"1.0"}},
        .entry_          = "dist/index.js",
        .authEntry_      = std::string{"dist/auth.js"},
        .capabilities_   = {ProviderCapability::ImportLocal, ProviderCapability::Auth},
        .permissions_    = {.network_    = plugin::NetworkPermission{.hosts_            = {"api.example.com:443"},
                                                                     .methods_          = {"GET"},
                                                                     .maxResponseBytes_ = 1024},
                            .account_    = plugin::AccountPermission{.profile_ = true},
                            .localMedia_ = true},
        .signerKeyId_    = "toneferry.release.2026",
    };

    CHECK(plugin::validate_manifest(manifest).has_value());
}

TEST_CASE("manifest validation rejects unsafe bundle paths", "[plugin][manifest]")
{
    ProviderManifest manifest{
        .manifestVersion = 1,
        .id_             = "toneferry.local-file",
        .version_        = "1.0.0",
        .displayName_    = "Local files",
        .mode_           = ProviderMode::LocalOnly,
        .runtime_        = {.name_ = "quickjs-ng", .version_ = "0.18.0"},
        .api_            = {.host_ = "1.0", .provider_ = "1.0", .auth_ = std::nullopt},
        .entry_          = "index.js",
        .authEntry_      = std::string{"../auth.js"},
        .capabilities_   = {ProviderCapability::ImportLocal, ProviderCapability::Auth},
        .permissions_    = {.localMedia_ = true},
        .signerKeyId_    = "toneferry.release.2026",
    };

    SECTION("auth entry traversal is rejected")
    {
        const auto result = plugin::validate_manifest(manifest);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().messageKey_ == "plugin.manifest_auth_entry_invalid");
    }

    SECTION("entry traversal is rejected")
    {
        manifest.entry_ = "dist/../../index.js";
        manifest.authEntry_.reset();
        manifest.capabilities_ = {ProviderCapability::ImportLocal};
        const auto result      = plugin::validate_manifest(manifest);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().messageKey_ == "plugin.manifest_entry_invalid");
    }

    SECTION("platform-specific separators are rejected")
    {
        manifest.entry_ = R"(dist\index.js)";
        manifest.authEntry_.reset();
        manifest.capabilities_ = {ProviderCapability::ImportLocal};
        const auto result      = plugin::validate_manifest(manifest);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().messageKey_ == "plugin.manifest_entry_invalid");
    }
}

} /* namespace */
