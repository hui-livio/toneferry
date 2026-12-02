#pragma once

#include "toneferry/core/audio/byte_stream.hpp"
#include "toneferry/core/domain/operation_context.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

namespace toneferry::core::plugin {

class LocalMediaHost;
class LocalMediaCapabilityStore;

/// Opaque host-issued capability. The value is never a filesystem path or descriptor.
class AssetRef {
public:
    AssetRef(AssetRef&&) noexcept            = default;
    AssetRef& operator=(AssetRef&&) noexcept = default;
    AssetRef(const AssetRef&)                = default;
    AssetRef& operator=(const AssetRef&)     = default;

    [[nodiscard]] bool empty() const noexcept { return value_.empty(); }
    bool operator==(const AssetRef&) const = default;

private:
    explicit AssetRef(std::string value) : value_(std::move(value)) {}

    friend class LocalMediaHost;
    friend class LocalMediaCapabilityStore;
    std::string value_;
};

/// Short-lived capability for one playback attempt.
class PlaybackRef {
public:
    PlaybackRef(PlaybackRef&&) noexcept            = default;
    PlaybackRef& operator=(PlaybackRef&&) noexcept = default;
    PlaybackRef(const PlaybackRef&)                = default;
    PlaybackRef& operator=(const PlaybackRef&)     = default;

    [[nodiscard]] bool empty() const noexcept { return value_.empty(); }
    bool operator==(const PlaybackRef&) const = default;

private:
    explicit PlaybackRef(std::string value) : value_(std::move(value)) {}

    friend class LocalMediaHost;
    friend class LocalMediaCapabilityStore;
    std::string value_;
};

/// Host-only input from a file picker or an equivalent explicit user action.
/// This type must never cross the Provider/JavaScript boundary.
struct LocalFileSelection {
    std::filesystem::path path;
    std::string           displayName;
};

/// Stable identity used to detect replacement, deletion and permission changes.
/// No path is part of the identity presented to a Provider.
struct LocalFileIdentity {
    std::string                deviceId;
    std::string                inode;
    std::uint64_t              size       = 0;
    std::int64_t               modifiedNs = 0;
    std::optional<std::string> contentFingerprint;

    bool operator==(const LocalFileIdentity&) const = default;
};

enum class LocalIdentityMatchMode : std::uint8_t {
    MetadataOnly,
    RequireFingerprint,
};

/// Compares the default device/inode/size/mtime identity, optionally requiring both fingerprints.
[[nodiscard]] bool
matchesLocalFileIdentity(const LocalFileIdentity& expected, const LocalFileIdentity& actual,
                         LocalIdentityMatchMode mode = LocalIdentityMatchMode::MetadataOnly) noexcept;

struct LocalMediaDescription {
    domain::LocalAssetId asset;
    std::string          displayName;
    std::string          mediaType;
    std::uint64_t        sizeBytes = 0;
};

struct LocalMediaGrant {
    domain::LocalAssetId  asset;
    AssetRef              assetRef;
    LocalMediaDescription description;
};

/// Extracts the Provider binding carried by an operation context.
/// Host implementations must reject calls without an explicit Provider scope.
[[nodiscard]] inline domain::Result<domain::ProviderId> requireProvider(const domain::OperationContext& context) {
    if (!context.provider.has_value() || context.provider->value().empty()) {
        return std::unexpected(domain::ServiceError{
            .code        = domain::ErrorCode::InvalidArgument,
            .messageKey  = "operation.provider_required",
            .operation   = context.operationId,
            .safeDetails = {},
        });
    }
    return *context.provider;
}

/// Validates Provider binding, cancellation, and deadline before a Host operation starts.
[[nodiscard]] inline domain::Result<void> validateLocalMediaContext(const domain::OperationContext& context,
                                                                    domain::SteadyTimePoint         now) {
    const auto provider = requireProvider(context);
    if (!provider.has_value()) {
        return std::unexpected(provider.error());
    }
    return context.checkActive(now);
}

/// Playback-specific Host calls additionally require a session and generation scope.
[[nodiscard]] inline domain::Result<void> validateLocalPlaybackContext(const domain::OperationContext& context,
                                                                       domain::SteadyTimePoint         now) {
    const auto active = validateLocalMediaContext(context, now);
    if (!active.has_value()) {
        return active;
    }
    if (!context.playbackSessionId.has_value() || !context.playbackGeneration.has_value()) {
        return std::unexpected(domain::ServiceError{
            .code        = domain::ErrorCode::InvalidArgument,
            .messageKey  = "playback.scope_required",
            .provider    = context.provider,
            .operation   = context.operationId,
            .safeDetails = {},
        });
    }
    return {};
}

/// In-memory capability state used by a LocalMediaHost implementation.
/// It binds every issued reference to Provider, operation, and (for playback) session/generation.
class LocalMediaCapabilityStore {
public:
    explicit LocalMediaCapabilityStore(domain::SteadyDuration assetTtl    = std::chrono::minutes{5},
                                       domain::SteadyDuration playbackTtl = std::chrono::minutes{5},
                                       std::size_t maxAssets = 1024, std::size_t maxPlaybacks = 1024,
                                       std::size_t maxPendingRevocations = 1024);
    ~LocalMediaCapabilityStore();
    LocalMediaCapabilityStore(LocalMediaCapabilityStore&&) noexcept;
    LocalMediaCapabilityStore& operator=(LocalMediaCapabilityStore&&) noexcept;
    LocalMediaCapabilityStore(const LocalMediaCapabilityStore&)            = delete;
    LocalMediaCapabilityStore& operator=(const LocalMediaCapabilityStore&) = delete;

