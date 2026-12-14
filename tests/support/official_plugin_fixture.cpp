module;

#include <catch2/catch_test_macros.hpp>
#include <sodium.h>
#include <zip.h>

module ToneFerry.Test.OfficialPluginFixture;

import std;

namespace tone_ferry::test::official_plugin
{

FixtureKey::FixtureKey(unsigned char seedByte)
{
    REQUIRE(sodium_init() >= 0);
    std::array<unsigned char, crypto_sign_SEEDBYTES> seed{};
    seed.fill(seedByte);
    REQUIRE(crypto_sign_seed_keypair(publicKey_.data(), secretKey_.data(), seed.data()) == 0);
}

FixtureKey::~FixtureKey()
{
    sodium_memzero(secretKey_.data(), secretKey_.size());
}

Digest sha256(std::string_view input)
{
    Digest digest{};
    REQUIRE(crypto_hash_sha256(digest.data(), reinterpret_cast<const unsigned char*>(input.data()), input.size()) == 0);
    return digest;
}

namespace
{
void append_length(std::string& message, std::uint64_t length)
{
    for (int shift = 56; shift >= 0; shift -= 8)
    {
        message.push_back(static_cast<char>((length >> shift) & 0xffU));
    }
}

void append_field(std::string& message, std::string_view field)
{
    append_length(message, field.size());
    message.append(field);
}

void append_digest(std::string& message, std::string_view content)
{
    const auto digest = sha256(content);
    message.append(reinterpret_cast<const char*>(digest.data()), digest.size());
}

std::string base64(std::span<const unsigned char> data)
{
    std::string encoded(sodium_base64_ENCODED_LEN(data.size(), sodium_base64_VARIANT_URLSAFE_NO_PADDING), '\0');
    sodium_bin2base64(encoded.data(), encoded.size(), data.data(), data.size(),
                      sodium_base64_VARIANT_URLSAFE_NO_PADDING);
    encoded.pop_back();
    return encoded;
}

} /* namespace */

std::string fixture_signing_message(Files payload, std::string_view raw, std::string_view canonical)
{
    std::ranges::sort(payload);
    std::string message;
    append_field(message, "ToneFerry-Plugin-Signature-V1");
    append_field(message, canonical);
    append_digest(message, raw);
    append_length(message, payload.size());
    for (const auto& [path, contents] : payload)
    {
        append_field(message, path);
        append_digest(message, contents);
    }
    return message;
}

std::string signature_record(const FixtureKey& key, Files payload, std::string_view raw, std::string_view canonical)
{
    const auto                                   message = fixture_signing_message(std::move(payload), raw, canonical);
    std::array<unsigned char, crypto_sign_BYTES> signature{};
    REQUIRE(crypto_sign_detached(signature.data(), nullptr, reinterpret_cast<const unsigned char*>(message.data()),
                                 message.size(), key.secretKey_.data()) == 0);
    Digest fingerprint{};
    REQUIRE(crypto_hash_sha256(fingerprint.data(), key.publicKey_.data(), key.publicKey_.size()) == 0);
    std::array<char, 65> hex{};
    sodium_bin2hex(hex.data(), hex.size(), fingerprint.data(), fingerprint.size());
    return R"({"signatureVersion":1,"algorithm":"Ed25519","hash":"SHA-256","keyId":"toneferry.test","publicKey":")" +
           base64(key.publicKey_) + R"(","publicKeyFingerprint":"sha256:)" + hex.data() + R"(","signature":")" +
           base64(signature) + R"("})";
}

Files sign_files(const FixtureKey& key, Files files, FixtureManifest fixture)
{
    const auto record = signature_record(key, files, fixture.raw_, fixture.canonical_);
    files.emplace_back("manifest.json", fixture.raw_);
    files.emplace_back("signature.json", record);
    return files;
}

Files sign_lyrics_files(const FixtureKey& key, Files files)
{
    constexpr std::string_view kOld{R"(["importLocal","playback"])"};
    constexpr std::string_view kWithLyrics{R"(["importLocal","playback","lyrics"])"};
    auto                       raw{std::string{kManifest}};
    auto                       canonical{std::string{kCanonicalManifest}};
    raw.replace(raw.find(kOld), kOld.size(), kWithLyrics);
    canonical.replace(canonical.find(kOld), kOld.size(), kWithLyrics);
    return sign_files(key, std::move(files), {raw, canonical});
}

Files signed_files(const FixtureKey& key, FixtureManifest fixture)
{
    return sign_files(key,
                      {
                          {"index.js",           "export default {};\n"},
                          {"resources/info.txt", "Local fixture\n"     }
    },
                      fixture);
}

std::vector<std::byte> archive_bytes(const Files& files, zip_int32_t compression,
                                     const std::function<void(zip_t*, zip_uint64_t)>& configureEntry)
{
    std::unique_ptr<zip_source_t, decltype(&zip_source_free)> memory{zip_source_buffer_create(nullptr, 0, 0, nullptr),
                                                                     zip_source_free};
    REQUIRE(memory);
    std::unique_ptr<zip_t, decltype(&zip_discard)> archive{zip_open_from_source(memory.get(), ZIP_CREATE, nullptr),
                                                           zip_discard};
    REQUIRE(archive);
    zip_source_keep(memory.get());
    for (const auto& [path, data] : files)
    {
        auto* source = zip_source_buffer(archive.get(), data.data(), data.size(), 0);
        REQUIRE(source);
        const auto index = zip_file_add(archive.get(), path.c_str(), source, ZIP_FL_ENC_UTF_8);
        if (index < 0)
        {
            zip_source_free(source);
        }
        REQUIRE(index >= 0);
        const auto entry = static_cast<zip_uint64_t>(index);
        REQUIRE(zip_set_file_compression(archive.get(), entry, compression, 0) == 0);
        REQUIRE(zip_file_set_mtime(archive.get(), entry, 315532800, 0) == 0);
        const auto type = path.ends_with('/') ? 0040755U : 0100644U;
        REQUIRE(zip_file_set_external_attributes(archive.get(), entry, 0, ZIP_OPSYS_UNIX, type << 16U) == 0);
        if (configureEntry)
        {
            configureEntry(archive.get(), entry);
        }
    }
    REQUIRE(zip_close(archive.get()) == 0);
    static_cast<void>(archive.release());
    zip_stat_t stat{};
    REQUIRE(zip_source_stat(memory.get(), &stat) == 0);
    REQUIRE(zip_source_open(memory.get()) == 0);
    std::vector<std::byte> bytes(stat.size);
    REQUIRE(zip_source_read(memory.get(), bytes.data(), bytes.size()) == static_cast<zip_int64_t>(bytes.size()));
    REQUIRE(zip_source_close(memory.get()) == 0);
    return bytes;
}

} /* namespace tone_ferry::test::official_plugin */
