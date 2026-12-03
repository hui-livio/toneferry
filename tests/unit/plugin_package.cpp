#include "toneferry/core/plugin/official_plugin_package.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <concepts>
#include <cstdint>
#include <functional>
#include <memory>
#include <sodium.h>
#include <span>
#include <string>
#include <utility>
#include <vector>
#include <zip.h>

namespace {

using namespace toneferry::core;
using File   = std::pair<std::string, std::string>;
using Files  = std::vector<File>;
using Digest = std::array<unsigned char, 32>;

constexpr std::string_view manifest = R"({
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

constexpr std::string_view canonicalManifest =
    R"({"api":{"host":"1.0","provider":"1.0"},"capabilities":["importLocal","playback"],)"
    R"("displayName":"Local files","entry":"index.js","id":"toneferry.local-file","manifestVersion":1,)"
    R"("mode":"local_only","permissions":{"localMedia":true},"runtime":{"name":"quickjs-ng","version":"0.18.0"},)"
    R"("signer":{"keyId":"toneferry.test"},"version":"1.0.0"})";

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

Digest sha256(std::string_view input) {
    Digest digest{};
    REQUIRE(crypto_hash_sha256(digest.data(), reinterpret_cast<const unsigned char*>(input.data()), input.size()) == 0);
    return digest;
}

void appendLength(std::string& message, std::uint64_t length) {
    for (int shift = 56; shift >= 0; shift -= 8) {
        message.push_back(static_cast<char>((length >> shift) & 0xffU));
    }
}

void appendField(std::string& message, std::string_view field) {
    appendLength(message, field.size());
    message.append(field);
}

void appendDigest(std::string& message, std::string_view content) {
    const auto digest = sha256(content);
    message.append(reinterpret_cast<const char*>(digest.data()), digest.size());
}

std::string base64(std::span<const unsigned char> data) {
    std::string encoded(sodium_base64_ENCODED_LEN(data.size(), sodium_base64_VARIANT_URLSAFE_NO_PADDING), '\0');
    sodium_bin2base64(encoded.data(), encoded.size(), data.data(), data.size(),
                      sodium_base64_VARIANT_URLSAFE_NO_PADDING);
    encoded.pop_back();
    return encoded;
}

std::string fixtureSigningMessage(Files payload, std::string_view raw, std::string_view canonical) {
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

std::string signatureRecord(const FixtureKey& key, Files payload, std::string_view raw = manifest,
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

Files signedFiles(const FixtureKey& key) {
    Files files{
        {"index.js",           "export default {};\n"},
        {"resources/info.txt", "Local fixture\n"     }
    };
    const auto record = signatureRecord(key, files);
    files.emplace_back("manifest.json", manifest);
    files.emplace_back("signature.json", record);
    return files;
}

std::vector<std::byte> archiveBytes(const Files& files, zip_int32_t compression = ZIP_CM_STORE,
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

TEST_CASE("official package gate returns the exact signed payload", "[plugin][package]") {
    const FixtureKey key{1};
    auto             files    = signedFiles(key);
    auto             original = archiveBytes(files);
    const auto       result   = plugin::verifyOfficialLocalPlugin(original, key.publicKey);
    REQUIRE(result);
    original.clear();
    original.shrink_to_fit();
    const Files payload{files.begin(), files.begin() + 2};
    CHECK(result->packageDigest() == sha256(fixtureSigningMessage(payload, manifest, canonicalManifest)));
    CHECK(result->manifest().id == "toneferry.local-file");
    const auto entry    = result->file("index.js");
    const auto resource = result->file("resources/info.txt");
    REQUIRE(entry);
    REQUIRE(resource);
    CHECK(*entry == "export default {};\n");
    CHECK(*resource == "Local fixture\n");
    CHECK_FALSE(result->file("signature.json"));
    CHECK_FALSE(result->file("missing.js"));
    files.emplace_back("resources/", "");
    std::ranges::reverse(files);
    const auto reordered = plugin::verifyOfficialLocalPlugin(archiveBytes(files, ZIP_CM_DEFLATE), key.publicKey);
    REQUIRE(reordered);
    CHECK(reordered->packageDigest() == result->packageDigest());
}

TEST_CASE("verified file retains its bytes after the package is destroyed", "[plugin][package]") {
    const FixtureKey key{1};
    const auto       file = [&] {
        const auto verified = plugin::verifyOfficialLocalPlugin(archiveBytes(signedFiles(key)), key.publicKey);
        REQUIRE(verified);
        return verified->file("index.js");
    }();
    static_assert(std::same_as<decltype(file), const std::shared_ptr<const std::string>>);
    REQUIRE(file);
    CHECK(*file == "export default {};\n");
}

TEST_CASE("official package gate rejects unsupported compression before reading entries", "[plugin][package]") {
    const FixtureKey     key{1};
    auto                 bytes = archiveBytes(signedFiles(key));
    constexpr std::array localHeader{std::byte{'P'}, std::byte{'K'}, std::byte{3}, std::byte{4}};
    constexpr std::array centralHeader{std::byte{'P'}, std::byte{'K'}, std::byte{1}, std::byte{2}};
    const auto           local   = std::ranges::search(bytes, localHeader);
    const auto           central = std::ranges::search(bytes, centralHeader);
    REQUIRE_FALSE(local.empty());
    REQUIRE_FALSE(central.empty());
    REQUIRE(bytes.end() - local.begin() >= 30);
    REQUIRE(bytes.end() - central.begin() >= 46);
    // Mark a small stored entry as LZMA without requiring the libzip build to support that codec.
    local.begin()[8]    = std::byte{ZIP_CM_LZMA};
    central.begin()[10] = std::byte{ZIP_CM_LZMA};
    const auto rejected = plugin::verifyOfficialLocalPlugin(bytes, key.publicKey);
    REQUIRE_FALSE(rejected);
    CHECK(rejected.error().messageKey == "plugin.package_entry_invalid");
}

TEST_CASE("official package gate requires a host-owned publisher key", "[plugin][package]") {
    const FixtureKey official{1};
    const FixtureKey other{2};
    const auto       package = archiveBytes(signedFiles(official));
    CHECK_FALSE(plugin::verifyOfficialLocalPlugin(package, std::nullopt));
    CHECK_FALSE(plugin::verifyOfficialLocalPlugin(package, other.publicKey));
    CHECK_FALSE(plugin::verifyOfficialLocalPlugin(archiveBytes(signedFiles(other)), official.publicKey));
}

TEST_CASE("official package gate rejects content changes and missing signature", "[plugin][package]") {
    const FixtureKey key{1};
    auto             files = signedFiles(key);
    SECTION("changed entry") { files[0].second += "\n"; }
    SECTION("changed resource") { files[1].second += "\n"; }
    SECTION("changed raw manifest") { files[2].second += "\n"; }
    SECTION("missing signature") { files.pop_back(); }
    SECTION("extra file") { files.emplace_back("extra.txt", "additional content"); }
    SECTION("missing resource") { files.erase(files.begin() + 1); }
    CHECK_FALSE(plugin::verifyOfficialLocalPlugin(archiveBytes(files), key.publicKey));
}

TEST_CASE("official package gate rejects invalid signature records", "[plugin][package]") {
    const FixtureKey key{1};
    auto             files     = signedFiles(key);
    auto&            signature = files.back().second;
    SECTION("invalid record") { signature = "{}"; }
    SECTION("unsupported version") { signature.replace(signature.find(":1"), 2, ":2"); }
    SECTION("invalid fingerprint") { signature.replace(signature.find("sha256:"), 7, "SHA256:"); }
    SECTION("unsupported algorithm") { signature.replace(signature.find("Ed25519"), 7, "unknown"); }
    SECTION("duplicate field") { signature.insert(1, R"("keyId":"toneferry.test",)"); }
    SECTION("unexpected field") { signature.insert(1, R"("extra":true,)"); }
    SECTION("key ID mismatch") {
        signature.replace(signature.find("toneferry.test"), std::string_view{"toneferry.test"}.size(), "other.signer");
    }
    SECTION("padded key encoding") {
        const auto keyStart = signature.find(R"("publicKey":")") + std::string_view{R"("publicKey":")"}.size();
        signature.insert(signature.find('"', keyStart), "=");
    }
    CHECK_FALSE(plugin::verifyOfficialLocalPlugin(archiveBytes(files), key.publicKey));
}
TEST_CASE("official package gate requires the official local scope and signed entry", "[plugin][package]") {
    const FixtureKey key{1};
    Files            payload{
        {"index.js", "export default {};\n"}
    };
    std::string raw{manifest};
    std::string canonical{canonicalManifest};
    SECTION("different plugin ID") {
        raw.replace(raw.find("toneferry.local-file"), std::string_view{"toneferry.local-file"}.size(),
                    "example.local-file");
        canonical.replace(canonical.find("toneferry.local-file"), std::string_view{"toneferry.local-file"}.size(),
                          "example.local-file");
    }
    SECTION("missing entry") { payload[0].first = "alternative.js"; }
    SECTION("account permission outside the local preview") {
        raw.replace(raw.find(R"("localMedia":true)"), std::string_view{R"("localMedia":true)"}.size(),
                    R"("account":{"profile":true,"refresh":false,"signing":false},"localMedia":true)");
        canonical.replace(canonical.find(R"("localMedia":true)"), std::string_view{R"("localMedia":true)"}.size(),
                          R"("account":{"profile":true,"refresh":false,"signing":false},"localMedia":true)");
    }
    const auto record = signatureRecord(key, payload, raw, canonical);
    payload.emplace_back("manifest.json", raw);
    payload.emplace_back("signature.json", record);
    const auto result = plugin::verifyOfficialLocalPlugin(archiveBytes(payload), key.publicKey);
    REQUIRE_FALSE(result);
    CHECK(result.error().messageKey == "plugin.package_official_scope_invalid");
}

TEST_CASE("official package gate treats a nested ZIP64 as ordinary signed content", "[plugin][package]") {
    const FixtureKey key{1};
    // An independent ZIP64 fixture containing only readme.txt, produced with Python zipfile.
    constexpr std::string_view encoded =
        "UEsDBC0AAAAAAAAAIQAK+6pA//////////8KABQAcmVhZG1lLnR4dAEAEAAQAAAAAAAAABAAAAAAAAAATmVzdGV"
        "kIHJlc291cmNlClBLAQItAy0AAAAAAAAAIQAK+6pA//////////8KABQAAAAAAAAAAACAAQAAAAByZWFkbWUudH"
        "h0AQAQABAAAAAAAAAAEAAAAAAAAABQSwYGLAAAAAAAAAAtAC0AAAAAAAAAAAABAAAAAAAAAAEAAAAAAAAATAAAA"
        "AAAAABMAAAAAAAAAFBLBgcAAAAAmAAAAAAAAAABAAAAUEsFBgAAAAABAAEATAAAAEwAAAAAAA==";
    std::array<unsigned char, 250> decoded{};
    std::size_t                    size{};
    REQUIRE(sodium_base642bin(decoded.data(), decoded.size(), encoded.data(), encoded.size(), nullptr, &size, nullptr,
                              sodium_base64_VARIANT_ORIGINAL) == 0);
    REQUIRE(size == decoded.size());
    const std::string resource{reinterpret_cast<const char*>(decoded.data()), size};
    CHECK_FALSE(plugin::verifyOfficialLocalPlugin(std::as_bytes(std::span{resource}), key.publicKey));

    Files files{
        {"index.js",             "export default {};\n"},
        {"resources/nested.zip", resource              }
    };
    const auto record = signatureRecord(key, files);
    files.emplace_back("manifest.json", manifest);
    files.emplace_back("signature.json", record);
    const auto verified = plugin::verifyOfficialLocalPlugin(archiveBytes(files), key.publicKey);
    REQUIRE(verified);
    const auto file = verified->file("resources/nested.zip");
    REQUIRE(file);
    CHECK(*file == resource);
}

TEST_CASE("official package gate ignores a nested ZIP footer outside the footer search window", "[plugin][package]") {
    const FixtureKey key{1};
    Files            nestedFiles;
    for (int index = 0; index < 257; ++index) {
        nestedFiles.emplace_back("notes/" + std::to_string(index) + ".txt", "Sample resource\n");
    }
    const auto        nestedBytes = archiveBytes(nestedFiles);
    const std::string resource{reinterpret_cast<const char*>(nestedBytes.data()), nestedBytes.size()};
    Files             files{
        {"index.js",            "export default {};\n"},
        {"resources/notes.zip", resource              }
    };
    const auto record = signatureRecord(key, files);
    files.emplace_back("manifest.json", manifest);
    files.emplace_back("signature.json", record);

    // On a full tail buffer, legacy libzip scans the final 65536 + 22 bytes for footers.
    constexpr std::size_t footerSize           = 22;
    constexpr std::size_t scanSize             = 65536 + footerSize;
    const auto            withFooterAtDistance = [&](std::size_t distance) {
        auto       bytes  = archiveBytes(files);
        const auto nested = std::ranges::search(bytes, nestedBytes);
        REQUIRE_FALSE(nested.empty());
        const auto trailingSize = static_cast<std::size_t>(bytes.end() - nested.end()) + footerSize;
        REQUIRE(distance > trailingSize);
        const auto commentSize = distance - trailingSize;
        REQUIRE(commentSize <= 65535);
        const auto footerOffset  = bytes.size() - footerSize;
        bytes[footerOffset + 20] = static_cast<std::byte>(commentSize & 0xffU);
        bytes[footerOffset + 21] = static_cast<std::byte>(commentSize >> 8U);
        bytes.resize(bytes.size() + commentSize, std::byte{'a'});
        return bytes;
    };

    SECTION("just outside the search window") {
        const auto verified = plugin::verifyOfficialLocalPlugin(withFooterAtDistance(scanSize + 1), key.publicKey);
        REQUIRE(verified);
        const auto file = verified->file("resources/notes.zip");
        REQUIRE(file);
        CHECK(*file == resource);
    }
    SECTION("at the start of the search window") {
        const auto rejected = plugin::verifyOfficialLocalPlugin(withFooterAtDistance(scanSize), key.publicKey);
        REQUIRE_FALSE(rejected);
        CHECK(rejected.error().messageKey == "plugin.package_entry_count_invalid");
    }
}

TEST_CASE("official package gate limits ZIP header metadata", "[plugin][package]") {
    const FixtureKey key{1};
    zip_flags_t      location   = ZIP_FL_LOCAL;
    std::size_t      fieldBytes = 1;
    std::size_t      count      = 1;
    SECTION("local extra field count") { count = 33; }
    SECTION("central extra field count") {
        count    = 33;
        location = ZIP_FL_CENTRAL;
    }
    SECTION("local extra field bytes") { fieldBytes = 4096; }
    SECTION("central extra field bytes") {
        fieldBytes = 4096;
        location   = ZIP_FL_CENTRAL;
    }
    const auto bytes    = archiveBytes(signedFiles(key), ZIP_CM_STORE, [&](zip_t* archive, zip_uint64_t entry) {
        if (entry != 0) {
            return;
        }
        const std::vector<unsigned char> data(fieldBytes, 1);
        for (std::size_t index = 0; index < count; ++index) {
            const auto fieldId = static_cast<zip_uint16_t>(0xca00U + index);
            REQUIRE(zip_file_extra_field_set(archive, entry, fieldId, ZIP_EXTRA_FIELD_NEW, data.data(),
                                             static_cast<zip_uint16_t>(data.size()), location) == 0);
        }
    });
    const auto rejected = plugin::verifyOfficialLocalPlugin(bytes, key.publicKey);
    REQUIRE_FALSE(rejected);
    CHECK(rejected.error().messageKey == "plugin.package_zip_metadata_limit");
}

TEST_CASE("official package gate limits JSON metadata before parsing", "[plugin][package]") {
    const FixtureKey      key{1};
    constexpr std::size_t manifestLimit  = 64 * 1024;
    constexpr std::size_t signatureLimit = 4 * 1024;
    auto                  files          = signedFiles(key);
    // JSON whitespace keeps the documents well formed and isolates the size policy.
    SECTION("manifest") { files[2].second.resize(manifestLimit + 1, ' '); }
    SECTION("signature") { files[3].second.resize(signatureLimit + 1, ' '); }
    const auto rejected = plugin::verifyOfficialLocalPlugin(archiveBytes(files), key.publicKey);
    REQUIRE_FALSE(rejected);
    CHECK(rejected.error().messageKey == "plugin.package_json_metadata_limit");
}

TEST_CASE("official package gate preserves UTF-8 resource paths", "[plugin][package]") {
    const FixtureKey key{1};
    Files            files{
        {"index.js",           "export default {};\n"},
        {"resources/封面.txt", "fixture"             }
    };
    const auto record = signatureRecord(key, files);
    files.emplace_back("manifest.json", manifest);
    files.emplace_back("signature.json", record);
    const auto verified = plugin::verifyOfficialLocalPlugin(archiveBytes(files), key.publicKey);
    REQUIRE(verified);
    const auto resource = verified->file("resources/封面.txt");
    REQUIRE(resource);
    CHECK(*resource == "fixture");
}

TEST_CASE("official package gate checks raw entry paths before opening the ZIP", "[plugin][package]") {
    const FixtureKey key{1};
    auto             files = signedFiles(key);
    files.emplace_back("resources/note.txt", "fixture");
    auto                   bytes = archiveBytes(files);
    const std::string_view name  = "resources/note.txt";
    const auto matchesName = [&](std::byte byte, char character) { return byte == static_cast<std::byte>(character); };
    auto       local       = std::ranges::search(bytes, name, matchesName);
    REQUIRE_FALSE(local.empty());
    SECTION("invalid path byte") { local.begin()[name.find('/')] = std::byte{}; }
    SECTION("inconsistent header names") { *local.begin() = std::byte{'R'}; }
    const auto rejected = plugin::verifyOfficialLocalPlugin(bytes, key.publicKey);
    REQUIRE_FALSE(rejected);
    CHECK(rejected.error().messageKey == "plugin.package_path_invalid");
}

TEST_CASE("official package gate accepts an ordinary comment but rejects competing footers", "[plugin][package]") {
    const FixtureKey      key{1};
    auto                  bytes      = archiveBytes(signedFiles(key));
    constexpr std::size_t footerSize = 22;
    REQUIRE(bytes.size() >= footerSize);
    const auto             footerOffset = bytes.size() - footerSize;
    std::vector<std::byte> footer{bytes.end() - footerSize, bytes.end()};
    bytes[footerOffset + 20] = std::byte{footerSize};

    SECTION("ordinary comment") {
        bytes.resize(bytes.size() + footerSize, std::byte{'a'});
        CHECK(plugin::verifyOfficialLocalPlugin(bytes, key.publicKey));
    }
    SECTION("comment with a second footer pointing to the same directory") {
        bytes.insert(bytes.end(), footer.begin(), footer.end());
        const auto rejected = plugin::verifyOfficialLocalPlugin(bytes, key.publicKey);
        REQUIRE_FALSE(rejected);
        CHECK(rejected.error().messageKey == "plugin.package_open_failed");
    }
    SECTION("a non-final footer still counts against the entry limit") {
        constexpr std::byte lowByte{1};  // 257 entries, one above the limit.
        constexpr std::byte highByte{1};
        footer[8] = footer[10] = lowByte;
        footer[9] = footer[11]   = highByte;
        bytes[footerOffset + 20] = std::byte{footerSize + 1};
        bytes.insert(bytes.end(), footer.begin(), footer.end());
        bytes.push_back(std::byte{'a'});
        const auto rejected = plugin::verifyOfficialLocalPlugin(bytes, key.publicKey);
        REQUIRE_FALSE(rejected);
        CHECK(rejected.error().messageKey == "plugin.package_entry_count_invalid");
    }
}

TEST_CASE("official package gate enforces container limits", "[plugin][package]") {
    const FixtureKey key{1};
    SECTION("empty container") { CHECK_FALSE(plugin::verifyOfficialLocalPlugin({}, key.publicKey)); }
    SECTION("too many entries") {
        auto files = signedFiles(key);
        for (int index = 0; index < 256; ++index) {
            files.emplace_back("resources/fixture" + std::to_string(index) + ".txt", "fixture");
        }
        const auto result = plugin::verifyOfficialLocalPlugin(archiveBytes(files), key.publicKey);
        REQUIRE_FALSE(result);
        CHECK(result.error().messageKey == "plugin.package_entry_count_invalid");
    }
    SECTION("directory contains more entries than declared") {
        auto                 bytes = archiveBytes(signedFiles(key));
        constexpr std::array endSignature{std::byte{'P'}, std::byte{'K'}, std::byte{5}, std::byte{6}};
        const auto           end = std::ranges::find_end(bytes, endSignature);
        REQUIRE_FALSE(end.empty());
        REQUIRE(bytes.end() - end.begin() >= 22);
        // The ZIP fixture has four records. Its footer now claims only three.
        end.begin()[8]    = std::byte{3};
        end.begin()[10]   = std::byte{3};
        const auto result = plugin::verifyOfficialLocalPlugin(bytes, key.publicKey);
        REQUIRE_FALSE(result);
        CHECK(result.error().messageKey == "plugin.package_entry_count_invalid");
    }
    SECTION("oversized file") {
        auto files = signedFiles(key);
        files.emplace_back("resources/large.txt", std::string(16 * 1024 * 1024 + 1, 'a'));
        const auto result = plugin::verifyOfficialLocalPlugin(archiveBytes(files), key.publicKey);
        REQUIRE_FALSE(result);
        CHECK(result.error().messageKey == "plugin.package_entry_invalid");
    }
}
}  // namespace
