module ToneFerry.Core.Plugin;

import std;
import ToneFerry.Core.Domain;

namespace tone_ferry::core::plugin
{
namespace
{

domain::ServiceError error(domain::ErrorCode code, const char* messageKey, const domain::OperationContext& context)
{
    return domain::ServiceError{
        .code_        = code,
        .messageKey_  = messageKey,
        .provider_    = context.provider_,
        .operation_   = context.operationId_,
        .safeDetails_ = {},
    };
}

std::unexpected<domain::ServiceError> missing_reference(const domain::OperationContext& context)
{
    return std::unexpected(error(domain::ErrorCode::NotFound, "local_media.reference_not_found", context));
}

std::unexpected<domain::ServiceError> forbidden_reference(const domain::OperationContext& context)
{
    return std::unexpected(error(domain::ErrorCode::Forbidden, "local_media.reference_forbidden", context));
}

std::unexpected<domain::ServiceError> expired_reference(const domain::OperationContext& context)
{
    return std::unexpected(error(domain::ErrorCode::DeadlineExceeded, "local_media.reference_expired", context));
}

std::unexpected<domain::ServiceError> revocation_capacity_exceeded(const domain::OperationContext& context)
{
    auto failure       = error(domain::ErrorCode::Busy, "local_media.revocation_capacity_exceeded", context);
    failure.retryable_ = true;
    return std::unexpected(std::move(failure));
}

domain::SteadyTimePoint expires_after(domain::SteadyTimePoint now, domain::SteadyDuration ttl)
{
    const auto maximum = domain::SteadyTimePoint::max();
    return now > maximum - ttl ? maximum : now + ttl;
}

}  // namespace

struct LocalMediaCapabilityStore::State
{
    struct AssetGrant
    {
        AssetRef                ref_;
        domain::LocalAssetId    asset_;
        domain::ProviderId      provider_;
        domain::OperationId     operation_;
        domain::SteadyTimePoint expiresAt_;
    };

    struct PlaybackGrant
    {
        PlaybackRef                ref_;
        AssetRef                   assetRef_;
        domain::LocalAssetId       asset_;
        domain::ProviderId         provider_;
        domain::OperationId        operation_;
        domain::PlaybackSessionId  session_;
        domain::PlaybackGeneration generation_ = 0;
        domain::SteadyTimePoint    expiresAt_;
    };

    struct PendingRevocation
    {
        domain::LocalAssetId    asset_;
        domain::ProviderId      provider_;
        std::optional<AssetRef> retryRef_;
        bool                    durable_ = false;
    };

    mutable std::mutex             mutex_;
    std::vector<AssetGrant>        assets_;
    std::vector<PlaybackGrant>     playbacks_;
    std::vector<PendingRevocation> pending_;
    domain::SteadyDuration         assetTtl_;
    domain::SteadyDuration         playbackTtl_;
    std::size_t                    maxAssets_;
    std::size_t                    maxPlaybacks_;
    std::size_t                    maxPendingRevocations_;

    State(domain::SteadyDuration assetTtlValue, domain::SteadyDuration playbackTtlValue, std::size_t maxAssetsValue,
          std::size_t maxPlaybacksValue, std::size_t maxPendingValue)
        : assetTtl_(std::max(assetTtlValue, domain::SteadyDuration::zero())),
          playbackTtl_(std::max(playbackTtlValue, domain::SteadyDuration::zero())), maxAssets_(maxAssetsValue),
          maxPlaybacks_(maxPlaybacksValue), maxPendingRevocations_(maxPendingValue)
    {
    }

    AssetGrant* find_asset(const AssetRef& ref)
    {
        for (auto& asset : assets_)
        {
            if (asset.ref_ == ref)
            {
                return &asset;
            }
        }
        return nullptr;
    }

    PlaybackGrant* find_playback(const PlaybackRef& ref)
    {
        for (auto& playback : playbacks_)
        {
            if (playback.ref_ == ref)
            {
                return &playback;
            }
        }
        return nullptr;
    }

    auto find_revocation(domain::LocalAssetId id, const domain::ProviderId& provider)
    {
        return std::ranges::find_if(
            pending_, [&](const auto& record) { return record.asset_ == id && record.provider_ == provider; });
    }

