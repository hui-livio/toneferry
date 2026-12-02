#include "toneferry/core/plugin/local_media_host.hpp"

#include <algorithm>
#include <mutex>
#include <utility>
#include <vector>

namespace toneferry::core::plugin {
namespace {

domain::ServiceError error(domain::ErrorCode code, const char* messageKey, const domain::OperationContext& context) {
    return domain::ServiceError{
        .code        = code,
        .messageKey  = messageKey,
        .provider    = context.provider,
        .operation   = context.operationId,
        .safeDetails = {},
    };
}

std::unexpected<domain::ServiceError> missingReference(const domain::OperationContext& context) {
    return std::unexpected(error(domain::ErrorCode::NotFound, "local_media.reference_not_found", context));
}

std::unexpected<domain::ServiceError> forbiddenReference(const domain::OperationContext& context) {
    return std::unexpected(error(domain::ErrorCode::Forbidden, "local_media.reference_forbidden", context));
}

std::unexpected<domain::ServiceError> expiredReference(const domain::OperationContext& context) {
    return std::unexpected(error(domain::ErrorCode::DeadlineExceeded, "local_media.reference_expired", context));
}

std::unexpected<domain::ServiceError> revocationCapacityExceeded(const domain::OperationContext& context) {
    auto failure      = error(domain::ErrorCode::Busy, "local_media.revocation_capacity_exceeded", context);
    failure.retryable = true;
    return std::unexpected(std::move(failure));
}

domain::SteadyTimePoint expiresAfter(domain::SteadyTimePoint now, domain::SteadyDuration ttl) {
    const auto maximum = domain::SteadyTimePoint::max();
    return now > maximum - ttl ? maximum : now + ttl;
}

}  // namespace

struct LocalMediaCapabilityStore::State {
    struct AssetGrant {
        AssetRef                ref;
        domain::LocalAssetId    asset;
        domain::ProviderId      provider;
        domain::OperationId     operation;
        domain::SteadyTimePoint expiresAt;
    };
    struct PlaybackGrant {
        PlaybackRef                ref;
        AssetRef                   assetRef;
        domain::LocalAssetId       asset;
        domain::ProviderId         provider;
        domain::OperationId        operation;
        domain::PlaybackSessionId  session;
        domain::PlaybackGeneration generation = 0;
        domain::SteadyTimePoint    expiresAt;
    };
    struct PendingRevocation {
        domain::LocalAssetId    asset;
        domain::ProviderId      provider;
        std::optional<AssetRef> retryRef;
        bool                    durable = false;
    };

    mutable std::mutex             mutex;
    std::vector<AssetGrant>        assets;
    std::vector<PlaybackGrant>     playbacks;
    std::vector<PendingRevocation> pending;
    domain::SteadyDuration         assetTtl;
    domain::SteadyDuration         playbackTtl;
    std::size_t                    maxAssets;
    std::size_t                    maxPlaybacks;
    std::size_t                    maxPendingRevocations;

    State(domain::SteadyDuration assetTtlValue, domain::SteadyDuration playbackTtlValue, std::size_t maxAssetsValue,
          std::size_t maxPlaybacksValue, std::size_t maxPendingValue)
        : assetTtl(std::max(assetTtlValue, domain::SteadyDuration::zero())),
          playbackTtl(std::max(playbackTtlValue, domain::SteadyDuration::zero())), maxAssets(maxAssetsValue),
          maxPlaybacks(maxPlaybacksValue), maxPendingRevocations(maxPendingValue) {}

    AssetGrant* findAsset(const AssetRef& ref) {
        for (auto& asset : assets) {
            if (asset.ref == ref) {
                return &asset;
            }
        }
        return nullptr;
    }

    PlaybackGrant* findPlayback(const PlaybackRef& ref) {
        for (auto& playback : playbacks) {
            if (playback.ref == ref) {
                return &playback;
            }
        }
        return nullptr;
    }