    [[nodiscard]] domain::Result<AssetRef> grant(domain::LocalAssetId asset, const domain::OperationContext& context,
                                                 domain::SteadyTimePoint now);
    [[nodiscard]] domain::Result<PlaybackRef>
    createPlaybackRef(const AssetRef& assetRef, const domain::OperationContext& context, domain::SteadyTimePoint now);
    [[nodiscard]] domain::Result<domain::LocalAssetId> validateAssetRef(const AssetRef&                 assetRef,
                                                                        const domain::OperationContext& context,
                                                                        domain::SteadyTimePoint         now) const;
    [[nodiscard]] domain::Result<domain::LocalAssetId> validatePlaybackRef(const PlaybackRef&              playbackRef,
                                                                           const domain::OperationContext& context,
                                                                           domain::SteadyTimePoint         now) const;
    /// Invalidate all references for the asset. Retains only the initiating reference for cleanup retries.
    [[nodiscard]] domain::Result<domain::LocalAssetId>
    revoke(const AssetRef& assetRef, const domain::OperationContext& context, domain::SteadyTimePoint now);
    /// Suspend the asset for this provider, even without a live reference. The host checks saved ownership.
    [[nodiscard]] domain::Result<void> suspendAsset(domain::LocalAssetId asset, const domain::OperationContext& context,
                                                    domain::SteadyTimePoint now);
    /// Invalidate any live references after durable denial. Drop a reference-free marker; a retry alias is evictable.
    void confirmRevocation(domain::LocalAssetId asset, const domain::ProviderId& provider);
    /// Release the in-memory retry record after completion or a definitive ownership refusal.
    void finishRevocation(domain::LocalAssetId asset, const domain::ProviderId& provider);

private:
    friend class LocalMediaHost;
    void discardUnpublished(const AssetRef& assetRef);
    [[nodiscard]] bool isRevocationConfirmed(domain::LocalAssetId asset, const domain::ProviderId& provider) const;
    struct State;
    std::unique_ptr<State> state_;
};

/// Host boundary for the official local-file Provider.
/// Implementations own paths and file handles; Providers receive only opaque refs.
class LocalMediaHost {
public:
    using ByteStream = std::unique_ptr<audio::IByteStream>;

    virtual ~LocalMediaHost() = default;

    /// Records an explicit user selection and issues a Provider-bound assetRef.
    /// An unconfirmed activation returns OutcomeUnknown with localAssetId for trusted Core to recheck or revoke.
    /// If activation commits but the reference can no longer be delivered, returns
    /// local_media.authorization_committed_reference_unavailable with localAssetId for trusted Core recovery.
    [[nodiscard]] domain::Result<LocalMediaGrant> authorize(const LocalFileSelection&       selection,
                                                            const domain::OperationContext& context);

    /// Trusted Core only; never expose this entry point or its input as authority to a plugin.
    /// Issues a reference for a new operation after checking the saved authorization and current file identity.
    [[nodiscard]] domain::Result<AssetRef> reissueAssetRef(domain::LocalAssetId            asset,
                                                           const domain::OperationContext& context);

    /// Reads allowlisted metadata after rechecking the capability grant and file identity.
    [[nodiscard]] domain::Result<LocalMediaDescription> describe(const AssetRef&                 assetRef,
                                                                 const domain::OperationContext& context);

    /// Issues a fresh playbackRef for one operation; refs are not persistent storage.
    [[nodiscard]] domain::Result<PlaybackRef> createPlaybackRef(const AssetRef&                 assetRef,
                                                                const domain::OperationContext& context);

    /// Rechecks capability binding before and after file I/O. The final check is the handoff point;
    /// the playback owner is responsible for cancellation after handoff.
    [[nodiscard]] domain::Result<ByteStream> openStream(const PlaybackRef&              playbackRef,
                                                        const domain::OperationContext& context);

