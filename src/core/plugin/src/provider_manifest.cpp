#include "toneferry/core/plugin/provider_manifest.hpp"

#include <algorithm>
#include <string_view>
#include <utility>

namespace toneferry::core::plugin {
namespace {

domain::Result<void> invalid(std::string key) {
    return std::unexpected(domain::ServiceError{
        .code        = domain::ErrorCode::InvalidArgument,
        .messageKey  = std::move(key),
        .safeDetails = {},
    });
}

bool contains(const ProviderManifest& manifest, ProviderCapability capability) {
    return std::ranges::find(manifest.capabilities, capability) != manifest.capabilities.end();
}

bool isIdentifier(std::string_view value) {
    if (value.empty() || value.front() == '.' || value.back() == '.' || value.find("..") != std::string_view::npos) {
        return false;
    }
    bool hasAlphaNumeric = false;
    if (!std::ranges::all_of(value, [&hasAlphaNumeric](unsigned char character) {
            const bool alphaNumeric = (character >= 'a' && character <= 'z') ||
                                      (character >= 'A' && character <= 'Z') || (character >= '0' && character <= '9');
            hasAlphaNumeric         = hasAlphaNumeric || alphaNumeric;
            return alphaNumeric || character == '.' || character == '_' || character == '-';
        })) {
        return false;
    }
    return hasAlphaNumeric;
}

bool isDigits(std::string_view value) {
    return !value.empty() &&
           std::ranges::all_of(value, [](unsigned char character) { return character >= '0' && character <= '9'; });
}

bool isNumericPart(std::string_view value, bool allowLeadingZero = false) {
    return isDigits(value) && (allowLeadingZero || value.size() == 1 || value.front() != '0');
}

bool isIdentifierPart(std::string_view value, bool numericLeadingZeroAllowed) {
    if (value.empty()) {
        return false;
    }
    if (!std::ranges::all_of(value, [](unsigned char character) {
            return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
                   (character >= '0' && character <= '9') || character == '-';
        })) {
        return false;
    }
    if (!numericLeadingZeroAllowed && isDigits(value) && value.size() > 1 && value.front() == '0') {
        return false;
    }
    return true;
}

bool isSemVerIdentifiers(std::string_view value, bool prerelease) {
    if (value.empty()) {
        return false;
    }
    std::size_t start = 0;
    while (start < value.size()) {
        const auto separator = value.find('.', start);
        const auto end       = separator == std::string_view::npos ? value.size() : separator;
        const auto part      = value.substr(start, end - start);
        if (!isIdentifierPart(part, !prerelease)) {
            return false;
        }
        if (separator == std::string_view::npos) {
            return true;
        }
        start = separator + 1;
    }
    return false;
}

bool isSemVer(std::string_view value) {
    const auto plus = value.find('+');
    if (plus != std::string_view::npos && value.find('+', plus + 1) != std::string_view::npos) {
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
        core.find('.', secondDot + 1) != std::string_view::npos || !isNumericPart(core.substr(0, firstDot)) ||
        !isNumericPart(core.substr(firstDot + 1, secondDot - firstDot - 1)) ||
        !isNumericPart(core.substr(secondDot + 1))) {
        return false;
    }
    return (hyphen == std::string_view::npos || isSemVerIdentifiers(prerelease, true)) &&
           (plus == std::string_view::npos || isSemVerIdentifiers(build, false));
}

bool isApiVersion(std::string_view value) {
    const auto dot = value.find('.');
    return dot != std::string_view::npos && value.find('.', dot + 1) == std::string_view::npos &&
           isNumericPart(value.substr(0, dot)) && isNumericPart(value.substr(dot + 1));
}

bool hasDuplicateCapabilities(const ProviderManifest& manifest) {
    for (std::size_t i = 0; i < manifest.capabilities.size(); ++i) {
        if (std::ranges::find(
                manifest.capabilities.begin(), manifest.capabilities.begin() + static_cast<std::ptrdiff_t>(i),
                manifest.capabilities[i]) != manifest.capabilities.begin() + static_cast<std::ptrdiff_t>(i)) {
            return true;
        }
    }
    return false;
}

bool requiresNetworkPermission(const ProviderManifest& manifest, ProviderCapability capability) {
    switch (capability) {
    case ProviderCapability::Search:
    case ProviderCapability::TrackDetail:
    case ProviderCapability::Playback:
    case ProviderCapability::Lyrics:
        return manifest.mode != ProviderMode::LocalOnly && !manifest.permissions.network.has_value();
    case ProviderCapability::ImportLocal:
    case ProviderCapability::Auth:
        return false;
    }
    return false;
}

constexpr std::uint64_t maxNetworkResponseBytes = 8ULL * 1024ULL * 1024ULL;
constexpr std::uint64_t maxStorageQuotaBytes    = 4ULL * 1024ULL * 1024ULL;
constexpr std::uint32_t maxStorageKeys          = 1024;

bool isValidNetworkHost(std::string_view host) {
    if (host.empty() || host.find_first_of("*/\\/") != std::string_view::npos) {
        return false;
    }
    const auto colon = host.rfind(':');
    if (colon == std::string_view::npos || colon == 0 || colon + 1 >= host.size()) {
        return false;
    }
    auto       name = host.substr(0, colon);
    const auto port = host.substr(colon + 1);
    if (name.back() == '.') {
        name.remove_suffix(1);
    }
    if (name.empty() || name.back() == '.' || name.size() > 253) {
        return false;
    }
    // Numeric final labels could be parsed as IP addresses by URL clients, not as DNS names.
    const auto lastDot    = name.rfind('.');
    auto       finalLabel = lastDot == std::string_view::npos ? name : name.substr(lastDot + 1);
    if (isDigits(finalLabel)) {
        return false;
    }
    if (finalLabel.starts_with("0x") || finalLabel.starts_with("0X")) {
        finalLabel.remove_prefix(2);
        if (std::ranges::all_of(finalLabel, [](unsigned char character) {
                return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f') ||
                       (character >= 'A' && character <= 'F');
            })) {
            return false;
        }
    }
    if (!isNumericPart(port, true)) {
        return false;
    }
    std::uint32_t portNumber = 0;
    for (const auto character : port) {
        const auto digit = static_cast<std::uint32_t>(character - '0');
        if (portNumber > (65535U - digit) / 10U) {
            return false;
        }
        portNumber = portNumber * 10U + digit;
    }
    if (portNumber == 0) {
        return false;
    }
    std::size_t start = 0;
    while (start < name.size()) {
        const auto separator = name.find('.', start);
        const auto end       = separator == std::string_view::npos ? name.size() : separator;
        const auto label     = name.substr(start, end - start);
        if (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-' ||
            !std::ranges::all_of(label, [](unsigned char character) {
                return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
                       (character >= '0' && character <= '9') || character == '-';
            })) {
            return false;
        }
        if (separator == std::string_view::npos) {
            break;
        }
        start = separator + 1;
    }
    return true;
}

bool isAllowedHttpMethod(std::string_view method) {
    return method == "GET" || method == "POST" || method == "PUT" || method == "PATCH" || method == "DELETE" ||
           method == "HEAD" || method == "OPTIONS";
}

bool isSafeBundlePath(std::string_view path) {
    if (path.empty() || path.front() == '/' || path.back() == '/' || path.find('\\') != std::string_view::npos ||
        path.find('\0') != std::string_view::npos) {
        return false;
    }

    std::size_t segmentStart = 0;
    while (segmentStart < path.size()) {
        const auto separator  = path.find('/', segmentStart);
        const auto segmentEnd = separator == std::string_view::npos ? path.size() : separator;
        const auto segment    = path.substr(segmentStart, segmentEnd - segmentStart);
        if (segment.empty() || segment == "." || segment == ".." || segment.find(':') != std::string_view::npos) {
            return false;
        }
        if (separator == std::string_view::npos) {
            break;
        }
        segmentStart = separator + 1;
    }
    return true;
}

}  // namespace

domain::Result<void> validateManifest(const ProviderManifest& manifest) {
    if (manifest.manifestVersion != 1) {
        return invalid("plugin.manifest_version_unsupported");
    }
    if (manifest.id.empty() || manifest.version.empty() || manifest.displayName.empty() ||
        manifest.runtime.name.empty() || manifest.runtime.version.empty() || manifest.api.host.empty() ||
        manifest.api.provider.empty() || manifest.entry.empty() || manifest.signerKeyId.empty()) {
        return invalid("plugin.manifest_required_field_missing");
    }
    if (!isIdentifier(manifest.id) || !isIdentifier(manifest.signerKeyId)) {
        return invalid("plugin.manifest_identifier_invalid");
    }
    if (!isSemVer(manifest.version) || !isSemVer(manifest.runtime.version) || !isApiVersion(manifest.api.host) ||
        !isApiVersion(manifest.api.provider) || (manifest.api.auth.has_value() && !isApiVersion(*manifest.api.auth))) {
        return invalid("plugin.manifest_version_invalid");
    }
    if (manifest.runtime.name != "quickjs-ng") {
        return invalid("plugin.runtime_unsupported");
    }
    if (manifest.mode == ProviderMode::LocalOnly && !contains(manifest, ProviderCapability::ImportLocal)) {
        return invalid("plugin.manifest_local_capability_missing");
    }
    if (manifest.mode == ProviderMode::LocalOnly && manifest.permissions.network.has_value()) {
        return invalid("plugin.manifest_network_permission_unexpected");
    }
    if (manifest.mode == ProviderMode::Remote && contains(manifest, ProviderCapability::ImportLocal)) {
        return invalid("plugin.manifest_local_capability_unexpected");
    }
    if (manifest.mode == ProviderMode::Hybrid &&
        (!contains(manifest, ProviderCapability::ImportLocal) || !manifest.permissions.network.has_value())) {
        return invalid("plugin.manifest_hybrid_permission_missing");
    }
    if (hasDuplicateCapabilities(manifest)) {
        return invalid("plugin.manifest_duplicate_capability");
    }
    if (!isSafeBundlePath(manifest.entry)) {
        return invalid("plugin.manifest_entry_invalid");
    }
    if (manifest.authEntry.has_value() && !isSafeBundlePath(*manifest.authEntry)) {
        return invalid("plugin.manifest_auth_entry_invalid");
    }
    if (manifest.authEntry.has_value() != contains(manifest, ProviderCapability::Auth) ||
        contains(manifest, ProviderCapability::Auth) != manifest.api.auth.has_value()) {
        return invalid("plugin.manifest_auth_entry_capability_mismatch");
    }
    if (contains(manifest, ProviderCapability::Auth) && !manifest.permissions.account.has_value()) {
        return invalid("plugin.manifest_account_permission_missing");
    }
    if (manifest.mode == ProviderMode::LocalOnly && contains(manifest, ProviderCapability::Auth)) {
        return invalid("plugin.manifest_auth_not_local");
    }
    for (const auto capability : manifest.capabilities) {
        if (requiresNetworkPermission(manifest, capability)) {
            return invalid("plugin.manifest_network_permission_missing");
        }
    }
    if (contains(manifest, ProviderCapability::ImportLocal) && !manifest.permissions.localMedia) {
        return invalid("plugin.manifest_local_media_permission_missing");
    }
    if (manifest.permissions.localMedia && !contains(manifest, ProviderCapability::ImportLocal)) {
        return invalid("plugin.manifest_local_media_permission_unused");
    }
    if (manifest.permissions.network.has_value()) {
        const auto& network = *manifest.permissions.network;
        if (network.hosts.empty() || network.methods.empty() || network.maxResponseBytes == 0 ||
            network.maxResponseBytes > maxNetworkResponseBytes ||
            !std::ranges::all_of(network.hosts, isValidNetworkHost) ||
            !std::ranges::all_of(network.methods, isAllowedHttpMethod)) {
            return invalid("plugin.manifest_network_permission_invalid");
        }
    }
    if (manifest.permissions.storage.has_value()) {
        const auto& storage = *manifest.permissions.storage;
        if (storage.quotaBytes == 0 || storage.quotaBytes > maxStorageQuotaBytes || storage.maxKeys == 0 ||
            storage.maxKeys > maxStorageKeys) {
            return invalid("plugin.manifest_storage_permission_invalid");
        }
    }
    return {};
}

}  // namespace toneferry::core::plugin
