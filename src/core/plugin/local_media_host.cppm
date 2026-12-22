export module ToneFerry.Core.Plugin:LocalMediaHost;

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;

export namespace tone_ferry::core::plugin
{

class LocalMediaHost;
class LocalMediaCapabilityStore;

/**
 * @brief Represents an opaque asset capability.
 * zh_CN: 引用由宿主签发，引用值不是文件系统路径或文件描述符。
 */
class AssetRef
{
public:
    AssetRef(AssetRef&&) noexcept            = default;
    AssetRef& operator=(AssetRef&&) noexcept = default;
    AssetRef(const AssetRef&)                = default;
    AssetRef& operator=(const AssetRef&)     = default;

    [[nodiscard]] bool empty() const noexcept
    {
        return value_.empty();
    }

    bool operator==(const AssetRef&) const = default;

private:
    explicit AssetRef(std::string value) : value_(std::move(value))
    {
    }

    friend class LocalMediaHost;
    friend class LocalMediaCapabilityStore;
    std::string value_;
};

/**
 * @brief Represents a short-lived playback capability.
 * zh_CN: 短期引用只用于一次播放尝试。
 */
class PlaybackRef
{
public:
    PlaybackRef(PlaybackRef&&) noexcept            = default;
    PlaybackRef& operator=(PlaybackRef&&) noexcept = default;
    PlaybackRef(const PlaybackRef&)                = default;
    PlaybackRef& operator=(const PlaybackRef&)     = default;

    [[nodiscard]] bool empty() const noexcept
    {
        return value_.empty();
    }

    bool operator==(const PlaybackRef&) const = default;

private:
    explicit PlaybackRef(std::string value) : value_(std::move(value))
    {
    }

    friend class LocalMediaHost;
    friend class LocalMediaCapabilityStore;
    std::string value_;
};

/** en: A trusted picker selection. The optional lyrics path must come from the same explicit selection,
 * never from directory discovery or a plugin. The Arch host only associates a regular, exact-name .lrc sibling;
 * an ineligible companion does not deny the audio grant. Neither path crosses into JavaScript.
 * zh_CN: 可信文件选择器的选件。可选歌词路径必须来自同一次明确选件，不得通过扫描或插件取得。Arch 宿主只关联
 * 同目录、同主体名称的普通 .lrc 文件；伴随文件不符合条件不影响音频授权。两个路径均不传给 JS。 */
struct LocalFileSelection
{
    std::filesystem::path                path_;
    std::string                          displayName_;
    std::optional<std::filesystem::path> selectedLyrics_{};
};

/**
 * @brief Identifies a selected local file.
 * zh_CN: 稳定的文件身份用于发现文件被替换、删除或权限发生变化；向 Provider 提供的身份信息不含路径。
 */
struct LocalFileIdentity
{
    std::string                deviceId_;
    std::string                inode_;
    std::uint64_t              size_       = 0;
    std::int64_t               modifiedNs_ = 0;
    std::optional<std::string> contentFingerprint_;

