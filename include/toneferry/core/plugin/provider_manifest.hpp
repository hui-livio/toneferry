#pragma once

#include "toneferry/core/domain/service_error.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace toneferry::core::plugin {

enum class ProviderMode : std::uint8_t {
    LocalOnly,
    Remote,
    Hybrid,
};

enum class ProviderCapability : std::uint8_t {
    ImportLocal,
    Search,
    TrackDetail,
    Playback,
    Lyrics,
    Auth,
};

struct ProviderRuntime {
    std::string name;
    std::string version;
};

struct ProviderApiVersions {
    std::string                host;
    std::string                provider;
    std::optional<std::string> auth;
};

struct NetworkPermission {
    std::vector<std::string> hosts;
    std::vector<std::string> methods;
    std::uint64_t            maxResponseBytes = 0;
};

struct StoragePermission {
    std::uint64_t quotaBytes = 0;
    std::uint32_t maxKeys    = 0;
};

struct AccountPermission {
    bool profile = false;
    bool refresh = false;
    bool signing = false;
};

struct ProviderPermissions {
    std::optional<NetworkPermission> network    = std::nullopt;
    std::optional<StoragePermission> storage    = std::nullopt;
    std::optional<AccountPermission> account    = std::nullopt;
    bool                             localMedia = false;
};

/// In-memory form of the signed Manifest fields required before runtime loading.
/// JSON parsing and signature verification remain PluginManager responsibilities.
struct ProviderManifest {
    std::uint32_t                   manifestVersion = 1;
    std::string                     id;
    std::string                     version;
    std::string                     displayName;
    ProviderMode                    mode = ProviderMode::Remote;
    ProviderRuntime                 runtime;
    ProviderApiVersions             api;
    std::string                     entry;
    std::optional<std::string>      authEntry;
    std::vector<ProviderCapability> capabilities;
    ProviderPermissions             permissions;
    std::optional<std::string>      license = std::nullopt;
    std::vector<std::string>        authMethods{};
    std::optional<std::string>      language        = std::nullopt;
    std::optional<std::string>      typeDefinitions = std::nullopt;
    std::string                     signerKeyId;
};

[[nodiscard]] domain::Result<void> validateManifest(const ProviderManifest& manifest);
[[nodiscard]] domain::Result<ProviderManifest> parseManifestJson(std::string_view json);
/// JCS bytes for a valid v1 manifest. Canonicalize the original JSON, not a projected DTO.
[[nodiscard]] domain::Result<std::string> canonicalManifestJson(std::string_view json);

}  // namespace toneferry::core::plugin
