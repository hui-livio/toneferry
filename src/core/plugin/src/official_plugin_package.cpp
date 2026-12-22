module;

#include <iguana/json_reader.hpp>
#include <sodium.h>
#include <zip.h>

module ToneFerry.Core.Plugin;

import std;
import :ZipDirectory;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin.Detail.ManifestReader;

namespace tone_ferry::core::plugin
{
namespace
{

using Files     = std::map<std::string, std::string, std::less<>>;
using Digest    = PluginPackageDigest;
using Signature = std::array<unsigned char, crypto_sign_ed25519_BYTES>;

constexpr std::uint64_t    kMaxManifestBytes    = 64 * 1024;
constexpr std::uint64_t    kMaxSignatureBytes   = 4 * 1024;
constexpr std::uint64_t    kMaxFileBytes        = 16ULL * 1024 * 1024;
constexpr std::uint64_t    kMaxExpandedBytes    = 64ULL * 1024 * 1024;
constexpr std::uint64_t    kMaxCompressionRatio = 100;
constexpr std::string_view kManifestPath        = "manifest.json";
constexpr std::string_view kSignaturePath       = "signature.json";
constexpr std::string_view kSignatureDomain     = "ToneFerry-Plugin-Signature-V1";

static_assert(Ed25519PublicKey{}.size() == crypto_sign_ed25519_PUBLICKEYBYTES);
static_assert(Digest{}.size() == crypto_hash_sha256_BYTES);

template <typename T> domain::Result<T> reject(const char* key)
{
    return std::unexpected(domain::ServiceError{
        .code_        = domain::ErrorCode::IntegrityFailure,
        .messageKey_  = key,
        .safeDetails_ = {},
    });
}

bool valid_entry_type(zip_t* archive, zip_uint64_t index, bool directory)
{
    zip_uint8_t  system{};
    zip_uint32_t attributes{};
    if (zip_file_get_external_attributes(archive, index, 0, &system, &attributes) != 0)
    {
        return false;
    }
    if (system == ZIP_OPSYS_UNIX || system == ZIP_OPSYS_OS_X)
    {
        // POSIX file type bits are stored in the upper half of ZIP external attributes.
        constexpr zip_uint32_t kTypeMask      = 0170000U;
        constexpr zip_uint32_t kRegularFile   = 0100000U;
        constexpr zip_uint32_t kDirectoryFile = 0040000U;
        const auto             type           = (attributes >> 16U) & kTypeMask;
        return type == 0 || type == (directory ? kDirectoryFile : kRegularFile);
    }
    if (system == ZIP_OPSYS_DOS || system == ZIP_OPSYS_WINDOWS_NTFS || system == ZIP_OPSYS_VFAT)
    {
        constexpr zip_uint32_t kProhibited    = 0x08U | 0x40U;  // Volume label and device.
        constexpr zip_uint32_t kDirectoryFlag = 0x10U;
        return (attributes & kProhibited) == 0 && ((attributes & kDirectoryFlag) == 0 || directory);
    }
    return false;
}

bool valid_entry(const zip_stat_t& entry, std::uint64_t expanded)
{
    constexpr zip_uint64_t kRequired =
        ZIP_STAT_SIZE | ZIP_STAT_COMP_SIZE | ZIP_STAT_COMP_METHOD | ZIP_STAT_ENCRYPTION_METHOD;
    // Output and ratio limits do not bound the memory used by every decoder.
    if ((entry.valid & kRequired) != kRequired ||
        (entry.comp_method != ZIP_CM_STORE && entry.comp_method != ZIP_CM_DEFLATE) ||
        entry.encryption_method != ZIP_EM_NONE || entry.size > kMaxFileBytes ||
        entry.size > kMaxExpandedBytes - expanded)
    {
        return false;
    }
    // Avoid overflowing compressed_size * maxCompressionRatio.
    return entry.size == 0 || (entry.size - 1) / kMaxCompressionRatio < entry.comp_size;
}

std::optional<std::string> read_entry(zip_t* archive, zip_uint64_t index, std::size_t size)
{
    std::unique_ptr<zip_file_t, decltype(&zip_fclose)> file{zip_fopen_index(archive, index, 0), zip_fclose};
    if (!file)
    {
        return std::nullopt;
    }
    std::string content(size, '\0');
    std::size_t offset = 0;
    while (offset < size)
    {
        const auto count = zip_fread(file.get(), content.data() + offset, size - offset);
        if (count <= 0 || static_cast<std::uint64_t>(count) > size - offset)
        {
            return std::nullopt;
        }
        offset += static_cast<std::size_t>(count);
    }
    char extra{};
    if (zip_fread(file.get(), &extra, 1) != 0 || zip_fclose(file.release()) != 0)
    {
        return std::nullopt;
    }
    return content;
}

domain::Result<Files> read_package(std::span<const std::byte> bytes)
{
    if (bytes.empty() || bytes.size() > kOfficialPluginArchiveMaxBytes)
    {
        return reject<Files>("plugin.package_size_invalid");
    }
    const auto names = inspect_zip_directory(bytes);
    if (!names)
    {
        return reject<Files>(names.error());
    }
    auto* source = zip_source_buffer_create(bytes.data(), bytes.size(), 0, nullptr);
    if (source == nullptr)
    {
        return reject<Files>("plugin.package_open_failed");
    }
    std::unique_ptr<zip_t, decltype(&zip_discard)> archive{
        zip_open_from_source(source, ZIP_RDONLY | ZIP_CHECKCONS, nullptr), zip_discard};
    if (!archive)
    {
        zip_source_free(source);
        return reject<Files>("plugin.package_open_failed");
    }
    if (zip_get_num_entries(archive.get(), 0) != static_cast<zip_int64_t>(names->size()))
    {
        return reject<Files>("plugin.package_entry_count_invalid");
    }

    Files         files;
    std::uint64_t expanded{};
    for (std::size_t index = 0; index < names->size(); ++index)
    {
        const auto  entryIndex  = static_cast<zip_uint64_t>(index);
        const auto  name        = (*names)[index];
        const char* libraryName = zip_get_name(archive.get(), entryIndex, ZIP_FL_ENC_RAW);
        const bool  directory   = name.ends_with('/');
        if (libraryName == nullptr || name != libraryName || !valid_entry_type(archive.get(), entryIndex, directory))
        {
            return reject<Files>("plugin.package_path_invalid");
        }
        const auto path = directory ? name.substr(0, name.size() - 1) : name;

        zip_stat_t entry{};
        if (zip_stat_index(archive.get(), entryIndex, 0, &entry) != 0 || !valid_entry(entry, expanded) ||
            (directory && entry.size != 0))
        {
            return reject<Files>("plugin.package_entry_invalid");
        }
        if ((name == kManifestPath && entry.size > kMaxManifestBytes) ||
            (name == kSignaturePath && entry.size > kMaxSignatureBytes))
        {
            return reject<Files>("plugin.package_json_metadata_limit");
        }
        expanded      += entry.size;
        auto contents  = read_entry(archive.get(), entryIndex, static_cast<std::size_t>(entry.size));
        if (!contents)
        {
            return reject<Files>("plugin.package_read_failed");
        }
        if (!directory)
        {
            files.emplace(path, std::move(*contents));
        }
    }
    return files;
}

template <std::size_t Size> std::optional<std::array<unsigned char, Size>> decode_base64(std::string_view encoded)
{
    constexpr int                   kVariant = sodium_base64_VARIANT_URLSAFE_NO_PADDING;
    std::array<unsigned char, Size> bytes{};
    std::size_t                     size{};
    if (sodium_base642bin(bytes.data(), bytes.size(), encoded.data(), encoded.size(), nullptr, &size, nullptr,
                          kVariant) != 0 ||
        size != bytes.size())
    {
        return std::nullopt;
    }
    std::array<char, sodium_base64_ENCODED_LEN(Size, kVariant)> canonical{};
    sodium_bin2base64(canonical.data(), canonical.size(), bytes.data(), bytes.size(), kVariant);
    if (encoded != canonical.data())
    {
        return std::nullopt;
    }
    return bytes;
}

Digest sha256(std::string_view content)
{
    Digest digest{};
    crypto_hash_sha256(digest.data(), reinterpret_cast<const unsigned char*>(content.data()), content.size());
    return digest;
}

std::string fingerprint(const Ed25519PublicKey& key)
{
    const auto digest = sha256({reinterpret_cast<const char*>(key.data()), key.size()});
    std::array<char, 2 * crypto_hash_sha256_BYTES + 1> hex{};
    sodium_bin2hex(hex.data(), hex.size(), digest.data(), digest.size());
    return std::string{"sha256:"} + hex.data();
}

struct SignatureRecord
{
    std::string      keyId_;
    Ed25519PublicKey publicKey_;
    Signature        signature_;
};

template <typename T> const T* field(const iguana::jobject& object, const char* key)
{
    const auto found = object.find(key);
    return found == object.end() ? nullptr : std::get_if<T>(&found->second);
}

std::optional<SignatureRecord> parse_signature(std::string_view input)
{
    const auto root = read_manifest_document(input);
    if (!root)
    {
        return std::nullopt;
    }
    const auto*           object      = std::get_if<iguana::jobject>(&*root);
    constexpr std::size_t kFieldCount = 7;
    if (object == nullptr || object->size() != kFieldCount)
    {
        return std::nullopt;
    }
    const auto* version              = field<double>(*object, "signatureVersion");
    const auto* algorithm            = field<std::string>(*object, "algorithm");
    const auto* hash                 = field<std::string>(*object, "hash");
    const auto* keyId                = field<std::string>(*object, "keyId");
    const auto* publicKey            = field<std::string>(*object, "publicKey");
    const auto* publicKeyFingerprint = field<std::string>(*object, "publicKeyFingerprint");
    const auto* signature            = field<std::string>(*object, "signature");
    if (!version || *version != 1 || !algorithm || *algorithm != "Ed25519" || !hash || *hash != "SHA-256" || !keyId ||
        keyId->empty() || !publicKey || !publicKeyFingerprint || !signature)
    {
        return std::nullopt;
    }
    const auto key   = decode_base64<crypto_sign_ed25519_PUBLICKEYBYTES>(*publicKey);
    const auto bytes = decode_base64<crypto_sign_ed25519_BYTES>(*signature);
    if (!key || !bytes || fingerprint(*key) != *publicKeyFingerprint)
    {
        return std::nullopt;
    }
    return SignatureRecord{.keyId_ = *keyId, .publicKey_ = *key, .signature_ = *bytes};
}

void append_length(std::string& output, std::uint64_t length)
{
    for (int shift = 56; shift >= 0; shift -= 8)
    {
        output.push_back(static_cast<char>((length >> shift) & 0xffU));
    }
}

void append_field(std::string& output, std::string_view fieldBytes)
{
    append_length(output, fieldBytes.size());
    output.append(fieldBytes);
}

void append_digest(std::string& output, std::string_view contents)
{
    const auto digest = sha256(contents);
    output.append(reinterpret_cast<const char*>(digest.data()), digest.size());
}

std::string signing_message(std::string_view rawManifest, std::string_view canonical, const Files& payload)
{
    std::string message;
    append_field(message, kSignatureDomain);
    append_field(message, canonical);
    append_digest(message, rawManifest);
    append_length(message, payload.size());
    for (const auto& [path, contents] : payload)
    {
        append_field(message, path);
        append_digest(message, contents);
    }
    return message;
}

}  // namespace

domain::Result<VerifiedOfficialPlugin> verify_official_local_plugin(std::span<const std::byte>             archive,
                                                                    const std::optional<Ed25519PublicKey>& officialKey)
{
    if (!officialKey)
    {
        return reject<VerifiedOfficialPlugin>("plugin.official_key_unconfigured");
    }
    if (sodium_init() < 0)
    {
        return reject<VerifiedOfficialPlugin>("plugin.signature_backend_failed");
    }
    auto files = read_package(archive);
    if (!files)
    {
        return std::unexpected(std::move(files.error()));
    }
    // Remove metadata from the payload so the signed file set and the runtime file set are identical.
    auto rawManifest  = files->extract(std::string{kManifestPath});
    auto rawSignature = files->extract(std::string{kSignaturePath});
    if (rawManifest.empty() || rawSignature.empty())
    {
        return reject<VerifiedOfficialPlugin>("plugin.package_metadata_missing");
    }
    auto manifest = parse_manifest_json(rawManifest.mapped());
    if (!manifest)
    {
        return reject<VerifiedOfficialPlugin>("plugin.package_manifest_invalid");
    }
    /* en: Both host and worker enter through this gate. Only admit methods the local session can dispatch.
     * zh_CN: 宿主和 Worker 共用此入口，只接受本地会话能实际分派的能力。 */
    const auto& capabilities{manifest->capabilities_};
    using enum ProviderCapability;
    const bool searchApi{manifest->api_.host_ == "1.1" && manifest->api_.provider_ == "1.1"};
    if (std::ranges::contains(capabilities, Search) != searchApi || !std::ranges::contains(capabilities, Playback) ||
        !std::ranges::all_of(capabilities, [](ProviderCapability capability) {
            return capability == ImportLocal || capability == Playback || capability == Lyrics || capability == Search;
        }))
    {
        return reject<VerifiedOfficialPlugin>("plugin.package_official_capabilities_invalid");
    }
    if (manifest->id_ != kOfficialLocalPluginId || manifest->mode_ != ProviderMode::LocalOnly ||
        manifest->permissions_.account_.has_value() || !files->contains(manifest->entry_))
    {
        return reject<VerifiedOfficialPlugin>("plugin.package_official_scope_invalid");
    }
    const auto record = parse_signature(rawSignature.mapped());
    if (!record || record->keyId_ != manifest->signerKeyId_ || record->publicKey_ != *officialKey)
    {
        return reject<VerifiedOfficialPlugin>("plugin.package_signer_invalid");
    }
    const auto canonical = canonical_manifest_json(rawManifest.mapped());
    if (!canonical)
    {
        return reject<VerifiedOfficialPlugin>("plugin.package_manifest_invalid");
    }
    const auto message = signing_message(rawManifest.mapped(), *canonical, *files);
    if (crypto_sign_ed25519_verify_detached(record->signature_.data(),
                                            reinterpret_cast<const unsigned char*>(message.data()), message.size(),
                                            officialKey->data()) != 0)
    {
        return reject<VerifiedOfficialPlugin>("plugin.package_signature_invalid");
    }
    const auto digest = sha256(message);
    return VerifiedOfficialPlugin{std::move(*manifest), digest, std::move(*files), std::move(rawManifest.mapped()),
                                  fingerprint(*officialKey)};
}

}  // namespace tone_ferry::core::plugin
