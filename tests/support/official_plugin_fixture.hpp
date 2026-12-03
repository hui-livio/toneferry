#pragma once

#include "toneferry/core/plugin/official_plugin_package.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <sodium.h>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <zip.h>

namespace toneferry::test::official_plugin {

namespace plugin = core::plugin;
using File       = std::pair<std::string, std::string>;
using Files      = std::vector<File>;
using Digest     = std::array<unsigned char, 32>;

inline constexpr std::string_view manifest = R"({
  "manifestVersion": 1,
  "id": "toneferry.local-file",
  "version": "1.0.0",
  "displayName": "Local files",
  "mode": "local_only",
  "runtime": {"name":"quickjs-ng","version":"0.18.0"},
  "api": {"host":"1.0","provider":"1.0"},
  "entry":"index.js",
  "capabilities":["importLocal","playback"],
  "permissions":{"localMedia":true},
  "signer":{"keyId":"toneferry.test"}
})";

inline constexpr std::string_view canonicalManifest =
    R"({"api":{"host":"1.0","provider":"1.0"},"capabilities":["importLocal","playback"],)"
    R"("displayName":"Local files","entry":"index.js","id":"toneferry.local-file","manifestVersion":1,)"
    R"("mode":"local_only","permissions":{"localMedia":true},"runtime":{"name":"quickjs-ng","version":"0.18.0"},)"
    R"("signer":{"keyId":"toneferry.test"},"version":"1.0.0"})";

/**
 * @brief Creates a deterministic signing key for tests.
 * zh_CN: 用重复的种子字节派生测试密钥；不得作为生产签名密钥使用。
 */
struct FixtureKey {
    explicit FixtureKey(unsigned char seedByte) {
        REQUIRE(sodium_init() >= 0);
        std::array<unsigned char, crypto_sign_SEEDBYTES> seed{};
        seed.fill(seedByte);
        REQUIRE(crypto_sign_seed_keypair(publicKey.data(), secretKey.data(), seed.data()) == 0);
    }
    ~FixtureKey() { sodium_memzero(secretKey.data(), secretKey.size()); }

    plugin::Ed25519PublicKey                              publicKey{};
    std::array<unsigned char, crypto_sign_SECRETKEYBYTES> secretKey{};
};

inline Digest sha256(std::string_view input) {
    Digest digest{};
    REQUIRE(crypto_hash_sha256(digest.data(), reinterpret_cast<const unsigned char*>(input.data()), input.size()) == 0);
    return digest;
}

inline void appendLength(std::string& message, std::uint64_t length) {
    for (int shift = 56; shift >= 0; shift -= 8) {
        message.push_back(static_cast<char>((length >> shift) & 0xffU));
    }
}

inline void appendField(std::string& message, std::string_view field) {
    appendLength(message, field.size());
    message.append(field);
}

inline void appendDigest(std::string& message, std::string_view content) {
    const auto digest = sha256(content);
    message.append(reinterpret_cast<const char*>(digest.data()), digest.size());
}

inline std::string base64(std::span<const unsigned char> data) {
    std::string encoded(sodium_base64_ENCODED_LEN(data.size(), sodium_base64_VARIANT_URLSAFE_NO_PADDING), '\0');
    sodium_bin2base64(encoded.data(), encoded.size(), data.data(), data.size(),
                      sodium_base64_VARIANT_URLSAFE_NO_PADDING);
    encoded.pop_back();
    return encoded;
}

inline std::string fixtureSigningMessage(Files payload, std::string_view raw, std::string_view canonical) {
    std::ranges::sort(payload);
    std::string message;
    appendField(message, "ToneFerry-Plugin-Signature-V1");
    appendField(message, canonical);
    appendDigest(message, raw);
    appendLength(message, payload.size());
    for (const auto& [path, contents] : payload) {
        appendField(message, path);
        appendDigest(message, contents);
    }
    return message;
}

inline std::string signatureRecord(const FixtureKey& key, Files payload, std::string_view raw = manifest,
                                   std::string_view canonical = canonicalManifest) {
    const auto                                   message = fixtureSigningMessage(std::move(payload), raw, canonical);
    std::array<unsigned char, crypto_sign_BYTES> signature{};
    REQUIRE(crypto_sign_detached(signature.data(), nullptr, reinterpret_cast<const unsigned char*>(message.data()),
                                 message.size(), key.secretKey.data()) == 0);
    Digest fingerprint{};
    REQUIRE(crypto_hash_sha256(fingerprint.data(), key.publicKey.data(), key.publicKey.size()) == 0);
    std::array<char, 65> hex{};
    sodium_bin2hex(hex.data(), hex.size(), fingerprint.data(), fingerprint.size());
    return R"({"signatureVersion":1,"algorithm":"Ed25519","hash":"SHA-256","keyId":"toneferry.test","publicKey":")" +
           base64(key.publicKey) + R"(","publicKeyFingerprint":"sha256:)" + hex.data() + R"(","signature":")" +
           base64(signature) + R"("})";
}

struct FixtureManifest {
    std::string_view raw       = manifest;
    std::string_view canonical = canonicalManifest;
};

/**
 * @brief Adds the Manifest and detached signature record to a test payload.
 * zh_CN: 使用测试密钥为内存中的载荷生成签名记录，并将 Manifest 与签名记录加入文件集合。
 */
inline Files signFiles(const FixtureKey& key, Files files, FixtureManifest fixture = {}) {
    const auto record = signatureRecord(key, files, fixture.raw, fixture.canonical);
    files.emplace_back("manifest.json", fixture.raw);
    files.emplace_back("signature.json", record);
    return files;
}

inline Files signedFiles(const FixtureKey& key, FixtureManifest fixture = {}) {
    return signFiles(key,
                     {
                         {"index.js",           "export default {};\n"},
                         {"resources/info.txt", "Local fixture\n"     }
    },
                     fixture);
}

/**
 * @brief Builds an in-memory ZIP archive for a plugin test.
 * zh_CN: 按指定压缩方式写入文件；可通过回调调整条目，用于构造测试场景。
 */
inline std::vector<std::byte> archiveBytes(const Files& files, zip_int32_t compression = ZIP_CM_STORE,
                                           const std::function<void(zip_t*, zip_uint64_t)>& configureEntry = {}) {
    std::unique_ptr<zip_source_t, decltype(&zip_source_free)> memory{zip_source_buffer_create(nullptr, 0, 0, nullptr),
                                                                     zip_source_free};
    REQUIRE(memory);
    std::unique_ptr<zip_t, decltype(&zip_discard)> archive{zip_open_from_source(memory.get(), ZIP_CREATE, nullptr),
                                                           zip_discard};
    REQUIRE(archive);
    zip_source_keep(memory.get());
    for (const auto& [path, data] : files) {
        auto* source = zip_source_buffer(archive.get(), data.data(), data.size(), 0);
        REQUIRE(source);
        const auto index = zip_file_add(archive.get(), path.c_str(), source, ZIP_FL_ENC_UTF_8);
        if (index < 0) {
            zip_source_free(source);
        }
        REQUIRE(index >= 0);
        const auto entry = static_cast<zip_uint64_t>(index);
        REQUIRE(zip_set_file_compression(archive.get(), entry, compression, 0) == 0);
        REQUIRE(zip_file_set_mtime(archive.get(), entry, 315532800, 0) == 0);
        const auto type = path.ends_with('/') ? 0040755U : 0100644U;
        REQUIRE(zip_file_set_external_attributes(archive.get(), entry, 0, ZIP_OPSYS_UNIX, type << 16U) == 0);
        if (configureEntry) {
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

}  // namespace toneferry::test::official_plugin
