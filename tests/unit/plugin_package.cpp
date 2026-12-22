#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <sodium.h>
#include <zip.h>

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;
import ToneFerry.Test.OfficialPluginFixture;

namespace
{

using namespace tone_ferry::core;
using namespace tone_ferry::test::official_plugin;

TEST_CASE("official package gate returns the exact signed payload", "[plugin][package]")
{
    const FixtureKey key{1};
    auto             files    = signed_files(key);
    auto             original = archive_bytes(files);
    const auto       result   = plugin::verify_official_local_plugin(original, key.publicKey_);
    REQUIRE(result);
    original.clear();
    original.shrink_to_fit();
    const Files payload{files.begin(), files.begin() + 2};
    CHECK(result->package_digest() == sha256(fixture_signing_message(payload, kManifest, kCanonicalManifest)));
    CHECK(result->manifest().id_ == "toneferry.local-file");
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
    const auto reordered = plugin::verify_official_local_plugin(archive_bytes(files, ZIP_CM_DEFLATE), key.publicKey_);
    REQUIRE(reordered);
    CHECK(reordered->package_digest() == result->package_digest());
}

TEST_CASE("verified file retains its bytes after the package is destroyed", "[plugin][package]")
{
    const FixtureKey key{1};
    const auto       file = [&] {
        const auto verified = plugin::verify_official_local_plugin(archive_bytes(signed_files(key)), key.publicKey_);
        REQUIRE(verified);
        return verified->file("index.js");
    }();
    static_assert(std::same_as<decltype(file), const std::shared_ptr<const std::string>>);
    REQUIRE(file);
    CHECK(*file == "export default {};\n");
}

TEST_CASE("official package gate rejects unsupported compression before reading entries", "[plugin][package]")
{
    const FixtureKey     key{1};
    auto                 bytes = archive_bytes(signed_files(key));
    constexpr std::array kLocalHeader{std::byte{'P'}, std::byte{'K'}, std::byte{3}, std::byte{4}};
    constexpr std::array kCentralHeader{std::byte{'P'}, std::byte{'K'}, std::byte{1}, std::byte{2}};
    const auto           local   = std::ranges::search(bytes, kLocalHeader);
    const auto           central = std::ranges::search(bytes, kCentralHeader);
    REQUIRE_FALSE(local.empty());
    REQUIRE_FALSE(central.empty());
    REQUIRE(bytes.end() - local.begin() >= 30);
    REQUIRE(bytes.end() - central.begin() >= 46);
    // Mark a small stored entry as LZMA without requiring the libzip build to support that codec.
    local.begin()[8]    = std::byte{ZIP_CM_LZMA};
    central.begin()[10] = std::byte{ZIP_CM_LZMA};
    const auto rejected = plugin::verify_official_local_plugin(bytes, key.publicKey_);
    REQUIRE_FALSE(rejected);
    CHECK(rejected.error().messageKey_ == "plugin.package_entry_invalid");
}

TEST_CASE("official package gate requires a host-owned publisher key", "[plugin][package]")
{
    const FixtureKey official{1};
    const FixtureKey other{2};
    const auto       package = archive_bytes(signed_files(official));
    CHECK_FALSE(plugin::verify_official_local_plugin(package, std::nullopt));
    CHECK_FALSE(plugin::verify_official_local_plugin(package, other.publicKey_));
    CHECK_FALSE(plugin::verify_official_local_plugin(archive_bytes(signed_files(other)), official.publicKey_));
}

TEST_CASE("official package gate rejects content changes and missing signature", "[plugin][package]")
{
    const FixtureKey key{1};
    auto             files = signed_files(key);
    SECTION("changed entry")
    {
        files[0].second += "\n";
    }
    SECTION("changed resource")
    {
        files[1].second += "\n";
    }
    SECTION("changed raw manifest")
    {
        files[2].second += "\n";
    }
    SECTION("missing signature")
    {
        files.pop_back();
    }
    SECTION("extra file")
    {
        files.emplace_back("extra.txt", "additional content");
    }
    SECTION("missing resource")
    {
        files.erase(files.begin() + 1);
    }
    CHECK_FALSE(plugin::verify_official_local_plugin(archive_bytes(files), key.publicKey_));
}

TEST_CASE("official package gate rejects invalid signature records", "[plugin][package]")
{
    const FixtureKey key{1};
    auto             files     = signed_files(key);
    auto&            signature = files.back().second;
    SECTION("invalid record")
    {
        signature = "{}";
    }
    SECTION("unsupported version")
    {
        signature.replace(signature.find(":1"), 2, ":2");
    }
    SECTION("invalid fingerprint")
    {
        signature.replace(signature.find("sha256:"), 7, "SHA256:");
    }
    SECTION("unsupported algorithm")
    {
        signature.replace(signature.find("Ed25519"), 7, "unknown");
    }
    SECTION("duplicate field")
    {
        signature.insert(1, R"("keyId":"toneferry.test",)");
    }
    SECTION("unexpected field")
    {
        signature.insert(1, R"("extra":true,)");
    }
    SECTION("key ID mismatch")
    {
        signature.replace(signature.find("toneferry.test"), std::string_view{"toneferry.test"}.size(), "other.signer");
    }
    SECTION("padded key encoding")
    {
        const auto keyStart = signature.find(R"("publicKey":")") + std::string_view{R"("publicKey":")"}.size();
        signature.insert(signature.find('"', keyStart), "=");
    }
    CHECK_FALSE(plugin::verify_official_local_plugin(archive_bytes(files), key.publicKey_));
}

TEST_CASE("official package gate requires the official local scope and signed entry", "[plugin][package]")
{
    const FixtureKey key{1};
    Files            payload{
        {"index.js", "export default {};\n"}
    };
    std::string raw{kManifest};
    std::string canonical{kCanonicalManifest};
    SECTION("different plugin ID")
    {
        raw.replace(raw.find("toneferry.local-file"), std::string_view{"toneferry.local-file"}.size(),
                    "example.local-file");
        canonical.replace(canonical.find("toneferry.local-file"), std::string_view{"toneferry.local-file"}.size(),
                          "example.local-file");
    }
    SECTION("missing entry")
    {
        payload[0].first = "alternative.js";
    }
    SECTION("account permission outside the local preview")
    {
        raw.replace(raw.find(R"("localMedia":true)"), std::string_view{R"("localMedia":true)"}.size(),
                    R"("account":{"profile":true,"refresh":false,"signing":false},"localMedia":true)");
        canonical.replace(canonical.find(R"("localMedia":true)"), std::string_view{R"("localMedia":true)"}.size(),
                          R"("account":{"profile":true,"refresh":false,"signing":false},"localMedia":true)");
    }
    const auto record = signature_record(key, payload, raw, canonical);
    payload.emplace_back("manifest.json", raw);
    payload.emplace_back("signature.json", record);
    const auto result = plugin::verify_official_local_plugin(archive_bytes(payload), key.publicKey_);
    REQUIRE_FALSE(result);
    CHECK(result.error().messageKey_ == "plugin.package_official_scope_invalid");
}

TEST_CASE("official local packages require playback and only dispatchable capabilities", "[plugin][package][a1]")
{
    const FixtureKey           key{1};
    const auto                 replacement{GENERATE("", R"(,"playback","search")", R"(,"playback","trackDetail")")};
    std::string                raw{kManifest};
    std::string                canonical{kCanonicalManifest};
    constexpr std::string_view kPlayback{R"(,"playback")"};
    for (auto* document : {&raw, &canonical})
    {
        document->replace(document->find(kPlayback), kPlayback.size(), replacement);
    }
    REQUIRE(plugin::parse_manifest_json(raw));
    const auto result{plugin::verify_official_local_plugin(
        archive_bytes(signed_files(key, {.raw_ = raw, .canonical_ = canonical})), key.publicKey_)};
    REQUIRE_FALSE(result);
    CHECK(result.error().messageKey_ == "plugin.package_official_capabilities_invalid");
}

TEST_CASE("official load plan exposes only verified bytes and supported Host API grants", "[plugin][package][load]")
{
    const FixtureKey key{1};
    std::string      raw{kManifest};
    std::string      canonical{kCanonicalManifest};
    bool             storageRequested = false;
    SECTION("no storage permission")
    {
    }
    SECTION("storage uses the signed quota")
    {
        constexpr std::string_view kPermission = R"("localMedia":true,)"
                                                 R"("storage":{"maxKeys":3,"quotaBytes":2048})";
        constexpr std::string_view kOriginal   = R"("localMedia":true)";
        raw.replace(raw.find(kOriginal), kOriginal.size(), kPermission);
        canonical.replace(canonical.find(kOriginal), kOriginal.size(), kPermission);
        storageRequested = true;
    }
    const auto verified = plugin::verify_official_local_plugin(
        archive_bytes(signed_files(key, {.raw_ = raw, .canonical_ = canonical})), key.publicKey_);
    REQUIRE(verified);
    const auto plan = plugin::prepare_official_local_plugin(*verified, "0.18.0");
    REQUIRE(plan);
    CHECK(plan->manifest().entry_ == "index.js");
    CHECK(plan->entry_bytes() == verified->file("index.js"));
    CHECK(plan->file("resources/info.txt") == verified->file("resources/info.txt"));
    CHECK_FALSE(plan->file("manifest.json"));
    CHECK_FALSE(plan->file("signature.json"));
    const auto grants = plan->host_grants();
    CHECK(grants.localMedia_);
    CHECK(grants.logger_);
    REQUIRE(grants.storage_.has_value() == storageRequested);
    if (grants.storage_)
    {
        CHECK(grants.storage_->quotaBytes_ == 2048);
        CHECK(grants.storage_->maxKeys_ == 3);
    }
}

TEST_CASE("official load plan rejects a signed but incompatible package or runtime", "[plugin][package][load]")
{
    const FixtureKey key{1};
    std::string      raw{kManifest};
    std::string      canonical{kCanonicalManifest};
    const auto       replaceVersion = [&](std::string_view original, std::string_view replacement) {
        REQUIRE(raw.find(original) != std::string::npos);
        REQUIRE(canonical.find(original) != std::string::npos);
        raw.replace(raw.find(original), original.size(), replacement);
        canonical.replace(canonical.find(original), original.size(), replacement);
    };
    std::string_view linkedVersion{"0.18.0"};
    std::string_view messageKey;
    SECTION("a newer linked runtime is not automatically supported even when the package matches it")
    {
        linkedVersion = "0.18.1";
        replaceVersion("0.18.0", linkedVersion);
        messageKey = "plugin.load_linked_runtime_unsupported";
    }
    SECTION("the linked runtime version is missing")
    {
        linkedVersion = "";
        messageKey    = "plugin.load_linked_runtime_unsupported";
    }
    SECTION("a prerelease is not the packaged runtime release")
    {
        replaceVersion("0.18.0", "0.18.0-rc.1");
        messageKey = "plugin.load_package_runtime_incompatible";
    }
    SECTION("a newer Host API minor version is not automatically supported")
    {
        replaceVersion(R"("host":"1.0")", R"("host":"1.1")");
        messageKey = "plugin.load_host_api_incompatible";
    }
    SECTION("the Provider API has an independent version check")
    {
        replaceVersion(R"("provider":"1.0")", R"("provider":"2.0")");
        messageKey = "plugin.load_provider_api_incompatible";
    }
    const auto verified = plugin::verify_official_local_plugin(
        archive_bytes(signed_files(key, {.raw_ = raw, .canonical_ = canonical})), key.publicKey_);
    REQUIRE(verified);
    const auto plan = plugin::prepare_official_local_plugin(*verified, linkedVersion);
    REQUIRE_FALSE(plan);
    CHECK(plan.error().code_ == domain::ErrorCode::Unsupported);
    CHECK(plan.error().messageKey_ == messageKey);
}

TEST_CASE("official package gate treats a nested ZIP64 as ordinary signed content", "[plugin][package]")
{
    const FixtureKey key{1};
    // An independent ZIP64 fixture containing only readme.txt, produced with Python zipfile.
    constexpr std::string_view kEncoded =
        "UEsDBC0AAAAAAAAAIQAK+6pA//////////8KABQAcmVhZG1lLnR4dAEAEAAQAAAAAAAAABAAAAAAAAAATmVzdGV"
        "kIHJlc291cmNlClBLAQItAy0AAAAAAAAAIQAK+6pA//////////8KABQAAAAAAAAAAACAAQAAAAByZWFkbWUudH"
        "h0AQAQABAAAAAAAAAAEAAAAAAAAABQSwYGLAAAAAAAAAAtAC0AAAAAAAAAAAABAAAAAAAAAAEAAAAAAAAATAAAA"
        "AAAAABMAAAAAAAAAFBLBgcAAAAAmAAAAAAAAAABAAAAUEsFBgAAAAABAAEATAAAAEwAAAAAAA==";
    std::array<unsigned char, 250> decoded{};
    std::size_t                    size{};
    REQUIRE(sodium_base642bin(decoded.data(), decoded.size(), kEncoded.data(), kEncoded.size(), nullptr, &size, nullptr,
                              sodium_base64_VARIANT_ORIGINAL) == 0);
    REQUIRE(size == decoded.size());
    const std::string resource{reinterpret_cast<const char*>(decoded.data()), size};
    CHECK_FALSE(plugin::verify_official_local_plugin(std::as_bytes(std::span{resource}), key.publicKey_));

    Files files{
        {"index.js",             "export default {};\n"},
        {"resources/nested.zip", resource              }
    };
    const auto record = signature_record(key, files);
    files.emplace_back("manifest.json", kManifest);
    files.emplace_back("signature.json", record);
    const auto verified = plugin::verify_official_local_plugin(archive_bytes(files), key.publicKey_);
    REQUIRE(verified);
    const auto file = verified->file("resources/nested.zip");
    REQUIRE(file);
    CHECK(*file == resource);
}

TEST_CASE("official package gate ignores a nested ZIP footer outside the footer search window", "[plugin][package]")
{
    const FixtureKey key{1};
    Files            nestedFiles;
    for (int index = 0; index < 257; ++index)
    {
        nestedFiles.emplace_back("notes/" + std::to_string(index) + ".txt", "Sample resource\n");
    }
    const auto        nestedBytes = archive_bytes(nestedFiles);
    const std::string resource{reinterpret_cast<const char*>(nestedBytes.data()), nestedBytes.size()};
    Files             files{
        {"index.js",            "export default {};\n"},
        {"resources/notes.zip", resource              }
    };
    const auto record = signature_record(key, files);
    files.emplace_back("manifest.json", kManifest);
    files.emplace_back("signature.json", record);

    // On a full tail buffer, legacy libzip scans the final 65536 + 22 bytes for footers.
    constexpr std::size_t kFooterSize          = 22;
    constexpr std::size_t kScanSize            = 65536 + kFooterSize;
    const auto            withFooterAtDistance = [&](std::size_t distance) {
        auto       bytes  = archive_bytes(files);
        const auto nested = std::ranges::search(bytes, nestedBytes);
        REQUIRE_FALSE(nested.empty());
        const auto trailingSize = static_cast<std::size_t>(bytes.end() - nested.end()) + kFooterSize;
        REQUIRE(distance > trailingSize);
        const auto commentSize = distance - trailingSize;
        REQUIRE(commentSize <= 65535);
        const auto footerOffset  = bytes.size() - kFooterSize;
        bytes[footerOffset + 20] = static_cast<std::byte>(commentSize & 0xffU);
        bytes[footerOffset + 21] = static_cast<std::byte>(commentSize >> 8U);
        bytes.resize(bytes.size() + commentSize, std::byte{'a'});
        return bytes;
    };

    SECTION("just outside the search window")
    {
        const auto verified = plugin::verify_official_local_plugin(withFooterAtDistance(kScanSize + 1), key.publicKey_);
        REQUIRE(verified);
        const auto file = verified->file("resources/notes.zip");
        REQUIRE(file);
        CHECK(*file == resource);
    }
    SECTION("at the start of the search window")
    {
        const auto rejected = plugin::verify_official_local_plugin(withFooterAtDistance(kScanSize), key.publicKey_);
        REQUIRE_FALSE(rejected);
        CHECK(rejected.error().messageKey_ == "plugin.package_entry_count_invalid");
    }
}

TEST_CASE("official package gate limits ZIP header metadata", "[plugin][package]")
{
    const FixtureKey key{1};
    zip_flags_t      location   = ZIP_FL_LOCAL;
    std::size_t      fieldBytes = 1;
    std::size_t      count      = 1;
    SECTION("local extra field count")
    {
        count = 33;
    }
    SECTION("central extra field count")
    {
        count    = 33;
        location = ZIP_FL_CENTRAL;
    }
    SECTION("local extra field bytes")
    {
        fieldBytes = 4096;
    }
    SECTION("central extra field bytes")
    {
        fieldBytes = 4096;
        location   = ZIP_FL_CENTRAL;
    }
    const auto bytes    = archive_bytes(signed_files(key), ZIP_CM_STORE, [&](zip_t* archive, zip_uint64_t entry) {
        if (entry != 0)
        {
            return;
        }
        const std::vector<unsigned char> data(fieldBytes, 1);
        for (std::size_t index = 0; index < count; ++index)
        {
            const auto fieldId = static_cast<zip_uint16_t>(0xca00U + index);
            REQUIRE(zip_file_extra_field_set(archive, entry, fieldId, ZIP_EXTRA_FIELD_NEW, data.data(),
                                             static_cast<zip_uint16_t>(data.size()), location) == 0);
        }
    });
    const auto rejected = plugin::verify_official_local_plugin(bytes, key.publicKey_);
    REQUIRE_FALSE(rejected);
    CHECK(rejected.error().messageKey_ == "plugin.package_zip_metadata_limit");
}

TEST_CASE("official package gate limits JSON metadata before parsing", "[plugin][package]")
{
    const FixtureKey      key{1};
    constexpr std::size_t kManifestLimit  = 64 * 1024;
    constexpr std::size_t kSignatureLimit = 4 * 1024;
    auto                  files           = signed_files(key);
    // JSON whitespace keeps the documents well formed and isolates the size policy.
    SECTION("manifest")
    {
        files[2].second.resize(kManifestLimit + 1, ' ');
    }
    SECTION("signature")
    {
        files[3].second.resize(kSignatureLimit + 1, ' ');
    }
    const auto rejected = plugin::verify_official_local_plugin(archive_bytes(files), key.publicKey_);
    REQUIRE_FALSE(rejected);
    CHECK(rejected.error().messageKey_ == "plugin.package_json_metadata_limit");
}

TEST_CASE("official package gate preserves UTF-8 resource paths", "[plugin][package]")
{
    const FixtureKey key{1};
    Files            files{
        {"index.js",           "export default {};\n"},
        {"resources/封面.txt", "fixture"             }
    };
    const auto record = signature_record(key, files);
    files.emplace_back("manifest.json", kManifest);
    files.emplace_back("signature.json", record);
    const auto verified = plugin::verify_official_local_plugin(archive_bytes(files), key.publicKey_);
    REQUIRE(verified);
    const auto resource = verified->file("resources/封面.txt");
    REQUIRE(resource);
    CHECK(*resource == "fixture");
}

TEST_CASE("official package gate checks raw entry paths before opening the ZIP", "[plugin][package]")
{
    const FixtureKey key{1};
    auto             files = signed_files(key);
    files.emplace_back("resources/note.txt", "fixture");
    auto                   bytes = archive_bytes(files);
    const std::string_view name  = "resources/note.txt";
    const auto matchesName = [&](std::byte byte, char character) { return byte == static_cast<std::byte>(character); };
    auto       local       = std::ranges::search(bytes, name, matchesName);
    REQUIRE_FALSE(local.empty());
    SECTION("invalid path byte")
    {
        local.begin()[name.find('/')] = std::byte{};
    }
    SECTION("inconsistent header names")
    {
        *local.begin() = std::byte{'R'};
    }
    const auto rejected = plugin::verify_official_local_plugin(bytes, key.publicKey_);
    REQUIRE_FALSE(rejected);
    CHECK(rejected.error().messageKey_ == "plugin.package_path_invalid");
}

TEST_CASE("official package gate accepts an ordinary comment but rejects competing footers", "[plugin][package]")
{
    const FixtureKey      key{1};
    auto                  bytes       = archive_bytes(signed_files(key));
    constexpr std::size_t kFooterSize = 22;
    REQUIRE(bytes.size() >= kFooterSize);
    const auto             footerOffset = bytes.size() - kFooterSize;
    std::vector<std::byte> footer{bytes.end() - kFooterSize, bytes.end()};
    bytes[footerOffset + 20] = std::byte{kFooterSize};

    SECTION("ordinary comment")
    {
        bytes.resize(bytes.size() + kFooterSize, std::byte{'a'});
        CHECK(plugin::verify_official_local_plugin(bytes, key.publicKey_));
    }
    SECTION("comment with a second footer pointing to the same directory")
    {
        bytes.insert(bytes.end(), footer.begin(), footer.end());
        const auto rejected = plugin::verify_official_local_plugin(bytes, key.publicKey_);
        REQUIRE_FALSE(rejected);
        CHECK(rejected.error().messageKey_ == "plugin.package_open_failed");
    }
    SECTION("a non-final footer still counts against the entry limit")
    {
        constexpr std::byte kLowByte{1};  // 257 entries, one above the limit.
        constexpr std::byte kHighByte{1};
        footer[8] = footer[10] = kLowByte;
        footer[9] = footer[11]   = kHighByte;
        bytes[footerOffset + 20] = std::byte{kFooterSize + 1};
        bytes.insert(bytes.end(), footer.begin(), footer.end());
        bytes.push_back(std::byte{'a'});
        const auto rejected = plugin::verify_official_local_plugin(bytes, key.publicKey_);
        REQUIRE_FALSE(rejected);
        CHECK(rejected.error().messageKey_ == "plugin.package_entry_count_invalid");
    }
}

TEST_CASE("official package gate enforces container limits", "[plugin][package]")
{
    const FixtureKey key{1};
    SECTION("empty container")
    {
        CHECK_FALSE(plugin::verify_official_local_plugin({}, key.publicKey_));
    }
    SECTION("too many entries")
    {
        auto files = signed_files(key);
        for (int index = 0; index < 256; ++index)
        {
            files.emplace_back("resources/fixture" + std::to_string(index) + ".txt", "fixture");
        }
        const auto result = plugin::verify_official_local_plugin(archive_bytes(files), key.publicKey_);
        REQUIRE_FALSE(result);
        CHECK(result.error().messageKey_ == "plugin.package_entry_count_invalid");
    }
    SECTION("directory contains more entries than declared")
    {
        auto                 bytes = archive_bytes(signed_files(key));
        constexpr std::array kEndSignature{std::byte{'P'}, std::byte{'K'}, std::byte{5}, std::byte{6}};
        const auto           end = std::ranges::find_end(bytes, kEndSignature);
        REQUIRE_FALSE(end.empty());
        REQUIRE(bytes.end() - end.begin() >= 22);
        // The ZIP fixture has four records. Its footer now claims only three.
        end.begin()[8]    = std::byte{3};
        end.begin()[10]   = std::byte{3};
        const auto result = plugin::verify_official_local_plugin(bytes, key.publicKey_);
        REQUIRE_FALSE(result);
        CHECK(result.error().messageKey_ == "plugin.package_entry_count_invalid");
    }
    SECTION("oversized file")
    {
        auto files = signed_files(key);
        files.emplace_back("resources/large.txt", std::string(16 * 1024 * 1024 + 1, 'a'));
        const auto result = plugin::verify_official_local_plugin(archive_bytes(files), key.publicKey_);
        REQUIRE_FALSE(result);
        CHECK(result.error().messageKey_ == "plugin.package_entry_invalid");
    }
}
}  // namespace

TEST_CASE("B3 search requires an exact Host and Provider API pair", "[plugin][package][local-search]")
{
    const FixtureKey key{1};
    std::string      raw{kSearchManifest};
    bool             supported{};
    SECTION("official search pair")
    {
        supported = true;
    }
    SECTION("legacy host")
    {
        raw.replace(raw.find(R"("host":"1.1")"), 12, R"("host":"1.0")");
    }
    SECTION("legacy provider")
    {
        raw.replace(raw.find(R"("provider":"1.1")"), 16, R"("provider":"1.0")");
    }
    SECTION("declared version without search")
    {
        raw.erase(raw.find(R"(,"search")"), 9);
    }
    const auto canonical{plugin::canonical_manifest_json(raw)};
    REQUIRE(canonical);
    const auto verified{
        plugin::verify_official_local_plugin(archive_bytes(signed_files(key, {raw, *canonical})), key.publicKey_)};
    if (supported)
    {
        REQUIRE(verified);
        REQUIRE(plugin::prepare_official_local_plugin(*verified, "0.18.0"));
    }
    else
    {
        REQUIRE_FALSE(verified);
        CHECK(verified.error().messageKey_ == "plugin.package_official_capabilities_invalid");
    }
}