    auto findRevocation(domain::LocalAssetId id, const domain::ProviderId& provider) {
        return std::ranges::find_if(
            pending, [&](const auto& record) { return record.asset == id && record.provider == provider; });
    }

    bool rememberRevocation(domain::LocalAssetId id, const domain::ProviderId& provider, std::optional<AssetRef> ref) {
        if (findRevocation(id, provider) != pending.end()) {
            return true;
        }
        if (pending.size() >= maxPendingRevocations) {
            // Only evict aliases backed by a committed denial; unconfirmed attempts must stay fail-closed.
            const auto evict = std::ranges::find_if(pending, &PendingRevocation::durable);
            if (evict == pending.end()) {
                return false;
            }
            pending.erase(evict);
        }
        pending.push_back(PendingRevocation{.asset = id, .provider = provider, .retryRef = std::move(ref)});
        return true;
    }

    void invalidateReferences(domain::LocalAssetId id, const domain::ProviderId& provider) {
        const auto matches = [&](const auto& grant) { return grant.asset == id && grant.provider == provider; };
        std::erase_if(playbacks, matches);
        std::erase_if(assets, matches);
    }

    static bool matchesAssetContext(const AssetGrant& grant, const domain::OperationContext& context) {
        return grant.provider == *context.provider && grant.operation == context.operationId;
    }