    bool operator==(const LocalFileIdentity&) const = default;
};

enum class LocalIdentityMatchMode : std::uint8_t
{
    MetadataOnly,
    RequireFingerprint,
};

/**
 * @brief Compares two local file identities.
 * zh_CN: 默认比较设备、inode、大小和修改时间；也可要求双方都提供且匹配内容指纹。
 */
[[nodiscard]] bool
matches_local_file_identity(const LocalFileIdentity& expected, const LocalFileIdentity& actual,
                            LocalIdentityMatchMode mode = LocalIdentityMatchMode::MetadataOnly) noexcept;

struct LocalMediaDescription
{
    domain::LocalAssetId asset_;
    std::string          displayName_;
    std::string          mediaType_;
    std::uint64_t        sizeBytes_ = 0;
};

struct LocalMediaGrant
{
    domain::LocalAssetId  asset_;
    AssetRef              assetRef_;
    LocalMediaDescription description_;
};

/**
 * @brief Extracts the Provider scope from an operation context.
 * zh_CN: 宿主必须拒绝没有明确绑定 Provider 的调用。
 */
[[nodiscard]] inline domain::Result<domain::ProviderId> require_provider(const domain::OperationContext& context)
{
    if (!context.provider_.has_value() || context.provider_->value().empty())
    {
        return std::unexpected(domain::ServiceError{
            .code_        = domain::ErrorCode::InvalidArgument,
            .messageKey_  = "operation.provider_required",
            .operation_   = context.operationId_,
            .safeDetails_ = {},
        });
    }
    return *context.provider_;
}

/**
 * @brief Validates the context for a local media operation.
 * zh_CN: 开始宿主操作前检查 Provider 绑定、取消状态与截止时间。
 */
[[nodiscard]] inline domain::Result<void> validate_local_media_context(const domain::OperationContext& context,
                                                                       domain::SteadyTimePoint         now)
{
    const auto provider = require_provider(context);
    if (!provider.has_value())
    {
        return std::unexpected(provider.error());
    }
    return context.check_active(now);
}

/**
 * @brief Validates the context for a local playback operation.
 * zh_CN: 除常规宿主操作检查外，播放调用还必须绑定播放会话与播放代次。
 */
[[nodiscard]] inline domain::Result<void> validate_local_playback_context(const domain::OperationContext& context,
                                                                          domain::SteadyTimePoint         now)
{
    const auto active = validate_local_media_context(context, now);
    if (!active.has_value())
    {
        return active;
    }
    if (!context.playbackSessionId_.has_value() || !context.playbackGeneration_.has_value())
    {
        return std::unexpected(domain::ServiceError{
            .code_        = domain::ErrorCode::InvalidArgument,
            .messageKey_  = "playback.scope_required",
            .provider_    = context.provider_,
            .operation_   = context.operationId_,
            .safeDetails_ = {},
        });
    }
    return {};
}

/**
 * @brief Stores in-memory local media capabilities.
 * zh_CN: 每个已签发的引用都绑定 Provider 和操作；播放引用还绑定播放会话与代次。
 */
class LocalMediaCapabilityStore
{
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
    create_playback_ref(const AssetRef& assetRef, const domain::OperationContext& context, domain::SteadyTimePoint now);
    [[nodiscard]] domain::Result<domain::LocalAssetId> validate_asset_ref(const AssetRef&                 assetRef,
                                                                          const domain::OperationContext& context,
                                                                          domain::SteadyTimePoint         now) const;
    [[nodiscard]] domain::Result<domain::LocalAssetId> validate_playback_ref(const PlaybackRef& playbackRef,
                                                                             const domain::OperationContext& context,
                                                                             domain::SteadyTimePoint         now) const;
    /**
     * @brief Invalidates every reference to an asset.
     * zh_CN: 仅保留发起本次撤销的引用，用于重试清理。
     */
    [[nodiscard]] domain::Result<domain::LocalAssetId>
    revoke(const AssetRef& assetRef, const domain::OperationContext& context, domain::SteadyTimePoint now);
    /**
     * @brief Suspends an asset for a Provider.
     * zh_CN: 即使没有活跃引用也可暂停访问；宿主负责核对已保存的归属。
     */
    [[nodiscard]] domain::Result<void>
    suspend_asset(domain::LocalAssetId asset, const domain::OperationContext& context, domain::SteadyTimePoint now);
    /**
     * @brief Updates in-memory references after durable denial.
     * zh_CN: 使仍活跃的引用全部失效；删除无引用的标记，有引用的重试别名可以淘汰。
     */
    void confirm_revocation(domain::LocalAssetId asset, const domain::ProviderId& provider);
    /**
     * @brief Releases the in-memory revocation retry record.
     * zh_CN: 清理完成或者确认当前 Provider 无权操作后，释放内存中的重试记录。
     */
    void finish_revocation(domain::LocalAssetId asset, const domain::ProviderId& provider);

private:
    friend class LocalMediaHost;
    void release_operation_refs(domain::OperationId operation);
    void discard_unpublished(const AssetRef& assetRef);
    void discard_unpublished(const PlaybackRef& playbackRef);
    [[nodiscard]] bool is_revocation_confirmed(domain::LocalAssetId asset, const domain::ProviderId& provider) const;
    struct State;
    std::unique_ptr<State> state_;
};

/**
 * @brief Defines the host boundary for the official local-file Provider.
 * zh_CN: 路径和文件句柄由宿主实现持有；Provider 只接收不透明引用。
 */
class LocalMediaHost
{
public:
    using ByteStream = std::unique_ptr<audio::IByteStream>;

