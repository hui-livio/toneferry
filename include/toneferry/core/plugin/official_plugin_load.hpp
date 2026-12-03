#pragma once

#include "toneferry/core/plugin/official_plugin_package.hpp"

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace toneferry::core::plugin {

inline constexpr std::string_view officialLocalQuickJsVersion     = "0.18.0";
inline constexpr std::string_view officialLocalHostApiVersion     = "1.0";
inline constexpr std::string_view officialLocalProviderApiVersion = "1.0";

/// Upper bounds for Host API injection, not authorization to access a particular asset.
struct OfficialLocalHostGrants {
    bool                             localMedia = false;
    bool                             logger     = false;
    std::optional<StoragePermission> storage    = std::nullopt;
};

/// A verified package that passed the V0.2 pre-execution policy.
class OfficialLocalPluginLoadPlan {
public:
    [[nodiscard]] ProviderManifest manifest() const { return package_.manifest(); }
    [[nodiscard]] OfficialLocalHostGrants hostGrants() const noexcept { return grants_; }
    [[nodiscard]] std::shared_ptr<const std::string> entryBytes() const noexcept { return entry_; }
    /// Looks up an exact bundle path. The runtime must resolve and validate module specifiers separately.
    [[nodiscard]] std::shared_ptr<const std::string> file(std::string_view bundlePath) const noexcept {
        return package_.file(bundlePath);
    }

private:
    friend domain::Result<OfficialLocalPluginLoadPlan>
    prepareOfficialLocalPlugin(VerifiedOfficialPlugin package, std::string_view linkedQuickJsVersion);
    OfficialLocalPluginLoadPlan(VerifiedOfficialPlugin package, std::shared_ptr<const std::string> entry,
                                OfficialLocalHostGrants grants)
        : package_(std::move(package)), entry_(std::move(entry)), grants_(grants) {}

    VerifiedOfficialPlugin             package_;
    std::shared_ptr<const std::string> entry_;
    OfficialLocalHostGrants            grants_;
};

/// The QuickJS-NG adapter supplies its actual linked version, not a value from the package.
/// Call after signature verification and before creating the JS Context or injecting Host APIs.
[[nodiscard]] domain::Result<OfficialLocalPluginLoadPlan>
prepareOfficialLocalPlugin(VerifiedOfficialPlugin package, std::string_view linkedQuickJsVersion);

}  // namespace toneferry::core::plugin
