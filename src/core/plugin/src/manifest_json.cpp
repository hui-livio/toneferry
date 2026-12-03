#include "toneferry/core/plugin/detail/manifest_json_reader.hpp"
#include "toneferry/core/plugin/provider_manifest.hpp"

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

namespace toneferry::core::plugin {
namespace {

using iguana::jarray;
using iguana::jobject;
using iguana::jvalue;

template <typename T> domain::Result<T> jsonValueInvalid(std::string detail) {
    domain::ServiceError error{
        .code        = domain::ErrorCode::InvalidArgument,
        .messageKey  = "plugin.manifest_json_invalid",
        .safeDetails = {{"reason", std::move(detail)}},
    };
    return std::unexpected(std::move(error));
}

bool validObjectKeys(const jobject& value, std::initializer_list<std::string_view> allowed) {
    return std::ranges::all_of(value, [&](const auto& field) {
        return !field.second.is_undefined() && std::ranges::find(allowed, field.first) != allowed.end();
    });
}

template <typename T> const T* field(const jobject& value, const char* key) {
    const auto member = value.find(key);
    return member == value.end() ? nullptr : std::get_if<T>(&member->second);
}

domain::Result<std::string> requiredString(const jobject& value, const char* key) {
    if (const auto* text = field<std::string>(value, key))
        return *text;
    return jsonValueInvalid<std::string>("missing_or_invalid_string_field");
}

domain::Result<std::optional<std::string>> optionalString(const jobject& value, const char* key) {
    if (!value.contains(key))
        return std::nullopt;
    if (const auto* text = field<std::string>(value, key))
        return std::optional{*text};
    return jsonValueInvalid<std::optional<std::string>>("optional_string_field");
}

domain::Result<const jobject*> optionalObject(const jobject& value, const char* key) {
    if (const auto* result = field<jobject>(value, key))
        return result;
    if (!value.contains(key))
        return nullptr;
    return jsonValueInvalid<const jobject*>("optional_object_field");
}

domain::Result<std::uint64_t> requiredUInt(const jobject& value, const char* key) {
    if (const auto* number = field<double>(value, key)) {
        // The lexer already checked uint64 range. Values near UINT64_MAX can
        // round up to 2^64 in the DOM; all are outside the v1 field limits.
        constexpr auto maximum = std::numeric_limits<std::uint64_t>::max();
        if (*number >= static_cast<double>(maximum))
            return maximum;
        return static_cast<std::uint64_t>(*number);
    }
    return jsonValueInvalid<std::uint64_t>("unsigned_integer_field");
}

domain::Result<bool> requiredBool(const jobject& value, const char* key) {
    if (const auto* flag = field<bool>(value, key))
        return *flag;
    return jsonValueInvalid<bool>("boolean_field");
}

template <typename T, typename Converter>
domain::Result<std::vector<T>> stringArray(const jobject& value, const char* key, Converter converter) {
    const auto* array = field<jarray>(value, key);
    if (!array)
        return jsonValueInvalid<std::vector<T>>("array_field_type");
    std::vector<T> result;
    result.reserve(array->size());
    for (const auto& item : *array) {
        const auto* text = std::get_if<std::string>(&item);
        if (!text)
            return jsonValueInvalid<std::vector<T>>("array_item_type");
        auto converted = converter(*text);
        if (!converted)
            return std::unexpected(converted.error());
        result.push_back(std::move(*converted));
    }
    return result;
}

std::optional<ProviderMode> parseMode(std::string_view value) {
    if (value == "local_only") {
        return ProviderMode::LocalOnly;
    }
    if (value == "remote") {
        return ProviderMode::Remote;
    }
    if (value == "hybrid") {
        return ProviderMode::Hybrid;
    }
    return std::nullopt;
}

std::optional<ProviderCapability> parseCapability(std::string_view value) {
    if (value == "importLocal")
        return ProviderCapability::ImportLocal;
    if (value == "search")
        return ProviderCapability::Search;
    if (value == "trackDetail")
        return ProviderCapability::TrackDetail;
    if (value == "playback")
        return ProviderCapability::Playback;
    if (value == "lyrics")
        return ProviderCapability::Lyrics;
    if (value == "auth")
        return ProviderCapability::Auth;
    return std::nullopt;
}

std::string escapeJson(std::string_view value) {
    std::string result;
    result.reserve(value.size() + 2);
    result.push_back('"');
    for (const unsigned char character : value) {
        switch (character) {
        case '"':
            result += "\\\"";
            break;
        case '\\':
            result += "\\\\";
            break;
        case '\b':
            result += "\\b";
            break;
        case '\f':
            result += "\\f";
            break;
        case '\n':
            result += "\\n";
            break;
        case '\r':
            result += "\\r";
            break;
        case '\t':
            result += "\\t";
            break;
        default:
            if (character < 0x20) {
                constexpr std::string_view hex  = "0123456789abcdef";
                result                         += "\\u00";
                result.push_back(hex[character >> 4U]);
                result.push_back(hex[character & 0x0fU]);
            } else {
                result.push_back(static_cast<char>(character));
            }
        }
    }
    result.push_back('"');
    return result;
}

// All admitted object keys are ASCII, so byte order is also JCS UTF-16 order.
// The v1 schema admits only small unsigned integers, not floating-point numbers.
void appendCanonicalJson(const jvalue& value, std::string& output) {
    if (const auto* fields = std::get_if<jobject>(&value)) {
        output.push_back('{');
        bool first = true;
        for (const auto& [key, child] : *fields) {
            if (!first)
                output.push_back(',');
            first   = false;
            output += escapeJson(key);
            output.push_back(':');
            appendCanonicalJson(child, output);
        }
        output.push_back('}');
    } else if (const auto* items = std::get_if<jarray>(&value)) {
        output.push_back('[');
        for (std::size_t index = 0; index < items->size(); ++index) {
            if (index != 0)
                output.push_back(',');
            appendCanonicalJson((*items)[index], output);
        }
        output.push_back(']');
    } else if (const auto* text = std::get_if<std::string>(&value)) {
        output += escapeJson(*text);
    } else if (const auto* number = std::get_if<double>(&value)) {
        output += std::to_string(static_cast<std::uint64_t>(*number));
    } else {
        output += std::get<bool>(value) ? "true" : "false";
    }
}

domain::Result<ProviderManifest> parseManifestElement(const jvalue& root) {
    const auto* object = std::get_if<jobject>(&root);
    if (!object)
        return jsonValueInvalid<ProviderManifest>("manifest_object");
    const auto& value = *object;
    if (!validObjectKeys(value, {"manifestVersion", "id", "version", "displayName", "mode", "license", "runtime", "api",
                                 "entry", "authEntry", "capabilities", "permissions", "auth", "signer", "language",
                                 "typeDefinitions"})) {
        return jsonValueInvalid<ProviderManifest>("manifest_object");
    }

    ProviderManifest manifest;
    const auto       version        = requiredUInt(value, "manifestVersion");
    const auto       id             = requiredString(value, "id");
    const auto       packageVersion = requiredString(value, "version");
    const auto       displayName    = requiredString(value, "displayName");
    const auto       modeText       = requiredString(value, "mode");
    const auto       runtime        = field<jobject>(value, "runtime");
    const auto       api            = field<jobject>(value, "api");
    const auto       entry          = requiredString(value, "entry");
    const auto       authEntry      = optionalString(value, "authEntry");
    const auto       signer         = field<jobject>(value, "signer");
    if (!version || !id || !packageVersion || !displayName || !modeText || !runtime || !api || !entry || !authEntry ||
        !signer) {
        return jsonValueInvalid<ProviderManifest>("required_field");
    }
    if (*version > std::numeric_limits<std::uint32_t>::max()) {
        return jsonValueInvalid<ProviderManifest>("manifest_version_range");
    }
    const auto mode = parseMode(*modeText);
    if (!mode.has_value()) {
        return jsonValueInvalid<ProviderManifest>("mode_value");
    }
    manifest.manifestVersion = static_cast<std::uint32_t>(*version);
    manifest.id              = *id;
    manifest.version         = *packageVersion;
    manifest.displayName     = *displayName;
    manifest.mode            = *mode;
    manifest.entry           = *entry;
    manifest.authEntry       = *authEntry;

    const auto runtimeKeys    = validObjectKeys(*runtime, {"name", "version"});
    const auto runtimeName    = requiredString(*runtime, "name");
    const auto runtimeVersion = requiredString(*runtime, "version");
    const auto apiKeys        = validObjectKeys(*api, {"host", "provider", "auth"});
    const auto hostApi        = requiredString(*api, "host");
    const auto providerApi    = requiredString(*api, "provider");
    const auto authApi        = optionalString(*api, "auth");
    const auto signerKeys     = validObjectKeys(*signer, {"keyId"});
    const auto signerKeyId    = requiredString(*signer, "keyId");
    if (!runtimeKeys || !runtimeName || !runtimeVersion || !apiKeys || !hostApi || !providerApi || !authApi ||
        !signerKeys || !signerKeyId) {
        return jsonValueInvalid<ProviderManifest>("nested_field");
    }
    manifest.runtime     = {.name = *runtimeName, .version = *runtimeVersion};
    manifest.api         = {.host = *hostApi, .provider = *providerApi, .auth = *authApi};
    manifest.signerKeyId = *signerKeyId;

    const auto capabilities = stringArray<ProviderCapability>(value, "capabilities", [](std::string_view text) {
        const auto capability = parseCapability(text);
        if (!capability.has_value()) {
            return jsonValueInvalid<ProviderCapability>("capability_value");
        }
        return domain::Result<ProviderCapability>{*capability};
    });
    if (!capabilities) {
        return std::unexpected(capabilities.error());
    }
    manifest.capabilities = *capabilities;

    const auto permissions = field<jobject>(value, "permissions");
    if (!permissions || !validObjectKeys(*permissions, {"network", "storage", "account", "localMedia"})) {
        return jsonValueInvalid<ProviderManifest>("permissions_object");
    }
    const auto localMedia = requiredBool(*permissions, "localMedia");
    if (!localMedia) {
        return jsonValueInvalid<ProviderManifest>("local_media_permission");
    }
    manifest.permissions.localMedia = *localMedia;
    const auto network              = optionalObject(*permissions, "network");
    const auto storage              = optionalObject(*permissions, "storage");
    const auto account              = optionalObject(*permissions, "account");
    if (!network || !storage || !account) {
        return jsonValueInvalid<ProviderManifest>("permission_object");
    }
    if (*network) {
        const auto networkKeys = validObjectKeys(**network, {"hosts", "methods", "maxResponseBytes"});
        if (!networkKeys)
            return jsonValueInvalid<ProviderManifest>("network_permission_keys");
        const auto hosts = stringArray<std::string>(
            **network, "hosts", [](std::string_view text) { return domain::Result<std::string>{std::string{text}}; });
        const auto methods = stringArray<std::string>(
            **network, "methods", [](std::string_view text) { return domain::Result<std::string>{std::string{text}}; });
        const auto maxBytes = requiredUInt(**network, "maxResponseBytes");
        if (!hosts || !methods || !maxBytes)
            return jsonValueInvalid<ProviderManifest>("network_permission");
        manifest.permissions.network =
            NetworkPermission{.hosts = *hosts, .methods = *methods, .maxResponseBytes = *maxBytes};
    }
    if (*storage) {
        const auto storageKeys = validObjectKeys(**storage, {"quotaBytes", "maxKeys"});
        if (!storageKeys)
            return jsonValueInvalid<ProviderManifest>("storage_permission_keys");
        const auto quota = requiredUInt(**storage, "quotaBytes");
        const auto keys  = requiredUInt(**storage, "maxKeys");
        if (!quota || !keys || *keys > std::numeric_limits<std::uint32_t>::max())
            return jsonValueInvalid<ProviderManifest>("storage_permission");
        manifest.permissions.storage =
            StoragePermission{.quotaBytes = *quota, .maxKeys = static_cast<std::uint32_t>(*keys)};
    }
    if (*account) {
        const auto accountKeys = validObjectKeys(**account, {"profile", "refresh", "signing"});
        if (!accountKeys)
            return jsonValueInvalid<ProviderManifest>("account_permission_keys");
        const auto profile = requiredBool(**account, "profile");
        const auto refresh = requiredBool(**account, "refresh");
        const auto signing = requiredBool(**account, "signing");
        if (!profile || !refresh || !signing)
            return jsonValueInvalid<ProviderManifest>("account_permission");
        manifest.permissions.account = AccountPermission{.profile = *profile, .refresh = *refresh, .signing = *signing};
    }

    const auto license         = optionalString(value, "license");
    const auto language        = optionalString(value, "language");
    const auto typeDefinitions = optionalString(value, "typeDefinitions");
    if (!license || !language || !typeDefinitions) {
        return jsonValueInvalid<ProviderManifest>("optional_metadata");
    }
    manifest.license         = *license;
    manifest.language        = *language;
    manifest.typeDefinitions = *typeDefinitions;
    const auto auth          = optionalObject(value, "auth");
    if (!auth)
        return jsonValueInvalid<ProviderManifest>("auth_object");
    if (*auth) {
        const auto authKeys = validObjectKeys(**auth, {"methods"});
        if (!authKeys)
            return jsonValueInvalid<ProviderManifest>("auth_keys");
        const auto methods = stringArray<std::string>(
            **auth, "methods", [](std::string_view text) { return domain::Result<std::string>{std::string{text}}; });
        if (!methods)
            return jsonValueInvalid<ProviderManifest>("auth_methods");
        manifest.authMethods = *methods;
    }

    const auto valid = validateManifest(manifest);
    if (!valid.has_value()) {
        return std::unexpected(valid.error());
    }
    return manifest;
}

}  // namespace

domain::Result<ProviderManifest> parseManifestJson(std::string_view json) {
    const auto root = readManifestDocument(json);
    if (!root)
        return jsonValueInvalid<ProviderManifest>("json_parse");
    return parseManifestElement(*root);
}

domain::Result<std::string> canonicalManifestJson(std::string_view json) {
    const auto root = readManifestDocument(json);
    if (!root)
        return jsonValueInvalid<std::string>("json_parse");
    const auto manifest = parseManifestElement(*root);
    if (!manifest)
        return std::unexpected(manifest.error());
    std::string output;
    appendCanonicalJson(*root, output);
    return output;
}

}  // namespace toneferry::core::plugin