    /** en: Distinguishes bytes of a co-selected UTF-8 file from the authorized audio container.
     * zh_CN: 区分同选的 UTF-8 歌词文件与已授权的音频容器字节。 */
    enum class LyricsInputKind : std::uint8_t
    {
        Embedded,
        Sidecar,
    };

    /** en: Host-only, path-free cache identity for one authorized asset and input revision. It is not a grant.
     * zh_CN: 仅供宿主使用，不含路径，标识一个已授权资产及其输入版本；不能用于授权。 */
    struct LyricsCacheKey
    {
        domain::ProviderId   provider_;
        domain::LocalAssetId asset_;
        LyricsInputKind      kind_;
        std::string          revision_;

        bool operator==(const LyricsCacheKey&) const = default;
    };

    /** en: Host-only synchronous reader. The stream starts at zero and all inputs are borrowed only for
     * this call. A key allows looking up a cached value but does not replace the enclosing authorization.
     * Return only owned, bounded lyrics text or a structured error.
     * zh_CN: 仅供宿主使用的同步读取器。流位于字节零，输入只在调用期间借用。可用键查询缓存，但不能代替外层授权。
     * 只返回有字节上限的自有歌词文本或结构化错误。 */
    using LyricsReader = std::function<domain::Result<std::string>(LyricsInputKind, audio::IByteStream&,
                                                                   const std::optional<LyricsCacheKey>&)>;

    virtual ~LocalMediaHost() = default;

    /**
     * @brief Authorizes an explicit file selection and issues an asset reference.
     * zh_CN: 记录用户明确选择的文件，并签发绑定 Provider 的 assetRef。
     * zh_CN: 如果无法确认授权已激活，返回带 localAssetId 的 OutcomeUnknown，以便可信 Core 重新核验或撤销。
     * zh_CN: 已提交授权但无法交付引用时，返回 local_media.authorization_committed_reference_unavailable。
     * zh_CN: 此错误附带 localAssetId，由可信 Core 恢复。
     */
    [[nodiscard]] domain::Result<LocalMediaGrant> authorize(const LocalFileSelection&       selection,
                                                            const domain::OperationContext& context);

    /**
     * @brief Reissues an asset reference for a new operation.
     * zh_CN: 仅供可信 Core 调用；不得把此入口或其输入当作权限交给插件。
     * zh_CN: 签发前检查已保存的授权和当前文件身份。
     */
    [[nodiscard]] domain::Result<AssetRef> reissue_asset_ref(domain::LocalAssetId            asset,
                                                             const domain::OperationContext& context);

    /** en: Trusted owner only: once work for this operation has settled, release its transient references.
     * Repeated calls are harmless; saved authorizations and revocation records are unchanged.
     * zh_CN: 仅供可信拥有者在该操作收尾后释放其临时引用。可重复调用，不影响已存授权与撤销记录。
     */
    void release_operation_refs(domain::OperationId operation);

    /**
     * @brief Reads allowlisted metadata for a local asset.
     * zh_CN: 读取前重新核验引用授权与文件身份；宿主在交付结果前再次校验引用。
     */
    [[nodiscard]] domain::Result<LocalMediaDescription> describe(const AssetRef&                 assetRef,
                                                                 const domain::OperationContext& context);

    /**
     * @brief Issues a fresh playback reference.
     * zh_CN: playbackRef 只用于一次操作，不写入持久化存储。
     */
    [[nodiscard]] domain::Result<PlaybackRef> create_playback_ref(const AssetRef&                 assetRef,
                                                                  const domain::OperationContext& context);

    /** 仅供可信宿主释放未交付的播放引用。取消或到期后仍可清理，不撤销资产授权。 */
    void discard_unpublished_playback_ref(const PlaybackRef& playbackRef);

    /**
     * @brief Opens a checked stream for local playback.
     * zh_CN: 在文件 I/O 前后重新检查引用绑定。最后一次检查是交接点，交接后由播放任务的拥有者负责响应取消。
     */
    [[nodiscard]] domain::Result<ByteStream> open_stream(const PlaybackRef&              playbackRef,
                                                         const domain::OperationContext& context);

