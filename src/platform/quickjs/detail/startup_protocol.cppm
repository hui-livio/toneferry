export module ToneFerry.Platform.QuickJS.Protocol;

import std;
import ToneFerry.Core.Plugin;

export namespace tone_ferry::platform::quickjs::detail
{

inline constexpr std::uint32_t kStartupProtocolVersion{8};
inline constexpr std::size_t   kProviderVersionMaxBytes{64 * 1024};

enum class StartupMode : std::uint32_t
{
    Check   = 0,
    Session = 1
};
enum class SessionCommand : std::uint8_t
{
    Shutdown = 1,
    ImportLocal,
    ResolvePlayback,
    GetLyrics,
    Search
};
enum class ProviderEvent : std::uint8_t
{
    HostCall = 1,
    Complete,
    StorageGet,
    StorageApply
};

/** en: Per-call storage capabilities; write is never advertised without read.
 * zh_CN: 单次调用的存储授权位；不允许只写不读。 */
inline constexpr std::uint8_t kStorageRead{1};
inline constexpr std::uint8_t kStorageWrite{2};

/** en: Bound the operation count and total key plus value bytes before allocating any payload.
 * zh_CN: 在分配载荷前限制操作数量以及键和值的总字节数。 */
inline constexpr std::uint32_t kStorageBatchMax{128};
inline constexpr std::uint32_t kStorageBatchBytes{1024 * 1024};
inline constexpr std::uint32_t kStorageKeyMax{4096};
inline constexpr std::uint32_t kStorageValueMax{256 * 1024};
inline constexpr std::uint32_t kStorageMissing{std::numeric_limits<std::uint32_t>::max()};
inline constexpr std::uint32_t kStorageError{std::numeric_limits<std::uint32_t>::max() - 1};

enum class LogEvent : std::uint8_t
{
    None,
    Initialized,
    Imported,
    PlaybackResolved,
    Disposed
};

[[nodiscard]] constexpr std::string_view log_name(LogEvent event) noexcept
{
    switch (event)
    {
    case LogEvent::Initialized:
        return "provider.initialized";
    case LogEvent::Imported:
        return "local_media.imported";
    case LogEvent::PlaybackResolved:
        return "local_media.playback_resolved";
    case LogEvent::Disposed:
        return "provider.disposed";
    default:
        return {};
    }
}

/** UUID 文本形式的临时别名，仅在当前业务调用有效。 */
using MediaTicket = std::array<char, 36>;

/** 本地 Host API 回包。成功时返回显示标题和资产 ID，或播放引用的临时别名。 */
struct MediaReply
{
    std::uint32_t          titleSize_{};
    std::uint8_t           ok_{};
    std::uint8_t           retryable_{};
    std::uint8_t           userActionRequired_{};
    std::uint8_t           reserved_{};
    MediaTicket            value_{};
    std::array<char, 64>   code_{};
    std::array<char, 128>  messageKey_{};
    std::array<char, 4096> title_{};
};

static_assert(sizeof(MediaReply) == 4332);

/**
 * @brief Carries a request over the private startup worker protocol.
 * zh_CN: 协议仅在应用与同时构建的 Worker 之间使用，按本机字节序传输。
 */
struct StartupRequest
{
    std::uint32_t                  version_;
    std::uint32_t                  archiveSize_;
    std::uint32_t                  parentPid_;
    StartupMode                    mode_;
    core::plugin::Ed25519PublicKey key_;
};

/**
 * @brief Defines stable startup status values on the wire.
 * zh_CN: 不得传输原始 JS 错误或直接使用领域错误枚举的整数值。
 */
enum class StartupStatus : std::uint8_t
{
    Ok = 0,
    IntegrityFailure,
    Unsupported,
    Forbidden,
    PluginFailure,
    InvalidState,
};

struct StartupReply
{
    std::uint32_t        providerVersionSize_{};
    std::uint8_t         version_;
    StartupStatus        status_;
    LogEvent             log_{};
    std::uint8_t         reserved_{};
    std::array<char, 94> messageKey_{};
    std::array<char, 2>  padding_{};
};

static_assert(sizeof(StartupRequest) == 48 && sizeof(StartupReply) == 104);

} /* namespace tone_ferry::platform::quickjs::detail */
