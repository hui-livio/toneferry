export module ToneFerry.Platform.QuickJS.Protocol;

import std;
import ToneFerry.Core.Plugin;

export namespace tone_ferry::platform::quickjs::detail {

inline constexpr std::uint32_t kStartupProtocolVersion{2};

enum class StartupMode : std::uint32_t { Check = 0, Session = 1 };
enum class SessionCommand : std::uint8_t { Shutdown = 1 };

/**
 * @brief Carries a request over the private startup worker protocol.
 * zh_CN: 协议仅在应用与同时构建的 Worker 之间使用，按本机字节序传输。
 */
struct StartupRequest {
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
enum class StartupStatus : std::uint8_t {
    Ok = 0,
    IntegrityFailure,
    Unsupported,
    Forbidden,
    PluginFailure,
    InvalidState,
};

struct StartupReply {
    std::uint8_t         version_;
    StartupStatus        status_;
    std::array<char, 94> messageKey_{};
};

static_assert(sizeof(StartupRequest) == 48 && sizeof(StartupReply) == 96);

} /* namespace tone_ferry::platform::quickjs::detail */