    /// Revocation invalidates all references to the asset before cleanup. If cleanup fails, a cached initiating
    /// reference may retry cleanup. The trusted stable-ID path also works after eviction or restart.
    [[nodiscard]] domain::Result<void> revoke(const AssetRef& assetRef, const domain::OperationContext& context);
    /// Trusted Core only. Revoke or resume cleanup by saved ID, without reading or reauthorizing the file.
    [[nodiscard]] domain::Result<void> revokeAsset(domain::LocalAssetId asset, const domain::OperationContext& context);

protected:
    // Allow a monotonic test clock without weakening the checks at the public boundary.
    using Clock = domain::SteadyTimePoint (*)() noexcept;
    explicit LocalMediaHost(Clock                     clock = domain::SteadyTimePoint::clock::now,
                            LocalMediaCapabilityStore store = LocalMediaCapabilityStore{})
        : clock_(clock), capabilityStore_(std::move(store)) {}

    /// Stage a new, inactive record. It must not be usable via reissue or file access, even after restart.
    /// Use a new asset ID, or an isolated staging record that does not change any existing active grant.
    [[nodiscard]] virtual domain::Result<LocalMediaDescription>
    doPrepareAuthorization(const LocalFileSelection& selection, const domain::OperationContext& context) = 0;
    /// Promote the staged authorization durably, only after the host has reserved its reference.
    /// An ordinary error means the record remains inactive; use OutcomeUnknown if commit cannot be confirmed.
    [[nodiscard]] virtual domain::Result<void> doActivateAuthorization(domain::LocalAssetId            asset,
                                                                       const domain::OperationContext& context) = 0;
    /// Discard only staged (inactive) data; cleanup must also work after cancellation or expiry.
    [[nodiscard]] virtual domain::Result<void> doRollbackAuthorize(const LocalMediaDescription&    description,
                                                                   const domain::OperationContext& context) = 0;
    /// Check stored authorization, including Provider ownership and current file identity. Does not grant access itself.
    /// Only an explicitly active record may pass; pending/revoked or unreadable records fail closed.
    [[nodiscard]] virtual domain::Result<void> doCheckAuthorization(domain::LocalAssetId            asset,
                                                                    const domain::OperationContext& context) = 0;
    // File I/O hooks may overlap authorization changes. Implementations must synchronize shared backend state
    // and must not reenter public Host methods from authorization hooks.
    [[nodiscard]] virtual domain::Result<LocalMediaDescription> doDescribe(domain::LocalAssetId            asset,
                                                                           const domain::OperationContext& context) = 0;
    [[nodiscard]] virtual domain::Result<ByteStream> doOpenStream(domain::LocalAssetId            asset,
                                                                  const domain::OperationContext& context)          = 0;
    /// Atomically verify saved ownership and durably deny new access, recording cleanup as pending.
    /// Must not inspect the file; success requires a committed or already committed denial for this provider.
    /// A missing record or different owner must return NotFound or Forbidden, respectively.
    [[nodiscard]] virtual domain::Result<void> doPersistRevocation(domain::LocalAssetId            asset,
                                                                   const domain::OperationContext& context) = 0;
    /// Read saved ownership and confirm whether denial is durable for this provider. Never mutate or inspect the file.
    /// A true result must mean cleanup can proceed without a new write to deny access.
    /// A missing record or different owner must return NotFound or Forbidden, respectively.
    [[nodiscard]] virtual domain::Result<bool> doIsRevocationPersisted(domain::LocalAssetId            asset,
                                                                       const domain::OperationContext& context) = 0;
    /// Finish backend cleanup and mark it complete without restoring access. Must be safe to retry after restart.
    [[nodiscard]] virtual domain::Result<void> doCleanupRevokedAsset(domain::LocalAssetId            asset,
                                                                     const domain::OperationContext& context) = 0;

    /// Only Host implementations can issue opaque refs; callers cannot forge them from strings.
    [[nodiscard]] static domain::Result<AssetRef> issueAssetRef(std::string value) {
        if (value.empty()) {
            return std::unexpected(domain::ServiceError{
                .code        = domain::ErrorCode::InvalidArgument,
                .messageKey  = "local_media.empty_ref",
                .safeDetails = {},
            });
        }
        return AssetRef{std::move(value)};
    }
    [[nodiscard]] static domain::Result<PlaybackRef> issuePlaybackRef(std::string value) {
        if (value.empty()) {
            return std::unexpected(domain::ServiceError{
                .code        = domain::ErrorCode::InvalidArgument,
                .messageKey  = "local_media.empty_ref",
                .safeDetails = {},
            });
        }
        return PlaybackRef{std::move(value)};
    }

private:
    [[nodiscard]] domain::Result<void> completeRevocation(domain::LocalAssetId            asset,
                                                          const domain::OperationContext& context);
    [[nodiscard]] domain::Result<void> cleanupRevocation(domain::LocalAssetId            asset,
                                                         const domain::OperationContext& context);
    Clock                     clock_;
    LocalMediaCapabilityStore capabilityStore_;
    std::mutex                authorizationMutex_;
};

}  // namespace toneferry::core::plugin