    void prune(domain::SteadyTimePoint now) {
        const auto expired = [now](const auto& grant) { return now >= grant.expiresAt; };
        std::erase_if(playbacks, expired);
        std::erase_if(assets, expired);
    }
};

LocalMediaCapabilityStore::LocalMediaCapabilityStore(domain::SteadyDuration assetTtl,
                                                     domain::SteadyDuration playbackTtl, std::size_t maxAssets,
                                                     std::size_t maxPlaybacks, std::size_t maxPendingRevocations)
    : state_(std::make_unique<State>(assetTtl, playbackTtl, maxAssets, maxPlaybacks, maxPendingRevocations)) {}
LocalMediaCapabilityStore::~LocalMediaCapabilityStore()                                               = default;
LocalMediaCapabilityStore::LocalMediaCapabilityStore(LocalMediaCapabilityStore&&) noexcept            = default;
LocalMediaCapabilityStore& LocalMediaCapabilityStore::operator=(LocalMediaCapabilityStore&&) noexcept = default;

bool matchesLocalFileIdentity(const LocalFileIdentity& expected, const LocalFileIdentity& actual,
                              LocalIdentityMatchMode mode) noexcept {
    if (expected.deviceId != actual.deviceId || expected.inode != actual.inode || expected.size != actual.size ||
        expected.modifiedNs != actual.modifiedNs) {
        return false;
    }
    if (mode == LocalIdentityMatchMode::MetadataOnly) {
        return true;
    }
    return expected.contentFingerprint.has_value() && actual.contentFingerprint.has_value() &&
           expected.contentFingerprint == actual.contentFingerprint;
}

domain::Result<AssetRef> LocalMediaCapabilityStore::grant(domain::LocalAssetId            asset,
                                                          const domain::OperationContext& context,
                                                          domain::SteadyTimePoint         now) {
    const auto active = validateLocalMediaContext(context, now);
    if (!active.has_value()) {
        return std::unexpected(active.error());
    }

    std::scoped_lock lock(state_->mutex);
    state_->prune(now);
    if (state_->findRevocation(asset, *context.provider) != state_->pending.end()) {
        return std::unexpected(error(domain::ErrorCode::Forbidden, "local_media.revocation_pending", context));
    }
    if (state_->assets.size() >= state_->maxAssets) {
        return std::unexpected(error(domain::ErrorCode::Busy, "local_media.capacity_exceeded", context));
    }
    AssetRef ref{domain::Uuid::randomV4().toString()};
    state_->assets.push_back(State::AssetGrant{
        .ref       = ref,
        .asset     = asset,
        .provider  = *context.provider,
        .operation = context.operationId,
        .expiresAt = std::min(expiresAfter(now, state_->assetTtl), context.deadline),
    });
    return ref;
}

domain::Result<PlaybackRef> LocalMediaCapabilityStore::createPlaybackRef(const AssetRef&                 assetRef,
                                                                         const domain::OperationContext& context,
                                                                         domain::SteadyTimePoint         now) {
    const auto active = validateLocalPlaybackContext(context, now);
    if (!active.has_value()) {
        return std::unexpected(active.error());
    }

    std::scoped_lock lock(state_->mutex);
    const auto*      asset = state_->findAsset(assetRef);
    if (asset == nullptr) {
        return std::unexpected(error(domain::ErrorCode::NotFound, "local_media.reference_not_found", context));
    }
    if (!State::matchesAssetContext(*asset, context)) {
        return std::unexpected(error(domain::ErrorCode::Forbidden, "local_media.reference_forbidden", context));
    }
    if (now >= asset->expiresAt) {
        return std::unexpected(error(domain::ErrorCode::DeadlineExceeded, "local_media.reference_expired", context));
    }
    const auto parentExpiry = asset->expiresAt;
    const auto id           = asset->asset;
    state_->prune(now);
    if (state_->playbacks.size() >= state_->maxPlaybacks) {
        return std::unexpected(error(domain::ErrorCode::Busy, "local_media.capacity_exceeded", context));
    }

    PlaybackRef ref{domain::Uuid::randomV4().toString()};
    state_->playbacks.push_back(State::PlaybackGrant{
        .ref        = ref,
        .assetRef   = assetRef,
        .asset      = id,
        .provider   = *context.provider,
        .operation  = context.operationId,
        .session    = *context.playbackSessionId,
        .generation = *context.playbackGeneration,
        .expiresAt  = std::min({expiresAfter(now, state_->playbackTtl), context.deadline, parentExpiry}),
    });
    return ref;
}

domain::Result<domain::LocalAssetId>
LocalMediaCapabilityStore::validateAssetRef(const AssetRef& assetRef, const domain::OperationContext& context,
                                            domain::SteadyTimePoint now) const {
    const auto active = validateLocalMediaContext(context, now);
    if (!active.has_value()) {
        return std::unexpected(active.error());
    }

    std::scoped_lock lock(state_->mutex);
    const auto*      asset = state_->findAsset(assetRef);
    if (asset == nullptr) {
        return missingReference(context);
    }
    if (now >= asset->expiresAt) {
        state_->prune(now);
        return expiredReference(context);
    }
    if (!State::matchesAssetContext(*asset, context)) {
        state_->prune(now);
        return forbiddenReference(context);
    }
    const auto id = asset->asset;
    state_->prune(now);
    return id;
}

domain::Result<domain::LocalAssetId>
LocalMediaCapabilityStore::validatePlaybackRef(const PlaybackRef& playbackRef, const domain::OperationContext& context,
                                               domain::SteadyTimePoint now) const {
    const auto active = validateLocalPlaybackContext(context, now);
    if (!active.has_value()) {
        return std::unexpected(active.error());
    }

    std::scoped_lock lock(state_->mutex);
    const auto*      playback = state_->findPlayback(playbackRef);
    if (playback == nullptr) {
        return missingReference(context);
    }
    if (now >= playback->expiresAt) {
        state_->prune(now);
        return expiredReference(context);
    }
    if (playback->provider != *context.provider || playback->operation != context.operationId ||
        playback->session != *context.playbackSessionId || playback->generation != *context.playbackGeneration) {
        state_->prune(now);
        return forbiddenReference(context);
    }
    const auto* asset = state_->findAsset(playback->assetRef);
    if (asset == nullptr || !State::matchesAssetContext(*asset, context)) {
        state_->prune(now);
        return forbiddenReference(context);
    }
    if (now >= asset->expiresAt) {
        state_->prune(now);
        return expiredReference(context);
    }
    const auto id = asset->asset;
    state_->prune(now);
    return id;
}

domain::Result<domain::LocalAssetId> LocalMediaCapabilityStore::revoke(const AssetRef&                 assetRef,
                                                                       const domain::OperationContext& context,
                                                                       domain::SteadyTimePoint         now) {
    const auto active = validateLocalMediaContext(context, now);
    if (!active.has_value()) {
        return std::unexpected(active.error());
    }

    std::scoped_lock lock(state_->mutex);
    state_->prune(now);
    const auto retry =
        std::ranges::find_if(state_->pending, [&](const auto& record) { return record.retryRef == assetRef; });
    if (retry != state_->pending.end()) {
        if (retry->provider != *context.provider) {
            return forbiddenReference(context);
        }
        return retry->asset;
    }
    const auto* asset = state_->findAsset(assetRef);
    if (asset == nullptr) {
        return missingReference(context);
    }
    if (!State::matchesAssetContext(*asset, context)) {
        return forbiddenReference(context);
    }
    const auto id = asset->asset;
    if (!state_->rememberRevocation(id, *context.provider, assetRef)) {
        return revocationCapacityExceeded(context);
    }
    state_->invalidateReferences(id, *context.provider);
    return id;
}

domain::Result<void> LocalMediaCapabilityStore::suspendAsset(domain::LocalAssetId            asset,
                                                             const domain::OperationContext& context,
                                                             domain::SteadyTimePoint         now) {
    const auto active = validateLocalMediaContext(context, now);
    if (!active) {
        return active;
    }
    std::scoped_lock lock(state_->mutex);
    state_->prune(now);
    if (!state_->rememberRevocation(asset, *context.provider, std::nullopt)) {
        return revocationCapacityExceeded(context);
    }
    state_->invalidateReferences(asset, *context.provider);
    return {};
}

void LocalMediaCapabilityStore::confirmRevocation(domain::LocalAssetId asset, const domain::ProviderId& provider) {
    std::scoped_lock lock(state_->mutex);
    state_->invalidateReferences(asset, provider);
    const auto record = state_->findRevocation(asset, provider);
    if (record == state_->pending.end()) {
        return;
    }
    if (record->retryRef) {
        record->durable = true;
    } else {
        state_->pending.erase(record);
    }
}

bool LocalMediaCapabilityStore::isRevocationConfirmed(domain::LocalAssetId      asset,
                                                      const domain::ProviderId& provider) const {
    std::scoped_lock lock(state_->mutex);
    const auto       record = state_->findRevocation(asset, provider);
    return record != state_->pending.end() && record->durable;
}

void LocalMediaCapabilityStore::finishRevocation(domain::LocalAssetId asset, const domain::ProviderId& provider) {
    std::scoped_lock lock(state_->mutex);
    const auto       record = state_->findRevocation(asset, provider);
    if (record != state_->pending.end()) {
        state_->pending.erase(record);
    }
}

void LocalMediaCapabilityStore::discardUnpublished(const AssetRef& assetRef) {
    std::scoped_lock lock(state_->mutex);
    std::erase_if(state_->assets, [&](const auto& grant) { return grant.ref == assetRef; });
}

domain::Result<LocalMediaGrant> LocalMediaHost::authorize(const LocalFileSelection&       selection,
                                                          const domain::OperationContext& context) {
    std::scoped_lock lock(authorizationMutex_);
    const auto       now    = clock_();
    const auto       active = validateLocalMediaContext(context, now);
    if (!active.has_value()) {
        return std::unexpected(active.error());
    }
    auto description = doPrepareAuthorization(selection, context);
    if (!description.has_value()) {
        return std::unexpected(description.error());
    }
    // The file operation may have consumed the remainder of the deadline.
    const auto rollback = [&]() {
        try {
            return doRollbackAuthorize(*description, context).has_value();
        } catch (...) {
            return false;
        }
    };
    const auto rollbackFailed = [&]() {
        return std::unexpected(
            error(domain::ErrorCode::OutcomeUnknown, "local_media.authorization_rollback_failed", context));
    };
    auto assetRef = [&]() -> domain::Result<AssetRef> {
        try {
            return capabilityStore_.grant(description->asset, context, clock_());
        } catch (...) {
            if (!rollback()) {
                return rollbackFailed();
            }
            throw;
        }
    }();
    if (!assetRef) {
        if (!rollback()) {
            return rollbackFailed();
        }
        return std::unexpected(std::move(assetRef).error());
    }
    // No caller can use this reference until the staged authorization is durably active.
    const auto activated = [&]() -> domain::Result<void> {
        try {
            if (const auto ready = context.checkActive(clock_()); !ready) {
                return ready;
            }
            return doActivateAuthorization(description->asset, context);
        } catch (...) {
            capabilityStore_.discardUnpublished(*assetRef);
            throw;
        }
    }();
    if (!activated) {
        capabilityStore_.discardUnpublished(*assetRef);
        auto failure = activated.error();
        if (failure.code == domain::ErrorCode::OutcomeUnknown) {
            // The activation may be durable. Trusted Core needs its ID to recheck or revoke it in a new operation.
            failure.safeDetails.insert_or_assign("localAssetId", description->asset.value().toString());
        } else if (!rollback()) {
            return rollbackFailed();
        }
        return std::unexpected(std::move(failure));
    }
    // A successful activation is durable, but its I/O may have outlived the current operation.
    if (const auto deliverable = capabilityStore_.validateAssetRef(*assetRef, context, clock_()); !deliverable) {
        capabilityStore_.discardUnpublished(*assetRef);
        auto failure =
            error(deliverable.error().code, "local_media.authorization_committed_reference_unavailable", context);
        // authorize is a trusted Core entry point; only the stable ID, not the path or reference, aids recovery.
        failure.safeDetails.emplace("localAssetId", description->asset.value().toString());
        return std::unexpected(std::move(failure));
    }
    return LocalMediaGrant{
        .asset       = description->asset,
        .assetRef    = std::move(*assetRef),
        .description = std::move(*description),
    };
}

domain::Result<AssetRef> LocalMediaHost::reissueAssetRef(domain::LocalAssetId            asset,
                                                         const domain::OperationContext& context) {
    std::scoped_lock lock(authorizationMutex_);
    const auto       active = validateLocalMediaContext(context, clock_());
    if (!active) {
        return std::unexpected(active.error());
    }
    const auto authorized = doCheckAuthorization(asset, context);
    if (!authorized) {
        return std::unexpected(authorized.error());
    }
    return capabilityStore_.grant(asset, context, clock_());
}

domain::Result<LocalMediaDescription> LocalMediaHost::describe(const AssetRef&                 assetRef,
                                                               const domain::OperationContext& context) {
    const auto now       = clock_();
    const auto validated = capabilityStore_.validateAssetRef(assetRef, context, now);
    if (!validated.has_value()) {
        return std::unexpected(validated.error());
    }
    auto description = doDescribe(*validated, context);
    if (!description) {
        return description;
    }
    const auto current = capabilityStore_.validateAssetRef(assetRef, context, clock_());
    if (!current) {
        return std::unexpected(current.error());
    }
    return description;
}

domain::Result<PlaybackRef> LocalMediaHost::createPlaybackRef(const AssetRef&                 assetRef,
                                                              const domain::OperationContext& context) {
    const auto now      = clock_();
    const auto playback = capabilityStore_.createPlaybackRef(assetRef, context, now);
    if (!playback.has_value()) {
        return std::unexpected(playback.error());
    }
    return std::move(*playback);
}

domain::Result<LocalMediaHost::ByteStream> LocalMediaHost::openStream(const PlaybackRef&              playbackRef,
                                                                      const domain::OperationContext& context) {
    const auto now       = clock_();
    const auto validated = capabilityStore_.validatePlaybackRef(playbackRef, context, now);
    if (!validated.has_value()) {
        return std::unexpected(validated.error());
    }
    auto stream = doOpenStream(*validated, context);
    if (!stream) {
        return stream;
    }
    // The store serializes this final check with revocation. Do not hand off a stream if I/O lost the race.
    const auto current = capabilityStore_.validatePlaybackRef(playbackRef, context, clock_());
    if (!current) {
        return std::unexpected(current.error());
    }
    if (!*stream) {
        return std::unexpected(error(domain::ErrorCode::StreamOpenFailed, "local_media.stream_missing", context));
    }
    return stream;
}

domain::Result<void> LocalMediaHost::revoke(const AssetRef& assetRef, const domain::OperationContext& context) {
    std::scoped_lock lock(authorizationMutex_);
    const auto       now     = clock_();
    const auto       revoked = capabilityStore_.revoke(assetRef, context, now);
    if (!revoked.has_value()) {
        return std::unexpected(revoked.error());
    }
    return completeRevocation(*revoked, context);
}

domain::Result<void> LocalMediaHost::revokeAsset(domain::LocalAssetId asset, const domain::OperationContext& context) {
    std::scoped_lock lock(authorizationMutex_);
    const auto       suspended = capabilityStore_.suspendAsset(asset, context, clock_());
    if (suspended) {
        return completeRevocation(asset, context);
    }
    if (suspended.error().code != domain::ErrorCode::Busy) {
        return suspended;
    }

    // A full cache blocks new denials, not cleanup that is already backed by durable denial.
    const auto persisted = doIsRevocationPersisted(asset, context);
    if (!persisted) {
        return std::unexpected(persisted.error());
    }
    if (!*persisted) {
        return suspended;
    }
    capabilityStore_.confirmRevocation(asset, *context.provider);
    return cleanupRevocation(asset, context);
}

domain::Result<void> LocalMediaHost::completeRevocation(domain::LocalAssetId            asset,
                                                        const domain::OperationContext& context) {
    if (!capabilityStore_.isRevocationConfirmed(asset, *context.provider)) {
        const auto persisted = [&]() -> domain::Result<void> {
            // Reference-free markers are released after confirmation, and restart or eviction also loses aliases.
            // A saved denial needs only cleanup, regardless of how much space remains in the retry cache.
            const auto denied = doIsRevocationPersisted(asset, context);
            if (!denied) {
                return std::unexpected(denied.error());
            }
            if (*denied) {
                return {};
            }
            if (const auto active = context.checkActive(clock_()); !active) {
                return active;
            }
            return doPersistRevocation(asset, context);
        }();
        if (!persisted) {
            if (persisted.error().code == domain::ErrorCode::NotFound ||
                persisted.error().code == domain::ErrorCode::Forbidden) {
                capabilityStore_.finishRevocation(asset, *context.provider);
                return persisted;
            }
            // A failed read or unconfirmed write cannot establish a durable denial. Keep the process-local block
            // and let trusted Core retry by ID; do not report that revocation will survive a restart.
            auto failure = error(domain::ErrorCode::OutcomeUnknown, "local_media.revocation_not_confirmed", context);
            failure.retryable          = true;
            failure.userActionRequired = true;
            return std::unexpected(std::move(failure));
        }
        capabilityStore_.confirmRevocation(asset, *context.provider);
    }
    return cleanupRevocation(asset, context);
}

domain::Result<void> LocalMediaHost::cleanupRevocation(domain::LocalAssetId            asset,
                                                       const domain::OperationContext& context) {
    const auto pendingCleanup = [&] {
        auto failure      = error(domain::ErrorCode::StorageFailure, "local_media.revoked_cleanup_pending", context);
        failure.retryable = true;
        return std::unexpected(std::move(failure));
    };
    if (!context.checkActive(clock_()) || !doCleanupRevokedAsset(asset, context)) {
        return pendingCleanup();
    }
    capabilityStore_.finishRevocation(asset, *context.provider);
    return {};
}

}  // namespace toneferry::core::plugin
