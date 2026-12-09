module;

#include <iguana/json_reader.hpp>

module ToneFerry.Core.Plugin;

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin.Detail.ManifestReader;

namespace tone_ferry::core::plugin
{
namespace
{

using iguana::jarray;
using iguana::jobject;
using iguana::jvalue;

template <typename T> domain::Result<T> json_value_invalid(std::string detail)
{
    domain::ServiceError error{
        .code_        = domain::ErrorCode::InvalidArgument,
        .messageKey_  = "plugin.manifest_json_invalid",
        .safeDetails_ = {{"reason", std::move(detail)}},
    };
    return std::unexpected(std::move(error));
}

bool valid_object_keys(const jobject& value, std::initializer_list<std::string_view> allowed)
{
    return std::ranges::all_of(value, [&](const auto& field) {
        return !field.second.is_undefined() && std::ranges::contains(allowed, field.first);
    });
}

template <typename T> const T* field(const jobject& value, const char* key)
{
    const auto member = value.find(key);
    return member == value.end() ? nullptr : std::get_if<T>(&member->second);
}

domain::Result<std::string> required_string(const jobject& value, const char* key)
{
    if (const auto* text = field<std::string>(value, key))
        return *text;
    return json_value_invalid<std::string>("missing_or_invalid_string_field");
}

domain::Result<std::optional<std::string>> optional_string(const jobject& value, const char* key)
{
    if (!value.contains(key))
        return std::nullopt;
    if (const auto* text = field<std::string>(value, key))
        return std::optional{*text};
    return json_value_invalid<std::optional<std::string>>("optional_string_field");
}

domain::Result<const jobject*> optional_object(const jobject& value, const char* key)
{
    if (const auto* result = field<jobject>(value, key))
        return result;
    if (!value.contains(key))
        return nullptr;
    return json_value_invalid<const jobject*>("optional_object_field");
}

domain::Result<std::uint64_t> required_u_int(const jobject& value, const char* key)
{
    if (const auto* number = field<double>(value, key))
    {
        // The lexer already checked uint64 range. Values near UINT64_MAX can
        // round up to 2^64 in the DOM; all are outside the v1 field limits.
        constexpr auto kMaximum = std::numeric_limits<std::uint64_t>::max();
        if (*number >= static_cast<double>(kMaximum))
            return kMaximum;
        return static_cast<std::uint64_t>(*number);
    }
    return json_value_invalid<std::uint64_t>("unsigned_integer_field");
}

domain::Result<bool> required_bool(const jobject& value, const char* key)
{
    if (const auto* flag = field<bool>(value, key))
        return *flag;
    return json_value_invalid<bool>("boolean_field");
}

template <typename T, typename Converter>
domain::Result<std::vector<T>> string_array(const jobject& value, const char* key, Converter converter)
{
    const auto* array = field<jarray>(value, key);
    if (!array)
        return json_value_invalid<std::vector<T>>("array_field_type");
    std::vector<T> result;
    result.reserve(array->size());
    for (const auto& item : *array)
    {
        const auto* text = std::get_if<std::string>(&item);
        if (!text)
            return json_value_invalid<std::vector<T>>("array_item_type");
        auto converted = converter(*text);
        if (!converted)
            return std::unexpected(converted.error());
        result.push_back(std::move(*converted));
    }
    return result;
}

std::optional<ProviderMode> parse_mode(std::string_view value)
{
    if (value == "local_only")
    {
        return ProviderMode::LocalOnly;
    }
    if (value == "remote")
    {
        return ProviderMode::Remote;
    }
    if (value == "hybrid")
    {
        return ProviderMode::Hybrid;
    }
    return std::nullopt;
}

std::optional<ProviderCapability> parse_capability(std::string_view value)
{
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

std::string escape_json(std::string_view value)
{
    std::string result;
    result.reserve(value.size() + 2);
    result.push_back('"');
    for (const unsigned char character : value)
    {
        switch (character)
        {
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
            if (character < 0x20)
            {
                constexpr std::string_view kHex  = "0123456789abcdef";
                result                          += "\\u00";
                result.push_back(kHex[character >> 4U]);
                result.push_back(kHex[character & 0x0fU]);
            }
            else
            {
                result.push_back(static_cast<char>(character));
            }
        }
    }
    result.push_back('"');
    return result;
}

// All admitted object keys are ASCII, so byte order is also JCS UTF-16 order.
// The v1 schema admits only small unsigned integers, not floating-point numbers.
void append_canonical_json(const jvalue& value, std::string& output)
{
    if (const auto* fields = std::get_if<jobject>(&value))
    {
        output.push_back('{');
        bool first = true;
        for (const auto& [key, child] : *fields)
        {
            if (!first)
                output.push_back(',');
            first   = false;
            output += escape_json(key);
            output.push_back(':');
            append_canonical_json(child, output);
        }
        output.push_back('}');
    }
    else if (const auto* items = std::get_if<jarray>(&value))
    {
        output.push_back('[');
        for (std::size_t index = 0; index < items->size(); ++index)
        {
            if (index != 0)
                output.push_back(',');
            append_canonical_json((*items)[index], output);
        }
        output.push_back(']');
    }
    else if (const auto* text = std::get_if<std::string>(&value))
    {
        output += escape_json(*text);
    }
    else if (const auto* number = std::get_if<double>(&value))
    {
        output += std::to_string(static_cast<std::uint64_t>(*number));
    }
    else
    {
        output += std::get<bool>(value) ? "true" : "false";
    }
}

domain::Result<ProviderManifest> parse_manifest_element(const jvalue& root)
{
    const auto* object = std::get_if<jobject>(&root);
    if (!object)
        return json_value_invalid<ProviderManifest>("manifest_object");
    const auto& value = *object;
    if (!valid_object_keys(value, {"manifestVersion", "id", "version", "displayName", "mode", "license", "runtime",
                                   "api", "entry", "authEntry", "capabilities", "permissions", "auth", "signer",
                                   "language", "typeDefinitions"}))
    {
        return json_value_invalid<ProviderManifest>("manifest_object");
    }

    ProviderManifest manifest;
    const auto       version        = required_u_int(value, "manifestVersion");
    const auto       id             = required_string(value, "id");
    const auto       packageVersion = required_string(value, "version");
    const auto       displayName    = required_string(value, "displayName");
    const auto       modeText       = required_string(value, "mode");
    const auto       runtime        = field<jobject>(value, "runtime");
    const auto       api            = field<jobject>(value, "api");
    const auto       entry          = required_string(value, "entry");
    const auto       authEntry      = optional_string(value, "authEntry");
    const auto       signer         = field<jobject>(value, "signer");
    if (!version || !id || !packageVersion || !displayName || !modeText || !runtime || !api || !entry || !authEntry ||
        !signer)
    {
        return json_value_invalid<ProviderManifest>("required_field");
    }
    if (*version > std::numeric_limits<std::uint32_t>::max())
    {
        return json_value_invalid<ProviderManifest>("manifest_version_range");
    }
    const auto mode = parse_mode(*modeText);
    if (!mode.has_value())
    {
        return json_value_invalid<ProviderManifest>("mode_value");
    }
    manifest.manifestVersion = static_cast<std::uint32_t>(*version);
    manifest.id_             = *id;
    manifest.version_        = *packageVersion;
    manifest.displayName_    = *displayName;
    manifest.mode_           = *mode;
    manifest.entry_          = *entry;
    manifest.authEntry_      = *authEntry;

    const auto runtimeKeys    = valid_object_keys(*runtime, {"name", "version"});
    const auto runtimeName    = required_string(*runtime, "name");
    const auto runtimeVersion = required_string(*runtime, "version");
    const auto apiKeys        = valid_object_keys(*api, {"host", "provider", "auth"});
    const auto hostApi        = required_string(*api, "host");
    const auto providerApi    = required_string(*api, "provider");
    const auto authApi        = optional_string(*api, "auth");
    const auto signerKeys     = valid_object_keys(*signer, {"keyId"});
    const auto signerKeyId    = required_string(*signer, "keyId");
    if (!runtimeKeys || !runtimeName || !runtimeVersion || !apiKeys || !hostApi || !providerApi || !authApi ||
        !signerKeys || !signerKeyId)
    {
        return json_value_invalid<ProviderManifest>("nested_field");
    }
    manifest.runtime_     = {.name_ = *runtimeName, .version_ = *runtimeVersion};
    manifest.api_         = {.host_ = *hostApi, .provider_ = *providerApi, .auth_ = *authApi};
    manifest.signerKeyId_ = *signerKeyId;

    const auto capabilities = string_array<ProviderCapability>(value, "capabilities", [](std::string_view text) {
        const auto capability = parse_capability(text);
        if (!capability.has_value())
        {
            return json_value_invalid<ProviderCapability>("capability_value");
        }
        return domain::Result<ProviderCapability>{*capability};
    });
    if (!capabilities)
    {
        return std::unexpected(capabilities.error());
    }
    manifest.capabilities_ = *capabilities;

    const auto permissions = field<jobject>(value, "permissions");
    if (!permissions || !valid_object_keys(*permissions, {"network", "storage", "account", "localMedia"}))
    {
        return json_value_invalid<ProviderManifest>("permissions_object");
    }
    const auto localMedia = required_bool(*permissions, "localMedia");
    if (!localMedia)
    {
        return json_value_invalid<ProviderManifest>("local_media_permission");
    }
    manifest.permissions_.localMedia_ = *localMedia;
    const auto network                = optional_object(*permissions, "network");
    const auto storage                = optional_object(*permissions, "storage");
    const auto account                = optional_object(*permissions, "account");
    if (!network || !storage || !account)
    {
        return json_value_invalid<ProviderManifest>("permission_object");
    }
    if (*network)
    {
        const auto networkKeys = valid_object_keys(**network, {"hosts", "methods", "maxResponseBytes"});
        if (!networkKeys)
            return json_value_invalid<ProviderManifest>("network_permission_keys");
        const auto hosts = string_array<std::string>(
            **network, "hosts", [](std::string_view text) { return domain::Result<std::string>{std::string{text}}; });
        const auto methods = string_array<std::string>(
            **network, "methods", [](std::string_view text) { return domain::Result<std::string>{std::string{text}}; });
        const auto maxBytes = required_u_int(**network, "maxResponseBytes");
        if (!hosts || !methods || !maxBytes)
            return json_value_invalid<ProviderManifest>("network_permission");
        manifest.permissions_.network_ =
            NetworkPermission{.hosts_ = *hosts, .methods_ = *methods, .maxResponseBytes_ = *maxBytes};
    }
    if (*storage)
    {
        const auto storageKeys = valid_object_keys(**storage, {"quotaBytes", "maxKeys"});
        if (!storageKeys)
            return json_value_invalid<ProviderManifest>("storage_permission_keys");
        const auto quota = required_u_int(**storage, "quotaBytes");
        const auto keys  = required_u_int(**storage, "maxKeys");
        if (!quota || !keys || *keys > std::numeric_limits<std::uint32_t>::max())
            return json_value_invalid<ProviderManifest>("storage_permission");
        manifest.permissions_.storage_ =
            StoragePermission{.quotaBytes_ = *quota, .maxKeys_ = static_cast<std::uint32_t>(*keys)};
    }
    if (*account)
    {
        const auto accountKeys = valid_object_keys(**account, {"profile", "refresh", "signing"});
        if (!accountKeys)
            return json_value_invalid<ProviderManifest>("account_permission_keys");
        const auto profile = required_bool(**account, "profile");
        const auto refresh = required_bool(**account, "refresh");
        const auto signing = required_bool(**account, "signing");
        if (!profile || !refresh || !signing)
            return json_value_invalid<ProviderManifest>("account_permission");
        manifest.permissions_.account_ =
            AccountPermission{.profile_ = *profile, .refresh_ = *refresh, .signing_ = *signing};
    }

    const auto license         = optional_string(value, "license");
    const auto language        = optional_string(value, "language");
    const auto typeDefinitions = optional_string(value, "typeDefinitions");
    if (!license || !language || !typeDefinitions)
    {
        return json_value_invalid<ProviderManifest>("optional_metadata");
    }
    manifest.license_         = *license;
    manifest.language_        = *language;
    manifest.typeDefinitions_ = *typeDefinitions;
    const auto auth           = optional_object(value, "auth");
    if (!auth)
        return json_value_invalid<ProviderManifest>("auth_object");
    if (*auth)
    {
        const auto authKeys = valid_object_keys(**auth, {"methods"});
        if (!authKeys)
            return json_value_invalid<ProviderManifest>("auth_keys");
        const auto methods = string_array<std::string>(
            **auth, "methods", [](std::string_view text) { return domain::Result<std::string>{std::string{text}}; });
        if (!methods)
            return json_value_invalid<ProviderManifest>("auth_methods");
        manifest.authMethods_ = *methods;
    }

    const auto valid = validate_manifest(manifest);
    if (!valid.has_value())
    {
        return std::unexpected(valid.error());
    }
    return manifest;
}

bool ascii_matches(std::string_view text, std::initializer_list<std::string_view> names)
{
    const auto lower{[](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; }};
    return std::ranges::any_of(
        names, [&](auto name) { return std::ranges::equal(text, name, std::ranges::equal_to{}, lower); });
}

bool storage_tree_allowed(const jvalue& node)
{
    if (const auto* object{std::get_if<jobject>(&node)})
    {
        for (const auto& [key, child] : *object)
        {
            if (const auto* tag{std::get_if<std::string>(&child)};
                tag && ascii_matches(key, {"type", "kind", "$type"}) &&
                ascii_matches(*tag, {"token", "cookie", "secrethandle", "authresponse", "authenticationresponse"}))
                return false;
            if (!storage_tree_allowed(child))
                return false;
        }
    }
    else if (const auto* array{std::get_if<jarray>(&node)})
        return std::ranges::all_of(*array, storage_tree_allowed);
    /* en: A duplicate key is ambiguous even when its last spelling looks harmless.
     * zh_CN: 重复键存在歧义，即使最后一个值看起来无害也应拒绝。 */
    return !node.is_undefined();
}

}  // namespace

bool storage_json_allowed(std::string_view json)
{
    const auto root{read_storage_document(json)};
    return root && storage_tree_allowed(*root);
}

domain::Result<ProviderManifest> parse_manifest_json(std::string_view json)
{
    const auto root = read_manifest_document(json);
    if (!root)
        return json_value_invalid<ProviderManifest>("json_parse");
    return parse_manifest_element(*root);
}

domain::Result<std::string> canonical_manifest_json(std::string_view json)
{
    const auto root = read_manifest_document(json);
    if (!root)
        return json_value_invalid<std::string>("json_parse");
    const auto manifest = parse_manifest_element(*root);
    if (!manifest)
        return std::unexpected(manifest.error());
    std::string output;
    append_canonical_json(*root, output);
    return output;
}

}  // namespace tone_ferry::core::plugin
