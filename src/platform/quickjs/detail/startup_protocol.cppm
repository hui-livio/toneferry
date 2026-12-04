export module toneferry.platform.quickjs.protocol;

import std;
import toneferry.core.plugin;

export namespace toneferry::platform::quickjs::detail {

inline constexpr std::uint32_t startupProtocolVersion = 1;

/**
 * @brief Carries a request over the private startup worker protocol.
 * zh_CN: 协议仅在应用与同时构建的 Worker 之间使用，按本机字节序传输。
 */
struct StartupRequest {
    std::uint32_t                  version;
    std::uint32_t                  archiveSize;
    std::uint32_t                  parentPid;
    core::plugin::Ed25519PublicKey key;
};

/**
 * @brief Defines stable startup status values on the wire.
 * zh_CN: 不得传输原始 JS 错误或直接使用领域错误枚举的整数值。
 */
enum class StartupStatus : std::uint8_t {
    Ok = 0,
    IntegrityFailure,
    Unsupported,
    Forbidden,
    PluginFailure,
    InvalidState,
};

struct StartupReply {
    std::uint8_t         version;
    StartupStatus        status;
    std::array<char, 94> messageKey{};
};

static_assert(sizeof(StartupRequest) == 44 && sizeof(StartupReply) == 96);

} /* namespace toneferry::platform::quickjs::detail */
