module ToneFerry.Core.Plugin;

import std;
import ToneFerry.Core.Domain;

namespace tone_ferry::core::plugin
{
namespace
{

std::unexpected<domain::ServiceError> load_error(domain::ErrorCode code, std::string messageKey)
{
    return std::unexpected(domain::ServiceError{
        .code_        = code,
        .messageKey_  = std::move(messageKey),
        .safeDetails_ = {},
    });
}

}  // namespace

domain::Result<OfficialLocalPluginLoadPlan> prepare_official_local_plugin(VerifiedOfficialPlugin package,
                                                                          std::string_view       linkedQuickJsVersion)
{
    const auto manifest = package.manifest();
    auto       entry    = package.file(manifest.entry_);
    if (!entry)
    {
        return load_error(domain::ErrorCode::InvalidState, "plugin.load_verified_entry_unavailable");
    }
    if (linkedQuickJsVersion != kOfficialLocalQuickJsVersion)
    {
        return load_error(domain::ErrorCode::Unsupported, "plugin.load_linked_runtime_unsupported");
    }
    if (manifest.runtime_.version_ != linkedQuickJsVersion)
    {
        return load_error(domain::ErrorCode::Unsupported, "plugin.load_package_runtime_incompatible");
    }
    /* en: Only the signed search profile selects the new API pair. Keep legacy packages exact.
     * zh_CN: 仅由签名搜索能力选择新接口版本对，旧包继续精确匹配。 */
    const bool searching{std::ranges::contains(manifest.capabilities_, ProviderCapability::Search)};
    if (manifest.api_.host_ != (searching ? "1.1" : kOfficialLocalHostApiVersion))
    {
        return load_error(domain::ErrorCode::Unsupported, "plugin.load_host_api_incompatible");
    }
    if (manifest.api_.provider_ != (searching ? "1.1" : kOfficialLocalProviderApiVersion))
    {
        return load_error(domain::ErrorCode::Unsupported, "plugin.load_provider_api_incompatible");
    }
    return OfficialLocalPluginLoadPlan{
        std::move(package),
        std::move(entry),
        {.localMedia_ = manifest.permissions_.localMedia_,
                       .logger_     = true,
                       .storage_    = manifest.permissions_.storage_}
    };
}

}  // namespace tone_ferry::core::plugin
