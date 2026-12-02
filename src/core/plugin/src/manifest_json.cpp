#include "toneferry/core/plugin/provider_manifest.hpp"

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <simdjson.h>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace toneferry::core::plugin {
namespace {

using simdjson::dom::element;
using simdjson::dom::object;

domain::Result<void> jsonInvalid(std::string detail = {}) {
    domain::ServiceError error{
        .code        = domain::ErrorCode::InvalidArgument,
        .messageKey  = "plugin.manifest_json_invalid",
        .safeDetails = {},
    };
    if (!detail.empty()) {
        error.safeDetails.emplace("reason", std::move(detail));
    }
    return std::unexpected(std::move(error));
}

template <typename T> domain::Result<T> jsonValueInvalid(std::string detail = {}) {
    const auto result = jsonInvalid(std::move(detail));
    return std::unexpected(result.error());
}

bool containsKey(std::initializer_list<std::string_view> allowed, std::string_view key) {
    return std::ranges::find(allowed, key) != allowed.end();
}

domain::Result<void> validateObjectKeys(object value, std::initializer_list<std::string_view> allowed) {
    std::unordered_set<std::string_view> keys;
    for (const auto field : value) {
        const std::string_view key = field.key;
        if (!keys.insert(key).second || !containsKey(allowed, key)) {
            return jsonInvalid("duplicate_or_unknown_field");
        }
    }
    return {};
}

domain::Result<std::string> requiredString(object value, std::string_view key) {
    std::string_view text;
    const auto       error = value[key].get_string().get(text);
    if (error != simdjson::SUCCESS) {
        return jsonValueInvalid<std::string>("missing_or_invalid_string_field");
    }
    return std::string{text};
}

domain::Result<std::optional<std::string>> optionalString(object value, std::string_view key) {
    std::string_view text;
    const auto       error = value[key].get_string().get(text);
    if (error == simdjson::NO_SUCH_FIELD) {
        return std::nullopt;
    }
    if (error != simdjson::SUCCESS) {
        return jsonValueInvalid<std::optional<std::string>>("optional_string_field");
    }
    return std::optional<std::string>{std::string{text}};
}

domain::Result<object> requiredObject(object value, std::string_view key) {
    object     result;
    const auto error = value[key].get_object().get(result);
    if (error != simdjson::SUCCESS) {
        return jsonValueInvalid<object>("missing_or_invalid_object_field");
    }
    return result;
}

domain::Result<std::optional<object>> optionalObject(object value, std::string_view key) {
    object     result;
    const auto error = value[key].get_object().get(result);
    if (error == simdjson::NO_SUCH_FIELD) {
        return std::nullopt;
    }
    if (error != simdjson::SUCCESS) {
        return jsonValueInvalid<std::optional<object>>("optional_object_field");
    }
    return std::optional<object>{result};
}

domain::Result<std::uint64_t> requiredUInt(object value, std::string_view key) {
    std::uint64_t result = 0;
    if (value[key].get(result) != simdjson::SUCCESS) {
        return jsonValueInvalid<std::uint64_t>("unsigned_integer_field");
    }
    return result;
}

domain::Result<bool> requiredBool(object value, std::string_view key) {
    bool result = false;
    if (value[key].get(result) != simdjson::SUCCESS) {
        return jsonValueInvalid<bool>("boolean_field");
    }
    return result;
}

template <typename T, typename Converter>
domain::Result<std::vector<T>> stringArray(object value, std::string_view key, Converter converter) {
    simdjson::dom::array array;
    if (value[key].get_array().get(array) != simdjson::SUCCESS) {
        return jsonValueInvalid<std::vector<T>>("array_field_type");
    }
    std::vector<T> result;
    for (const element item : array) {
        std::string_view text;
        if (item.get_string().get(text) != simdjson::SUCCESS) {
            return jsonValueInvalid<std::vector<T>>("array_item_type");
        }
        auto converted = converter(text);
        if (!converted.has_value()) {
            return std::unexpected(converted.error());
        }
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
bool appendCanonicalJson(element value, std::string& output) {
    using simdjson::dom::element_type;
    switch (value.type()) {
    case element_type::OBJECT: {
        object fields;
        if (value.get_object().get(fields) != simdjson::SUCCESS) {
            return false;
        }
        std::vector<std::pair<std::string_view, element>> ordered;
        for (const auto field : fields) {
            ordered.emplace_back(field.key, field.value);
        }
        std::ranges::sort(ordered, {}, [](const auto& field) { return field.first; });
        output.push_back('{');
        for (std::size_t index = 0; index < ordered.size(); ++index) {
            if (index != 0) {
                output.push_back(',');
            }
            output += escapeJson(ordered[index].first);
            output.push_back(':');
            if (!appendCanonicalJson(ordered[index].second, output)) {
                return false;
            }
        }
        output.push_back('}');
        return true;
    }
    case element_type::ARRAY: {
        simdjson::dom::array items;
        if (value.get_array().get(items) != simdjson::SUCCESS) {
            return false;
        }
        output.push_back('[');
        bool first = true;
        for (const auto item : items) {
            if (!first) {
                output.push_back(',');
            }
            first = false;
            if (!appendCanonicalJson(item, output)) {
                return false;
            }
        }
        output.push_back(']');
        return true;
    }
    case element_type::STRING: {
        std::string_view text;
        if (value.get_string().get(text) != simdjson::SUCCESS) {
            return false;
        }
        output += escapeJson(text);
        return true;
    }
    case element_type::INT64:
    case element_type::UINT64: {
        std::uint64_t integer = 0;
        if (value.get_uint64().get(integer) != simdjson::SUCCESS ||
            integer > std::numeric_limits<std::uint32_t>::max()) {
            return false;
        }
        output += std::to_string(integer);
        return true;
    }
    case element_type::BOOL: {
        bool flag = false;
        if (value.get_bool().get(flag) != simdjson::SUCCESS) {
            return false;
        }
        output += flag ? "true" : "false";
        return true;
    }
    default:
        return false;
    }
}

domain::Result<ProviderManifest> parseManifestElement(element root) {
    object value;
    if (root.get_object().get(value) != simdjson::SUCCESS ||
        !validateObjectKeys(value, {"manifestVersion", "id", "version", "displayName", "mode", "license", "runtime",
                                    "api", "entry", "authEntry", "capabilities", "permissions", "auth", "signer",
                                    "language", "typeDefinitions"})
             .has_value()) {
        return jsonValueInvalid<ProviderManifest>("manifest_object");
    }

    ProviderManifest manifest;
    const auto       version        = requiredUInt(value, "manifestVersion");
    const auto       id             = requiredString(value, "id");
    const auto       packageVersion = requiredString(value, "version");
    const auto       displayName    = requiredString(value, "displayName");
    const auto       modeText       = requiredString(value, "mode");
    const auto       runtime        = requiredObject(value, "runtime");
    const auto       api            = requiredObject(value, "api");
    const auto       entry          = requiredString(value, "entry");
    const auto       authEntry      = optionalString(value, "authEntry");
    const auto       signer         = requiredObject(value, "signer");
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

    const auto runtimeKeys    = validateObjectKeys(*runtime, {"name", "version"});
    const auto runtimeName    = requiredString(*runtime, "name");
    const auto runtimeVersion = requiredString(*runtime, "version");
    const auto apiKeys        = validateObjectKeys(*api, {"host", "provider", "auth"});
    const auto hostApi        = requiredString(*api, "host");
    const auto providerApi    = requiredString(*api, "provider");
    const auto authApi        = optionalString(*api, "auth");
    const auto signerKeys     = validateObjectKeys(*signer, {"keyId"});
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

    const auto permissions = requiredObject(value, "permissions");
    if (!permissions ||
        !validateObjectKeys(*permissions, {"network", "storage", "account", "localMedia"}).has_value()) {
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
    if (network->has_value()) {
        const auto networkKeys = validateObjectKeys(**network, {"hosts", "methods", "maxResponseBytes"});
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
    if (storage->has_value()) {
        const auto storageKeys = validateObjectKeys(**storage, {"quotaBytes", "maxKeys"});
        if (!storageKeys)
            return jsonValueInvalid<ProviderManifest>("storage_permission_keys");
        const auto quota = requiredUInt(**storage, "quotaBytes");
        const auto keys  = requiredUInt(**storage, "maxKeys");
        if (!quota || !keys || *keys > std::numeric_limits<std::uint32_t>::max())
            return jsonValueInvalid<ProviderManifest>("storage_permission");
        manifest.permissions.storage =
            StoragePermission{.quotaBytes = *quota, .maxKeys = static_cast<std::uint32_t>(*keys)};
    }
    if (account->has_value()) {
        const auto accountKeys = validateObjectKeys(**account, {"profile", "refresh", "signing"});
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
    if (auth->has_value()) {
        const auto authKeys = validateObjectKeys(**auth, {"methods"});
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
    simdjson::dom::parser parser;
    element               root;
    if (parser.parse(json).get(root) != simdjson::SUCCESS) {
        return jsonValueInvalid<ProviderManifest>("json_parse");
    }
    return parseManifestElement(root);
}

domain::Result<std::string> canonicalManifestJson(std::string_view json) {
    simdjson::dom::parser parser;
    element               root;
    if (parser.parse(json).get(root) != simdjson::SUCCESS) {
        return jsonValueInvalid<std::string>("json_parse");
    }
    const auto manifest = parseManifestElement(root);
    if (!manifest) {
        return std::unexpected(manifest.error());
    }
    std::string output;
    if (!appendCanonicalJson(root, output)) {
        return jsonValueInvalid<std::string>("canonicalization");
    }
    return output;
}

}  // namespace toneferry::core::plugin
