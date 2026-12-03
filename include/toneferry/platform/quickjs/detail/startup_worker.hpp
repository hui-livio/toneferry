#pragma once

#include "toneferry/core/plugin/official_plugin_package.hpp"

#include <array>
#include <cstdint>

namespace toneferry::platform::quickjs::detail {

inline constexpr std::uint32_t startupProtocolVersion = 1;

// Private protocol between the app and the worker built with it; native byte order.
struct StartupRequest {
    std::uint32_t                  version;
    std::uint32_t                  archiveSize;
    std::uint32_t                  parentPid;
    core::plugin::Ed25519PublicKey key;
};

// Do not transmit raw JS errors or use domain enum ordinals on the wire.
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

[[nodiscard]] core::domain::Result<void> runOfficialPluginStartup(std::span<const std::byte>            archive,
                                                                  const core::plugin::Ed25519PublicKey& officialKey);

}  // namespace toneferry::platform::quickjs::detail