    bool remember_revocation(domain::LocalAssetId id, const domain::ProviderId& provider, std::optional<AssetRef> ref)
    {
        if (find_revocation(id, provider) != pending_.end())
        {
            return true;
        }
        if (pending_.size() >= maxPendingRevocations_)
        {
            // Only evict aliases backed by a committed denial; unconfirmed attempts must stay fail-closed.
            const auto evict = std::ranges::find_if(pending_, &PendingRevocation::durable_);
            if (evict == pending_.end())
            {
                return false;
            }
            pending_.erase(evict);
        }
        pending_.push_back(PendingRevocation{.asset_ = id, .provider_ = provider, .retryRef_ = std::move(ref)});
        return true;
    }

    void invalidate_references(domain::LocalAssetId id, const domain::ProviderId& provider)
    {
        const auto matches = [&](const auto& grant) { return grant.asset_ == id && grant.provider_ == provider; };
        std::erase_if(playbacks_, matches);
        std::erase_if(assets_, matches);
    }

    static bool matches_asset_context(const AssetGrant& grant, const domain::OperationContext& context)
    {
        return grant.provider_ == *context.provider_ && grant.operation_ == context.operationId_;
    }

    void prune(domain::SteadyTimePoint now)
    {
        const auto expired = [now](const auto& grant) { return now >= grant.expiresAt_; };
        std::erase_if(playbacks_, expired);
        std::erase_if(assets_, expired);
    }
};

LocalMediaCapabilityStore::LocalMediaCapabilityStore(domain::SteadyDuration assetTtl,
                                                     domain::SteadyDuration playbackTtl, std::size_t maxAssets,
                                                     std::size_t maxPlaybacks, std::size_t maxPendingRevocations)
    : state_(std::make_unique<State>(assetTtl, playbackTtl, maxAssets, maxPlaybacks, maxPendingRevocations))
{
}

LocalMediaCapabilityStore::~LocalMediaCapabilityStore()                                               = default;
LocalMediaCapabilityStore::LocalMediaCapabilityStore(LocalMediaCapabilityStore&&) noexcept            = default;
LocalMediaCapabilityStore& LocalMediaCapabilityStore::operator=(LocalMediaCapabilityStore&&) noexcept = default;

bool matches_local_file_identity(const LocalFileIdentity& expected, const LocalFileIdentity& actual,
                                 LocalIdentityMatchMode mode) noexcept
{
    if (expected.deviceId_ != actual.deviceId_ || expected.inode_ != actual.inode_ || expected.size_ != actual.size_ ||
        expected.modifiedNs_ != actual.modifiedNs_)
    {
        return false;
    }
    if (mode == LocalIdentityMatchMode::MetadataOnly)
    {
        return true;
    }
    return expected.contentFingerprint_.has_value() && actual.contentFingerprint_.has_value() &&
           expected.contentFingerprint_ == actual.contentFingerprint_;
}

domain::Result<AssetRef> LocalMediaCapabilityStore::grant(domain::LocalAssetId            asset,
                                                          const domain::OperationContext& context,
                                                          domain::SteadyTimePoint         now)
{
    const auto active = validate_local_media_context(context, now);
    if (!active.has_value())
    {
        return std::unexpected(active.error());
    }

    std::scoped_lock lock(state_->mutex_);
    state_->prune(now);
    if (state_->find_revocation(asset, *context.provider_) != state_->pending_.end())
    {
        return std::unexpected(error(domain::ErrorCode::Forbidden, "local_media.revocation_pending", context));
    }
    if (state_->assets_.size() >= state_->maxAssets_)
    {
        return std::unexpected(error(domain::ErrorCode::Busy, "local_media.capacity_exceeded", context));
    }
    AssetRef ref{domain::Uuid::random_v4().to_string()};
    state_->assets_.push_back(State::AssetGrant{
        .ref_       = ref,
        .asset_     = asset,
        .provider_  = *context.provider_,
        .operation_ = context.operationId_,
        .expiresAt_ = std::min(expires_after(now, state_->assetTtl_), context.deadline_),
    });
    return ref;
}

domain::Result<PlaybackRef> LocalMediaCapabilityStore::create_playback_ref(const AssetRef&                 assetRef,
                                                                           const domain::OperationContext& context,
                                                                           domain::SteadyTimePoint         now)
{
    const auto active = validate_local_playback_context(context, now);
    if (!active.has_value())
    {
        return std::unexpected(active.error());
    }

    std::scoped_lock lock(state_->mutex_);
    const auto*      asset = state_->find_asset(assetRef);
    if (asset == nullptr)
    {
        return std::unexpected(error(domain::ErrorCode::NotFound, "local_media.reference_not_found", context));
    }
    if (!State::matches_asset_context(*asset, context))
    {
        return std::unexpected(error(domain::ErrorCode::Forbidden, "local_media.reference_forbidden", context));
    }
    if (now >= asset->expiresAt_)
    {
        return std::unexpected(error(domain::ErrorCode::DeadlineExceeded, "local_media.reference_expired", context));
    }
    const auto parentExpiry = asset->expiresAt_;
    const auto id           = asset->asset_;
    state_->prune(now);
    if (state_->playbacks_.size() >= state_->maxPlaybacks_)
    {
        return std::unexpected(error(domain::ErrorCode::Busy, "local_media.capacity_exceeded", context));
    }

    PlaybackRef ref{domain::Uuid::random_v4().to_string()};
    state_->playbacks_.push_back(State::PlaybackGrant{
        .ref_        = ref,
        .assetRef_   = assetRef,
        .asset_      = id,
        .provider_   = *context.provider_,
        .operation_  = context.operationId_,
        .session_    = *context.playbackSessionId_,
        .generation_ = *context.playbackGeneration_,
        .expiresAt_  = std::min({expires_after(now, state_->playbackTtl_), context.deadline_, parentExpiry}),
    });
    return ref;
}

domain::Result<domain::LocalAssetId>
LocalMediaCapabilityStore::validate_asset_ref(const AssetRef& assetRef, const domain::OperationContext& context,
                                              domain::SteadyTimePoint now) const
{
    const auto active = validate_local_media_context(context, now);
    if (!active.has_value())
    {
        return std::unexpected(active.error());
    }

    std::scoped_lock lock(state_->mutex_);
    const auto*      asset = state_->find_asset(assetRef);
    if (asset == nullptr)
    {
        return missing_reference(context);
    }
    if (now >= asset->expiresAt_)
    {
        state_->prune(now);
        return expired_reference(context);
    }
    if (!State::matches_asset_context(*asset, context))
    {
        state_->prune(now);
        return forbidden_reference(context);
    }
    const auto id = asset->asset_;
    state_->prune(now);
    return id;
}

domain::Result<domain::LocalAssetId> LocalMediaCapabilityStore::validate_playback_ref(
    const PlaybackRef& playbackRef, const domain::OperationContext& context, domain::SteadyTimePoint now) const
{
    const auto active = validate_local_playback_context(context, now);
    if (!active.has_value())
    {
        return std::unexpected(active.error());
    }

    std::scoped_lock lock(state_->mutex_);
    const auto*      playback = state_->find_playback(playbackRef);
    if (playback == nullptr)
    {
        return missing_reference(context);
    }
    if (now >= playback->expiresAt_)
    {
        state_->prune(now);
        return expired_reference(context);
    }
    if (playback->provider_ != *context.provider_ || playback->operation_ != context.operationId_ ||
        playback->session_ != *context.playbackSessionId_ || playback->generation_ != *context.playbackGeneration_)
    {
        state_->prune(now);
        return forbidden_reference(context);
    }
    const auto* asset = state_->find_asset(playback->assetRef_);
    if (asset == nullptr || !State::matches_asset_context(*asset, context))
    {
        state_->prune(now);
        return forbidden_reference(context);
    }
    if (now >= asset->expiresAt_)
    {
        state_->prune(now);
        return expired_reference(context);
    }
    const auto id = asset->asset_;
    state_->prune(now);
    return id;
}

domain::Result<domain::LocalAssetId> LocalMediaCapabilityStore::revoke(const AssetRef&                 assetRef,
                                                                       const domain::OperationContext& context,
                                                                       domain::SteadyTimePoint         now)
{
    const auto active = validate_local_media_context(context, now);
    if (!active.has_value())
    {
        return std::unexpected(active.error());
    }

    std::scoped_lock lock(state_->mutex_);
    state_->prune(now);
    const auto retry =
        std::ranges::find_if(state_->pending_, [&](const auto& record) { return record.retryRef_ == assetRef; });
    if (retry != state_->pending_.end())
    {
        if (retry->provider_ != *context.provider_)
        {
            return forbidden_reference(context);
        }
        return retry->asset_;
    }
    const auto* asset = state_->find_asset(assetRef);
    if (asset == nullptr)
    {
        return missing_reference(context);
    }
    if (!State::matches_asset_context(*asset, context))
    {
        return forbidden_reference(context);
    }
    const auto id = asset->asset_;
    if (!state_->remember_revocation(id, *context.provider_, assetRef))
    {
        return revocation_capacity_exceeded(context);
    }
    state_->invalidate_references(id, *context.provider_);
    return id;
}

domain::Result<void> LocalMediaCapabilityStore::suspend_asset(domain::LocalAssetId            asset,
                                                              const domain::OperationContext& context,
                                                              domain::SteadyTimePoint         now)
{
    const auto active = validate_local_media_context(context, now);
    if (!active)
    {
        return active;
    }
    std::scoped_lock lock(state_->mutex_);
    state_->prune(now);
    if (!state_->remember_revocation(asset, *context.provider_, std::nullopt))
    {
        return revocation_capacity_exceeded(context);
    }
    state_->invalidate_references(asset, *context.provider_);
    return {};
}

void LocalMediaCapabilityStore::confirm_revocation(domain::LocalAssetId asset, const domain::ProviderId& provider)
{
    std::scoped_lock lock(state_->mutex_);
    state_->invalidate_references(asset, provider);
    const auto record = state_->find_revocation(asset, provider);
    if (record == state_->pending_.end())
    {
        return;
    }
    if (record->retryRef_)
    {
        record->durable_ = true;
    }
    else
    {
        state_->pending_.erase(record);
    }
}

bool LocalMediaCapabilityStore::is_revocation_confirmed(domain::LocalAssetId      asset,
                                                        const domain::ProviderId& provider) const
{
    std::scoped_lock lock(state_->mutex_);
    const auto       record = state_->find_revocation(asset, provider);
    return record != state_->pending_.end() && record->durable_;
}

void LocalMediaCapabilityStore::finish_revocation(domain::LocalAssetId asset, const domain::ProviderId& provider)
{
    std::scoped_lock lock(state_->mutex_);
    const auto       record = state_->find_revocation(asset, provider);
    if (record != state_->pending_.end())
    {
        state_->pending_.erase(record);
    }
}

void LocalMediaCapabilityStore::release_operation_refs(domain::OperationId operation)
{
    std::scoped_lock lock{state_->mutex_};
    const auto       matches{[&](const auto& grant) { return grant.operation_ == operation; }};
    std::erase_if(state_->playbacks_, matches);
    std::erase_if(state_->assets_, matches);
}

void LocalMediaCapabilityStore::discard_unpublished(const AssetRef& assetRef)
{
    std::scoped_lock lock(state_->mutex_);
    std::erase_if(state_->assets_, [&](const auto& grant) { return grant.ref_ == assetRef; });
}

void LocalMediaCapabilityStore::discard_unpublished(const PlaybackRef& playbackRef)
{
    std::scoped_lock lock{state_->mutex_};
    std::erase_if(state_->playbacks_, [&](const auto& grant) { return grant.ref_ == playbackRef; });
}

domain::Result<LocalMediaGrant> LocalMediaHost::authorize(const LocalFileSelection&       selection,
                                                          const domain::OperationContext& context)
{
    std::scoped_lock lock(authorizationMutex_);
    const auto       now    = clock_();
    const auto       active = validate_local_media_context(context, now);
    if (!active.has_value())
    {
        return std::unexpected(active.error());
    }
    auto description = do_prepare_authorization(selection, context);
    if (!description.has_value())
    {
        return std::unexpected(description.error());
    }
    // The file operation may have consumed the remainder of the deadline.
    const auto rollback = [&]() {
        try
        {
            return do_rollback_authorize(*description, context).has_value();
        }
        catch (...)
        {
            return false;
        }
    };
    const auto rollbackFailed = [&]() {
        return std::unexpected(
            error(domain::ErrorCode::OutcomeUnknown, "local_media.authorization_rollback_failed", context));
    };
    auto assetRef = [&]() -> domain::Result<AssetRef> {
        try
        {
            return capabilityStore_.grant(description->asset_, context, clock_());
        }
        catch (...)
        {
            if (!rollback())
            {
                return rollbackFailed();
            }
            throw;
        }
    }();
    if (!assetRef)
    {
        if (!rollback())
        {
            return rollbackFailed();
        }
        return std::unexpected(std::move(assetRef).error());
    }
    // No caller can use this reference until the staged authorization is durably active.
    const auto activated = [&]() -> domain::Result<void> {
        try
        {
            if (const auto ready = context.check_active(clock_()); !ready)
            {
                return ready;
            }
            return do_activate_authorization(description->asset_, context);
        }
        catch (...)
        {
            capabilityStore_.discard_unpublished(*assetRef);
            throw;
        }
    }();
    if (!activated)
    {
        capabilityStore_.discard_unpublished(*assetRef);
        auto failure = activated.error();
        if (failure.code_ == domain::ErrorCode::OutcomeUnknown)
        {
            // The activation may be durable. Trusted Core needs its ID to recheck or revoke it in a new operation.
            failure.safeDetails_.insert_or_assign("localAssetId", description->asset_.value().to_string());
        }
        else if (!rollback())
        {
            return rollbackFailed();
        }
        return std::unexpected(std::move(failure));
    }
    // A successful activation is durable, but its I/O may have outlived the current operation.
    if (const auto deliverable = capabilityStore_.validate_asset_ref(*assetRef, context, clock_()); !deliverable)
    {
        capabilityStore_.discard_unpublished(*assetRef);
        auto failure =
            error(deliverable.error().code_, "local_media.authorization_committed_reference_unavailable", context);
        // authorize is a trusted Core entry point; only the stable ID, not the path or reference, aids recovery.
        failure.safeDetails_.emplace("localAssetId", description->asset_.value().to_string());
        return std::unexpected(std::move(failure));
    }
    return LocalMediaGrant{
        .asset_       = description->asset_,
        .assetRef_    = std::move(*assetRef),
        .description_ = std::move(*description),
    };
}

domain::Result<AssetRef> LocalMediaHost::reissue_asset_ref(domain::LocalAssetId            asset,
                                                           const domain::OperationContext& context)
{
    std::scoped_lock lock(authorizationMutex_);
    const auto       active = validate_local_media_context(context, clock_());
    if (!active)
    {
        return std::unexpected(active.error());
    }
    const auto authorized = do_check_authorization(asset, context);
    if (!authorized)
    {
        return std::unexpected(authorized.error());
    }
    return capabilityStore_.grant(asset, context, clock_());
}

void LocalMediaHost::release_operation_refs(domain::OperationId operation)
{
    capabilityStore_.release_operation_refs(operation);
}

domain::Result<LocalMediaDescription> LocalMediaHost::describe(const AssetRef&                 assetRef,
                                                               const domain::OperationContext& context)
{
    const auto now       = clock_();
    const auto validated = capabilityStore_.validate_asset_ref(assetRef, context, now);
    if (!validated.has_value())
    {
        return std::unexpected(validated.error());
    }
    auto description = do_describe(*validated, context);
    if (!description)
    {
        return description;
    }
    const auto current = capabilityStore_.validate_asset_ref(assetRef, context, clock_());
    if (!current)
    {
        return std::unexpected(current.error());
    }
    return description;
}

domain::Result<PlaybackRef> LocalMediaHost::create_playback_ref(const AssetRef&                 assetRef,
                                                                const domain::OperationContext& context)
{
    const auto now      = clock_();
    const auto playback = capabilityStore_.create_playback_ref(assetRef, context, now);
    if (!playback.has_value())
    {
        return std::unexpected(playback.error());
    }
    return std::move(*playback);
}

void LocalMediaHost::discard_unpublished_playback_ref(const PlaybackRef& playbackRef)
{
    capabilityStore_.discard_unpublished(playbackRef);
}

domain::Result<LocalMediaHost::ByteStream> LocalMediaHost::open_stream(const PlaybackRef&              playbackRef,
                                                                       const domain::OperationContext& context)
{
    const auto now       = clock_();
    const auto validated = capabilityStore_.validate_playback_ref(playbackRef, context, now);
    if (!validated.has_value())
    {
        return std::unexpected(validated.error());
    }
    auto stream = do_open_stream(*validated, context);
    if (!stream)
    {
        return stream;
    }
    // The store serializes this final check with revocation. Do not hand off a stream if I/O lost the race.
    const auto current = capabilityStore_.validate_playback_ref(playbackRef, context, clock_());
    if (!current)
    {
        return std::unexpected(current.error());
    }
    if (!*stream)
    {
        return std::unexpected(error(domain::ErrorCode::StreamOpenFailed, "local_media.stream_missing", context));
    }
    return stream;
}

domain::Result<void> LocalMediaHost::inspect_metadata(const AssetRef& assetRef, const domain::OperationContext& context,
                                                      const std::function<void(audio::IByteStream&)>& reader)
{
    if (!reader)
        return std::unexpected(error(domain::ErrorCode::InvalidArgument, "local_media.reader_missing", context));
    const auto asset{capabilityStore_.validate_asset_ref(assetRef, context, clock_())};
    if (!asset)
        return std::unexpected(asset.error());
    auto input{do_open_stream(*asset, context)};
    if (!input)
        return std::unexpected(std::move(input.error()));
    if (!*input)
        return std::unexpected(error(domain::ErrorCode::StreamOpenFailed, "local_media.stream_missing", context));
    if (auto checked{capabilityStore_.validate_asset_ref(assetRef, context, clock_())}; !checked)
        return std::unexpected(checked.error());
    reader(**input);
    /* en: Another host may revoke the durable grant during I/O, independently of these transient references.
     * zh_CN: 读取期间其他宿主可能独立于本地临时引用撤销持久授权。 */
    if (auto checked{do_check_authorization(*asset, context)}; !checked)
        return checked;
    return capabilityStore_.validate_asset_ref(assetRef, context, clock_()).transform([](auto) {});
}

domain::Result<LocalMediaHost::LyricsInput>
LocalMediaHost::do_open_lyrics_input(domain::LocalAssetId asset, const domain::OperationContext& context)
{
    return do_open_stream(asset, context).transform([](ByteStream stream) {
        return LyricsInput{LyricsInputKind::Embedded, std::move(stream)};
    });
}

domain::Result<std::string> LocalMediaHost::read_lyrics(const AssetRef&                 assetRef,
                                                        const domain::OperationContext& context,
                                                        const LyricsReader&             reader)
{
    if (!reader)
        return std::unexpected(error(domain::ErrorCode::InvalidArgument, "lyrics.reader_missing", context));
    const auto asset{capabilityStore_.validate_asset_ref(assetRef, context, clock_())};
    if (!asset)
        return std::unexpected(asset.error());
    auto input{do_open_lyrics_input(*asset, context)};
    if (!input)
        return std::unexpected(std::move(input.error()));
    if (!input->stream_)
        return std::unexpected(error(domain::ErrorCode::StreamOpenFailed, "lyrics.stream_missing", context));
    /* en: Do not start a reader after revocation or publish a result that lost the race while it was reading.
       zh_CN: 授权撤销后不得启动读取器，读取期间若撤销先完成也不得交付结果。 */
    if (const auto checked{capabilityStore_.validate_asset_ref(assetRef, context, clock_())}; !checked)
        return std::unexpected(checked.error());
    std::optional<LyricsCacheKey> key;
    if (input->revision_ && input->validate_)
        key.emplace(*context.provider_, *asset, input->kind_, std::move(*input->revision_));
    auto text{reader(input->kind_, *input->stream_, key)};
    /* en: Durable grants can be revoked by another host; a cache hit must also recheck the selected input itself.
       zh_CN: 持久授权可被其他宿主撤销；命中缓存时也须复验所选输入本身。 */
    if (text)
    {
        if (auto active{do_check_authorization(*asset, context)}; !active)
            return std::unexpected(std::move(active.error()));
        if (input->validate_)
            if (auto current{input->validate_()}; !current)
                return std::unexpected(std::move(current.error()));
    }
    if (const auto checked{capabilityStore_.validate_asset_ref(assetRef, context, clock_())}; !checked)
        return std::unexpected(checked.error());
    return text;
}

domain::Result<void> LocalMediaHost::revoke(const AssetRef& assetRef, const domain::OperationContext& context)
{
    std::scoped_lock lock(authorizationMutex_);
    const auto       now     = clock_();
    const auto       revoked = capabilityStore_.revoke(assetRef, context, now);
    if (!revoked.has_value())
    {
        return std::unexpected(revoked.error());
    }
    return complete_revocation(*revoked, context);
}

domain::Result<void> LocalMediaHost::revoke_asset(domain::LocalAssetId asset, const domain::OperationContext& context)
{
    std::scoped_lock lock(authorizationMutex_);
    const auto       suspended = capabilityStore_.suspend_asset(asset, context, clock_());
    if (suspended)
    {
        return complete_revocation(asset, context);
    }
    if (suspended.error().code_ != domain::ErrorCode::Busy)
    {
        return suspended;
    }

    // A full cache blocks new denials, not cleanup that is already backed by durable denial.
    const auto persisted = do_is_revocation_persisted(asset, context);
    if (!persisted)
    {
        return std::unexpected(persisted.error());
    }
    if (!*persisted)
    {
        return suspended;
    }
    capabilityStore_.confirm_revocation(asset, *context.provider_);
    return cleanup_revocation(asset, context);
}

domain::Result<void> LocalMediaHost::complete_revocation(domain::LocalAssetId            asset,
                                                         const domain::OperationContext& context)
{
    if (!capabilityStore_.is_revocation_confirmed(asset, *context.provider_))
    {
        const auto persisted = [&]() -> domain::Result<void> {
            // Reference-free markers are released after confirmation, and restart or eviction also loses aliases.
            // A saved denial needs only cleanup, regardless of how much space remains in the retry cache.
            const auto denied = do_is_revocation_persisted(asset, context);
            if (!denied)
            {
                return std::unexpected(denied.error());
            }
            if (*denied)
            {
                return {};
            }
            if (const auto active = context.check_active(clock_()); !active)
            {
                return active;
            }
            return do_persist_revocation(asset, context);
        }();
        if (!persisted)
        {
            if (persisted.error().code_ == domain::ErrorCode::NotFound ||
                persisted.error().code_ == domain::ErrorCode::Forbidden)
            {
                capabilityStore_.finish_revocation(asset, *context.provider_);
                return persisted;
            }
            // A failed read or unconfirmed write cannot establish a durable denial. Keep the process-local block
            // and let trusted Core retry by ID; do not report that revocation will survive a restart.
            auto failure = error(domain::ErrorCode::OutcomeUnknown, "local_media.revocation_not_confirmed", context);
            failure.retryable_          = true;
            failure.userActionRequired_ = true;
            return std::unexpected(std::move(failure));
        }
        capabilityStore_.confirm_revocation(asset, *context.provider_);
    }
    return cleanup_revocation(asset, context);
}

domain::Result<void> LocalMediaHost::cleanup_revocation(domain::LocalAssetId            asset,
                                                        const domain::OperationContext& context)
{
    const auto pendingCleanup = [&] {
        auto failure       = error(domain::ErrorCode::StorageFailure, "local_media.revoked_cleanup_pending", context);
        failure.retryable_ = true;
        return std::unexpected(std::move(failure));
    };
    if (!context.check_active(clock_()) || !do_cleanup_revoked_asset(asset, context))
    {
        return pendingCleanup();
    }
    capabilityStore_.finish_revocation(asset, *context.provider_);
    return {};
}

}  // namespace tone_ferry::core::plugin
