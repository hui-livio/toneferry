#include <QTemporaryDir>
#include <catch2/catch_test_macros.hpp>
#include <sys/stat.h>

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;
import ToneFerry.Test.OfficialPluginFixture;
import ToneFerry.UI.Desktop.LocalProviderPackage;

namespace
{
namespace fs      = std::filesystem;
namespace fixture = tone_ferry::test::official_plugin;
namespace plugin  = tone_ferry::core::plugin;
using tone_ferry::ui::desktop::read_local_provider_package;
using enum tone_ferry::core::domain::ErrorCode;

void write_archive(const fs::path& file, std::span<const std::byte> bytes)
{
    std::ofstream output{file, std::ios::binary};
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    output.close();
    REQUIRE(output);
}
} /* namespace */

TEST_CASE("T12.1 distributed local provider uses only its signed version under the executable prefix", "[provider]")
{
    const QTemporaryDir temp;
    REQUIRE(temp.isValid());
    const fs::path prefix{fs::path{temp.path().toStdString()} / "relocated desktop"};
    const auto     bin{prefix / fs::path{TONE_FERRY_TEST_BINDIR}.relative_path()};
    const auto     root{prefix / fs::path{TONE_FERRY_TEST_DATADIR}.relative_path() / "toneferry/plugins/local-file"};
    const auto     link{root / "distributed"};
    const auto     file{root / "1.0.0/local-provider.zip"};
    fs::create_directories(bin);
    fs::create_directories(file.parent_path());
    const fixture::FixtureKey key{42};
    const auto                bytes{fixture::archive_bytes(fixture::signed_files(key))};
    write_archive(file, bytes);

    const auto unconfigured{read_local_provider_package(bin, std::nullopt)};
    REQUIRE_FALSE(unconfigured);
    CHECK(unconfigured.error().code_ == Forbidden);
    CHECK_FALSE(read_local_provider_package("relative-bin", key.publicKey_));
    CHECK_FALSE(read_local_provider_package(bin, key.publicKey_));
    fs::create_symlink("1.0.0", link);

    SECTION("keep the verified bytes even if the pathname changes")
    {
        const auto loaded{read_local_provider_package(bin, key.publicKey_)};
        REQUIRE(loaded);
        fs::remove(file);
        CHECK(*loaded == bytes);
        CHECK_FALSE(read_local_provider_package(bin, key.publicKey_));
    }

    SECTION("reject a different signer, an invalid signature and incompatible API")
    {
        const fixture::FixtureKey other{24};
        const auto                rejected{read_local_provider_package(bin, other.publicKey_)};
        REQUIRE_FALSE(rejected);
        CHECK(rejected.error().messageKey_ == "plugin.package_signer_invalid");
        auto payload{fixture::signed_files(key)};
        payload.front().second += "changed";
        write_archive(file, fixture::archive_bytes(payload));
        const auto changed{read_local_provider_package(bin, key.publicKey_)};
        REQUIRE_FALSE(changed);
        CHECK(changed.error().messageKey_ == "plugin.package_signature_invalid");

        auto raw{std::string{fixture::kManifest}};
        auto canonical{std::string{fixture::kCanonicalManifest}};
        for (auto* manifest : {&raw, &canonical})
        {
            constexpr std::string_view field{R"("host":"1.0")"};
            manifest->replace(manifest->find(field), field.size(), R"("host":"2.0")");
        }
        write_archive(file, fixture::archive_bytes(fixture::signed_files(key, {raw, canonical})));
        const auto incompatible{read_local_provider_package(bin, key.publicKey_)};
        REQUIRE_FALSE(incompatible);
        CHECK(incompatible.error().code_ == Unsupported);
    }

    SECTION("reject version substitution, directory traversal and symlink aliases")
    {
        fs::rename(file.parent_path(), root / "2.0.0");
        fs::remove(link);
        fs::create_symlink("2.0.0", link);
        const auto mismatch{read_local_provider_package(bin, key.publicKey_)};
        REQUIRE_FALSE(mismatch);
        CHECK(mismatch.error().messageKey_ == "plugin.package_version_mismatch");
        fs::remove(link);
        fs::create_symlink("2.0.0", file.parent_path());
        fs::create_symlink("1.0.0", link);
        CHECK_FALSE(read_local_provider_package(bin, key.publicKey_));
        fs::remove(link);
        fs::create_symlink("../local-file/2.0.0", link);
        const auto escaped{read_local_provider_package(bin, key.publicKey_)};
        REQUIRE_FALSE(escaped);
        CHECK(escaped.error().messageKey_ == "plugin.package_version_unavailable");
    }

    SECTION("reject oversized, linked or blocking inputs")
    {
        fs::resize_file(file, plugin::kOfficialPluginArchiveMaxBytes + 1);
        const auto oversized{read_local_provider_package(bin, key.publicKey_)};
        REQUIRE_FALSE(oversized);
        CHECK(oversized.error().messageKey_ == "plugin.package_size_invalid");
        fs::remove(file);
        write_archive(root / "replacement.zip", bytes);
        fs::create_symlink("../replacement.zip", file);
        CHECK_FALSE(read_local_provider_package(bin, key.publicKey_));
        fs::remove(file);
        REQUIRE(::mkfifo(file.c_str(), 0600) == 0);
        CHECK_FALSE(read_local_provider_package(bin, key.publicKey_));
    }
}