    /** en: On Plugin, let a trusted importer borrow a dedicated stream synchronously. Never expose this
     * callback to JS or retain the stream. Publish its output only on success after authorization and
     * cancellation are rechecked. Reader exceptions propagate to the caller.
     * zh_CN: 在 Plugin 域由可信导入器同步借用独立流。不得向 JS 暴露此回调或保存流。
     * 仅在复核授权和取消状态成功后发布结果，读取器异常由调用者处理。 */
    [[nodiscard]] domain::Result<void> inspect_metadata(const AssetRef&                                 assetRef,
                                                        const domain::OperationContext&                 context,
                                                        const std::function<void(audio::IByteStream&)>& reader);

    /** en: Trusted host only, on Plugin (never Audio). Reads lyrics using an asset reference in the same operation;
     * requires no playback reference and does not start or change playback. Cancellation, expiry and revocation
     * are rechecked before delivering text. Reader exceptions propagate to the trusted caller.
     * zh_CN: 仅供可信宿主在 Plugin 域调用，不在 Audio 域执行。用同一操作的资产引用读取歌词，无需播放引用，
     * 不起播也不改变播放。交付前复验取消、到期与撤销。读取器抛出的异常由可信调用方处理。 */
    [[nodiscard]] domain::Result<std::string>
    read_lyrics(const AssetRef& assetRef, const domain::OperationContext& context, const LyricsReader& reader);

    /**
     * @brief Revokes access and cleans up the asset.
     * zh_CN: 清理前使资产的所有引用失效。清理失败时，可用仍在缓存中的发起引用重试。
     * zh_CN: 可信的稳定 ID 入口在缓存淘汰后或进程重启后仍可使用。
     */
    [[nodiscard]] domain::Result<void> revoke(const AssetRef& assetRef, const domain::OperationContext& context);
    /**
     * @brief Revokes or resumes cleanup by saved asset ID.
     * zh_CN: 仅供可信 Core 调用；不读取文件，也不重新授予文件访问权限。
     */
    [[nodiscard]] domain::Result<void> revoke_asset(domain::LocalAssetId            asset,
                                                    const domain::OperationContext& context);

protected:
    /**
     * @brief Provides a monotonic clock for host checks.
     * zh_CN: 测试可替换时钟，但不得放宽公开接口的校验。
     */
    using Clock = std::move_only_function<domain::SteadyTimePoint() const noexcept>;

    explicit LocalMediaHost(Clock                     clock = domain::SteadyTimePoint::clock::now,
                            LocalMediaCapabilityStore store = LocalMediaCapabilityStore{})
        : clock_(std::move(clock)), capabilityStore_(std::move(store))
    {
    }

    /**
     * @brief Stages a new inactive authorization record.
     * zh_CN: 暂存记录不能用于重签引用或访问文件，进程重启也不例外。
     * zh_CN: 使用新的资产 ID，或使用不会改动任何现有活动授权的隔离记录。
     */
    [[nodiscard]] virtual domain::Result<LocalMediaDescription>
    do_prepare_authorization(const LocalFileSelection& selection, const domain::OperationContext& context) = 0;
    /**
     * @brief Commits a staged authorization.
     * zh_CN: 仅在宿主预留引用之后，才将暂存授权持久化为活动状态。
     * zh_CN: 普通错误表示记录仍未激活；无法确认提交结果时返回 OutcomeUnknown。
     */
    [[nodiscard]] virtual domain::Result<void> do_activate_authorization(domain::LocalAssetId            asset,
                                                                         const domain::OperationContext& context) = 0;
    /**
     * @brief Discards a staged authorization.
     * zh_CN: 只清理暂存且未激活的数据；操作取消或到期后也必须能清理。
     */
    [[nodiscard]] virtual domain::Result<void> do_rollback_authorize(const LocalMediaDescription&    description,
                                                                     const domain::OperationContext& context) = 0;
    /**
     * @brief Checks stored authorization and current file identity.
     * zh_CN: 校验 Provider 归属与文件身份，但本身不授予访问权限。
     * zh_CN: 只有明确激活的授权才能通过；待定、已撤销或不可读取的记录一律拒绝。
     */
    [[nodiscard]] virtual domain::Result<void> do_check_authorization(domain::LocalAssetId            asset,
                                                                      const domain::OperationContext& context) = 0;
    /**
     * @brief Reads metadata through a backend file I/O hook.
     * zh_CN: 读取元数据和开流都可能与授权变更并行。实现必须同步共享的后端状态。
     * zh_CN: 不得从授权钩子重入公开宿主接口。
     */
    [[nodiscard]] virtual domain::Result<LocalMediaDescription>
    do_describe(domain::LocalAssetId asset, const domain::OperationContext& context)                         = 0;
    [[nodiscard]] virtual domain::Result<ByteStream> do_open_stream(domain::LocalAssetId            asset,
                                                                    const domain::OperationContext& context) = 0;

