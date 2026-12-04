export module ToneFerry.Core.Plugin:ProviderManifest;

import std;
import ToneFerry.Core.Domain;

export namespace tone_ferry::core::plugin {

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
    std::string name_;
    std::string version_;
};

struct ProviderApiVersions {
    std::string                host_;
    std::string                provider_;
    std::optional<std::string> auth_;
};

struct NetworkPermission {
    std::vector<std::string> hosts_;
    std::vector<std::string> methods_;
    std::uint64_t            maxResponseBytes_ = 0;
};

struct StoragePermission {
    std::uint64_t quotaBytes_ = 0;
    std::uint32_t maxKeys_    = 0;
};

struct AccountPermission {
    bool profile_ = false;
    bool refresh_ = false;
    bool signing_ = false;
};

struct ProviderPermissions {
    std::optional<NetworkPermission> network_    = std::nullopt;
    std::optional<StoragePermission> storage_    = std::nullopt;
    std::optional<AccountPermission> account_    = std::nullopt;
    bool                             localMedia_ = false;
};

/**
 * @brief Represents the signed Manifest fields required for loading.
 * zh_CN: 保存运行时加载前所需的已签名 Manifest 字段；JSON 解析和验签由 PluginManager 负责。
 */
struct ProviderManifest {
    std::uint32_t                   manifestVersion = 1;
    std::string                     id_;
    std::string                     version_;
    std::string                     displayName_;
    ProviderMode                    mode_ = ProviderMode::Remote;
    ProviderRuntime                 runtime_;
    ProviderApiVersions             api_;
    std::string                     entry_;
    std::optional<std::string>      authEntry_;
    std::vector<ProviderCapability> capabilities_;
    ProviderPermissions             permissions_;
    std::optional<std::string>      license_ = std::nullopt;
    std::vector<std::string>        authMethods_{};
    std::optional<std::string>      language_        = std::nullopt;
    std::optional<std::string>      typeDefinitions_ = std::nullopt;
    std::string                     signerKeyId_;
};

[[nodiscard]] domain::Result<void> validate_manifest(const ProviderManifest& manifest);
[[nodiscard]] domain::Result<ProviderManifest> parse_manifest_json(std::string_view json);
/**
 * @brief Produces JCS bytes for a valid v1 Manifest.
 * zh_CN: 对原始 JSON 做规范化，不以投影后的 DTO 为输入。
 */
[[nodiscard]] domain::Result<std::string> canonical_manifest_json(std::string_view json);

} /* namespace tone_ferry::core::plugin */
