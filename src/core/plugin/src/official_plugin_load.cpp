module toneferry.core.plugin;

import std;
import toneferry.core.domain;

namespace toneferry::core::plugin {
namespace {

std::unexpected<domain::ServiceError> loadError(domain::ErrorCode code, std::string messageKey) {
    return std::unexpected(domain::ServiceError{
        .code        = code,
        .messageKey  = std::move(messageKey),
        .safeDetails = {},
    });
}

}  // namespace

domain::Result<OfficialLocalPluginLoadPlan> prepareOfficialLocalPlugin(VerifiedOfficialPlugin package,
                                                                       std::string_view       linkedQuickJsVersion) {
    const auto manifest = package.manifest();
    auto       entry    = package.file(manifest.entry);
    if (!entry) {
        return loadError(domain::ErrorCode::InvalidState, "plugin.load_verified_entry_unavailable");
    }
    if (linkedQuickJsVersion != officialLocalQuickJsVersion) {
        return loadError(domain::ErrorCode::Unsupported, "plugin.load_linked_runtime_unsupported");
    }
    if (manifest.runtime.version != linkedQuickJsVersion) {
        return loadError(domain::ErrorCode::Unsupported, "plugin.load_package_runtime_incompatible");
    }
    if (manifest.api.host != officialLocalHostApiVersion) {
        return loadError(domain::ErrorCode::Unsupported, "plugin.load_host_api_incompatible");
    }
    if (manifest.api.provider != officialLocalProviderApiVersion) {
        return loadError(domain::ErrorCode::Unsupported, "plugin.load_provider_api_incompatible");
    }
    return OfficialLocalPluginLoadPlan{
        std::move(package),
        std::move(entry),
        {.localMedia = manifest.permissions.localMedia, .logger = true, .storage = manifest.permissions.storage}
    };
}

}  // namespace toneferry::core::plugin