    /** en: Owned, checked input. For cacheable input, supply a revision from the open file and a validator
     * that checks that same revision at its authorized location before delivering any successful result.
     * The default input is not cacheable. The validator must not call back into LocalMediaHost.
     * zh_CN: 已验权的自有输入。可缓存输入须提供从打开的文件取得的版本，以及在交付成功结果前验证授权位置仍对应
     * 该版本的校验器。默认不可缓存；校验器不得重入 LocalMediaHost。 */
    struct LyricsInput
    {
        LyricsInputKind                                 kind_;
        ByteStream                                      stream_;
        std::optional<std::string>                      revision_{};
        std::move_only_function<domain::Result<void>()> validate_{};
    };

    /** en: Open an authorized lyrics input at zero without retaining callbacks or creating a playback grant.
     * zh_CN: 打开位于字节零的已授权歌词输入，不持有回调，不签发播放授权。 */
    [[nodiscard]] virtual domain::Result<LyricsInput> do_open_lyrics_input(domain::LocalAssetId            asset,
                                                                           const domain::OperationContext& context);

    /**
     * @brief Persists a denial of access and schedules cleanup.
     * zh_CN: 在同一原子操作中核对已保存的归属、持久化拒绝访问并记录待清理状态，不得检查实际文件。
     * zh_CN: 只有当前 Provider 的拒绝已提交或此前就已提交时才算成功；记录不存在返回 NotFound，归属不符返回 Forbidden。
     */
    [[nodiscard]] virtual domain::Result<void> do_persist_revocation(domain::LocalAssetId            asset,
                                                                     const domain::OperationContext& context) = 0;
    /**
     * @brief Checks for a durable denial of access.
     * zh_CN: 读取已保存的归属，确认当前 Provider 的访问拒绝已持久化；不修改记录，也不检查实际文件。
     * zh_CN: 只有无需再写入拒绝记录即可清理时才返回 true；记录不存在返回 NotFound，归属不符返回 Forbidden。
     */
    [[nodiscard]] virtual domain::Result<bool> do_is_revocation_persisted(domain::LocalAssetId            asset,
                                                                          const domain::OperationContext& context) = 0;
    /**
     * @brief Completes cleanup of a revoked asset.
     * zh_CN: 完成后端清理并标记完成，不恢复访问权限；进程重启后也必须能安全重试。
     */
    [[nodiscard]] virtual domain::Result<void> do_cleanup_revoked_asset(domain::LocalAssetId            asset,
                                                                        const domain::OperationContext& context) = 0;

    /**
     * @brief Creates an opaque reference inside the host.
     * zh_CN: 只有宿主实现能签发不透明引用，调用方不能用字符串伪造。
     */
    [[nodiscard]] static domain::Result<AssetRef> issue_asset_ref(std::string value)
    {
        if (value.empty())
        {
            return std::unexpected(domain::ServiceError{
                .code_        = domain::ErrorCode::InvalidArgument,
                .messageKey_  = "local_media.empty_ref",
                .safeDetails_ = {},
            });
        }
        return AssetRef{std::move(value)};
    }

    [[nodiscard]] static domain::Result<PlaybackRef> issue_playback_ref(std::string value)
    {
        if (value.empty())
        {
            return std::unexpected(domain::ServiceError{
                .code_        = domain::ErrorCode::InvalidArgument,
                .messageKey_  = "local_media.empty_ref",
                .safeDetails_ = {},
            });
        }
        return PlaybackRef{std::move(value)};
    }

private:
    [[nodiscard]] domain::Result<void> complete_revocation(domain::LocalAssetId            asset,
                                                           const domain::OperationContext& context);
    [[nodiscard]] domain::Result<void> cleanup_revocation(domain::LocalAssetId            asset,
                                                          const domain::OperationContext& context);
    Clock                     clock_;
    LocalMediaCapabilityStore capabilityStore_;
    std::mutex                authorizationMutex_;
};

} /* namespace tone_ferry::core::plugin */
