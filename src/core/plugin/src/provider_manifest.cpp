module ToneFerry.Core.Plugin;

import std;
import :BundlePath;
import ToneFerry.Core.Domain;

namespace tone_ferry::core::plugin
{
namespace
{

domain::Result<void> invalid(std::string key)
{
    return std::unexpected(domain::ServiceError{
        .code_        = domain::ErrorCode::InvalidArgument,
        .messageKey_  = std::move(key),
        .safeDetails_ = {},
    });
}

bool contains(const ProviderManifest& manifest, ProviderCapability capability)
{
    return std::ranges::contains(manifest.capabilities_, capability);
}

bool is_identifier(std::string_view value)
{
    if (value.empty() || value.starts_with('.') || value.ends_with('.') || value.contains(".."))
    {
        return false;
    }
    bool hasAlphaNumeric = false;
    if (!std::ranges::all_of(value, [&hasAlphaNumeric](unsigned char character) {
            const bool alphaNumeric = (character >= 'a' && character <= 'z') ||
                                      (character >= 'A' && character <= 'Z') || (character >= '0' && character <= '9');
            hasAlphaNumeric         = hasAlphaNumeric || alphaNumeric;
            return alphaNumeric || character == '.' || character == '_' || character == '-';
        }))
    {
        return false;
    }
    return hasAlphaNumeric;
}

bool is_digits(std::string_view value)
{
    return !value.empty() &&
           std::ranges::all_of(value, [](unsigned char character) { return character >= '0' && character <= '9'; });
}

bool is_numeric_part(std::string_view value, bool allowLeadingZero = false)
{
    return is_digits(value) && (allowLeadingZero || value.size() == 1 || value.front() != '0');
}

bool is_identifier_part(std::string_view value, bool numericLeadingZeroAllowed)
{
    if (value.empty())
    {
        return false;
    }
    if (!std::ranges::all_of(value, [](unsigned char character) {
            return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
                   (character >= '0' && character <= '9') || character == '-';
        }))
    {
        return false;
    }
    if (!numericLeadingZeroAllowed && is_digits(value) && value.size() > 1 && value.front() == '0')
    {
        return false;
    }
    return true;
}

bool is_sem_ver_identifiers(std::string_view value, bool prerelease)
{
    if (value.empty())
    {
        return false;
    }
    std::size_t start = 0;
    while (start < value.size())
    {
        const auto separator = value.find('.', start);
        const auto end       = separator == std::string_view::npos ? value.size() : separator;
        const auto part      = value.substr(start, end - start);
        if (!is_identifier_part(part, !prerelease))
        {
            return false;
        }
        if (separator == std::string_view::npos)
        {
            return true;
        }
        start = separator + 1;
    }
    return false;
}

bool is_sem_ver(std::string_view value)
{
    const auto plus = value.find('+');
    if (plus != std::string_view::npos && value.find('+', plus + 1) != std::string_view::npos)
    {
        return false;
    }
    const auto withoutBuild = value.substr(0, plus);
    const auto build        = plus == std::string_view::npos ? std::string_view{} : value.substr(plus + 1);
    const auto hyphen       = withoutBuild.find('-');
    const auto core         = withoutBuild.substr(0, hyphen);
    const auto prerelease   = hyphen == std::string_view::npos ? std::string_view{} : withoutBuild.substr(hyphen + 1);
    const auto firstDot     = core.find('.');
    const auto secondDot    = core.find('.', firstDot == std::string_view::npos ? core.size() : firstDot + 1);
    if (firstDot == std::string_view::npos || secondDot == std::string_view::npos ||
        core.find('.', secondDot + 1) != std::string_view::npos || !is_numeric_part(core.substr(0, firstDot)) ||
        !is_numeric_part(core.substr(firstDot + 1, secondDot - firstDot - 1)) ||
        !is_numeric_part(core.substr(secondDot + 1)))
    {
        return false;
    }
    return (hyphen == std::string_view::npos || is_sem_ver_identifiers(prerelease, true)) &&
           (plus == std::string_view::npos || is_sem_ver_identifiers(build, false));
}

bool is_api_version(std::string_view value)
{
    const auto dot = value.find('.');
    return dot != std::string_view::npos && value.find('.', dot + 1) == std::string_view::npos &&
           is_numeric_part(value.substr(0, dot)) && is_numeric_part(value.substr(dot + 1));
}

bool has_duplicate_capabilities(const ProviderManifest& manifest)
{
    const auto capabilities = std::span{manifest.capabilities_};
    for (std::size_t i = 1; i < capabilities.size(); ++i)
    {
        if (std::ranges::contains(capabilities.first(i), capabilities[i]))
        {
            return true;
        }
    }
    return false;
}

bool requires_network_permission(const ProviderManifest& manifest, ProviderCapability capability)
{
    switch (capability)
    {
    case ProviderCapability::Search:
    case ProviderCapability::TrackDetail:
    case ProviderCapability::Playback:
    case ProviderCapability::Lyrics:
        return manifest.mode_ != ProviderMode::LocalOnly && !manifest.permissions_.network_.has_value();
    case ProviderCapability::ImportLocal:
    case ProviderCapability::Auth:
        return false;
    }
    return false;
}

constexpr std::uint64_t kMaxNetworkResponseBytes = 8ULL * 1024ULL * 1024ULL;
constexpr std::uint64_t kMaxStorageQuotaBytes    = 4ULL * 1024ULL * 1024ULL;
constexpr std::uint32_t kMaxStorageKeys          = 1024;

bool is_valid_network_host(std::string_view host)
{
    if (host.empty() || host.find_first_of("*/\\/") != std::string_view::npos)
    {
        return false;
    }
    const auto colon = host.rfind(':');
    if (colon == std::string_view::npos || colon == 0 || colon + 1 >= host.size())
    {
        return false;
    }
    auto       name = host.substr(0, colon);
    const auto port = host.substr(colon + 1);
    if (name.ends_with('.'))
    {
        name.remove_suffix(1);
    }
    if (name.empty() || name.ends_with('.') || name.size() > 253)
    {
        return false;
    }
    // Numeric final labels could be parsed as IP addresses by URL clients, not as DNS names.
    const auto lastDot    = name.rfind('.');
    auto       finalLabel = lastDot == std::string_view::npos ? name : name.substr(lastDot + 1);
    if (is_digits(finalLabel))
    {
        return false;
    }
    if (finalLabel.starts_with("0x") || finalLabel.starts_with("0X"))
    {
        finalLabel.remove_prefix(2);
        if (std::ranges::all_of(finalLabel, [](unsigned char character) {
                return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f') ||
                       (character >= 'A' && character <= 'F');
            }))
        {
            return false;
        }
    }
    if (!is_numeric_part(port, true))
    {
        return false;
    }
    std::uint32_t portNumber = 0;
    for (const auto character : port)
    {
        const auto digit = static_cast<std::uint32_t>(character - '0');
        if (portNumber > (65535U - digit) / 10U)
        {
            return false;
        }
        portNumber = portNumber * 10U + digit;
    }
    if (portNumber == 0)
    {
        return false;
    }
    std::size_t start = 0;
    while (start < name.size())
    {
        const auto separator = name.find('.', start);
        const auto end       = separator == std::string_view::npos ? name.size() : separator;
        const auto label     = name.substr(start, end - start);
        if (label.empty() || label.size() > 63 || label.starts_with('-') || label.ends_with('-') ||
            !std::ranges::all_of(label, [](unsigned char character) {
                return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
                       (character >= '0' && character <= '9') || character == '-';
            }))
        {
            return false;
        }
        if (separator == std::string_view::npos)
        {
            break;
        }
        start = separator + 1;
    }
    return true;
}

bool is_allowed_http_method(std::string_view method)
{
    return method == "GET" || method == "POST" || method == "PUT" || method == "PATCH" || method == "DELETE" ||
           method == "HEAD" || method == "OPTIONS";
}

}  // namespace

domain::Result<void> validate_manifest(const ProviderManifest& manifest)
{
    if (manifest.manifestVersion != 1)
    {
        return invalid("plugin.manifest_version_unsupported");
    }
    if (manifest.id_.empty() || manifest.version_.empty() || manifest.displayName_.empty() ||
        manifest.runtime_.name_.empty() || manifest.runtime_.version_.empty() || manifest.api_.host_.empty() ||
        manifest.api_.provider_.empty() || manifest.entry_.empty() || manifest.signerKeyId_.empty())
    {
        return invalid("plugin.manifest_required_field_missing");
    }
    if (!is_identifier(manifest.id_) || !is_identifier(manifest.signerKeyId_))
    {
        return invalid("plugin.manifest_identifier_invalid");
    }
    if (!is_sem_ver(manifest.version_) || !is_sem_ver(manifest.runtime_.version_) ||
        !is_api_version(manifest.api_.host_) || !is_api_version(manifest.api_.provider_) ||
        (manifest.api_.auth_.has_value() && !is_api_version(*manifest.api_.auth_)))
    {
        return invalid("plugin.manifest_version_invalid");
    }
    if (manifest.runtime_.name_ != "quickjs-ng")
    {
        return invalid("plugin.runtime_unsupported");
    }
    if (manifest.mode_ == ProviderMode::LocalOnly && !contains(manifest, ProviderCapability::ImportLocal))
    {
        return invalid("plugin.manifest_local_capability_missing");
    }
    if (manifest.mode_ == ProviderMode::LocalOnly && manifest.permissions_.network_.has_value())
    {
        return invalid("plugin.manifest_network_permission_unexpected");
    }
    if (manifest.mode_ == ProviderMode::Remote && contains(manifest, ProviderCapability::ImportLocal))
    {
        return invalid("plugin.manifest_local_capability_unexpected");
    }
    if (manifest.mode_ == ProviderMode::Hybrid &&
        (!contains(manifest, ProviderCapability::ImportLocal) || !manifest.permissions_.network_.has_value()))
    {
        return invalid("plugin.manifest_hybrid_permission_missing");
    }
    if (has_duplicate_capabilities(manifest))
    {
        return invalid("plugin.manifest_duplicate_capability");
    }
    if (!is_safe_bundle_path(manifest.entry_))
    {
        return invalid("plugin.manifest_entry_invalid");
    }
    if (manifest.authEntry_.has_value() && !is_safe_bundle_path(*manifest.authEntry_))
    {
        return invalid("plugin.manifest_auth_entry_invalid");
    }
    if (manifest.authEntry_.has_value() != contains(manifest, ProviderCapability::Auth) ||
        contains(manifest, ProviderCapability::Auth) != manifest.api_.auth_.has_value())
    {
        return invalid("plugin.manifest_auth_entry_capability_mismatch");
    }
    if (contains(manifest, ProviderCapability::Auth) && !manifest.permissions_.account_.has_value())
    {
        return invalid("plugin.manifest_account_permission_missing");
    }
    if (manifest.mode_ == ProviderMode::LocalOnly && contains(manifest, ProviderCapability::Auth))
    {
        return invalid("plugin.manifest_auth_not_local");
    }
    for (const auto capability : manifest.capabilities_)
    {
        if (requires_network_permission(manifest, capability))
        {
            return invalid("plugin.manifest_network_permission_missing");
        }
    }
    if (contains(manifest, ProviderCapability::ImportLocal) && !manifest.permissions_.localMedia_)
    {
        return invalid("plugin.manifest_local_media_permission_missing");
    }
    if (manifest.permissions_.localMedia_ && !contains(manifest, ProviderCapability::ImportLocal))
    {
        return invalid("plugin.manifest_local_media_permission_unused");
    }
    if (manifest.permissions_.network_.has_value())
    {
        const auto& network = *manifest.permissions_.network_;
        if (network.hosts_.empty() || network.methods_.empty() || network.maxResponseBytes_ == 0 ||
            network.maxResponseBytes_ > kMaxNetworkResponseBytes ||
            !std::ranges::all_of(network.hosts_, is_valid_network_host) ||
            !std::ranges::all_of(network.methods_, is_allowed_http_method))
        {
            return invalid("plugin.manifest_network_permission_invalid");
        }
    }
    if (manifest.permissions_.storage_.has_value())
    {
        const auto& storage = *manifest.permissions_.storage_;
        if (storage.quotaBytes_ == 0 || storage.quotaBytes_ > kMaxStorageQuotaBytes || storage.maxKeys_ == 0 ||
            storage.maxKeys_ > kMaxStorageKeys)
        {
            return invalid("plugin.manifest_storage_permission_invalid");
        }
    }
    return {};
}

}  // namespace tone_ferry::core::plugin
