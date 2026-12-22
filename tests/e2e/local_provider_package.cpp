#include <QTemporaryDir>
#include <catch2/catch_test_macros.hpp>
#include <sqlite3.h>
#include <sys/stat.h>

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Data;
import ToneFerry.Platform.Arch.InstanceLock;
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

TEST_CASE("S4-B6 signed distribution upgrade and rollback select only committed slots", "[provider][slots]")
{
    namespace desktop = tone_ferry::ui::desktop;
    namespace data    = tone_ferry::core::data;
    namespace domain  = tone_ferry::core::domain;
    using enum desktop::ProviderMaintenance;
    const QTemporaryDir temp;
    REQUIRE(temp.isValid());
    const fs::path prefix{temp.path().toStdString()};
    const auto     bin{prefix / fs::path{TONE_FERRY_TEST_BINDIR}.relative_path()};
    const auto     root{prefix / fs::path{TONE_FERRY_TEST_DATADIR}.relative_path() / "toneferry/plugins/local-file"};
    const auto     profile{prefix / "profile"};
    const auto     worker{bin / "toneferry_quickjs_startup_worker"};
    const auto     versions{profile / "plugins/toneferry.local-file/versions"};
    const domain::PluginId id{std::string{plugin::kOfficialLocalPluginId}};
    const auto             lock{tone_ferry::platform::arch::InstanceLock::acquire(profile)};
    REQUIRE(lock);
    fs::create_directories(bin);
    fs::create_symlink(TONE_FERRY_WORKER, worker);
    const fixture::FixtureKey key{42};
    const auto                distribute{[&](std::string_view version, std::span<const std::byte> bytes) {
        fs::create_directories(root / version);
        write_archive(root / version / "local-provider.zip", bytes);
        fs::remove(root / "distributed");
        fs::create_symlink(version, root / "distributed");
    }};
    const auto                select{[&](desktop::ProviderMaintenance action) {
        return desktop::select_local_provider(bin, profile, key.publicKey_, action);
    }};
    const auto                startup{[&]() -> domain::Result<std::vector<std::byte>> {
        auto selected{select(Startup)};
        if (!selected)
            return std::unexpected{std::move(selected.error())};
        return (*selected)();
    }};
    const std::string         script{"export default { initialize() {}, importLocal() {}, resolvePlayback() {}, "
                                     "getLyrics() {}, search() {}, dispose() {} };"};
    const auto                payload{[](std::string source) {
        return fixture::Files{
            {"index.js", std::move(source)}
        };
    }};
    const auto                a{fixture::archive_bytes(fixture::sign_files(key, payload(script)))};
    const auto                b{fixture::archive_bytes(fixture::sign_search_files(key, payload(script)))};
    distribute("1.0.0", a);
    REQUIRE(startup().value() == a);
    REQUIRE_FALSE(select(Rollback));
    distribute("1.1.0", b);
    REQUIRE(startup().value() == a);

    SECTION("failure after staging leaves the old version selected and retry can reuse the verified file")
    {
        const auto execute{[&](const char* sql) {
            sqlite3*   raw{};
            const auto opened{
                sqlite3_open_v2((profile / "toneferry.db").c_str(), &raw, SQLITE_OPEN_READWRITE, nullptr)};
            const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database{raw, sqlite3_close};
            REQUIRE(opened == SQLITE_OK);
            REQUIRE(sqlite3_exec(raw, sql, nullptr, nullptr, nullptr) == SQLITE_OK);
        }};
        /* en: A conflicting version row forces a transaction failure after the signed candidate reaches disk.
         * zh_CN: 用冲突的版本记录令签名候选落盘后切换事务失败。 */
        execute(
            "INSERT INTO plugin_versions(plugin_id,version,package_path,package_digest,signer_key_id,"
            "signer_public_key_fingerprint,manifest_json,trust_state,health_state,installed_at) "
            "SELECT plugin_id,'1.1.0','versions/1.1.0/provider.zip','conflicting',signer_key_id,"
            "signer_public_key_fingerprint,manifest_json,trust_state,health_state,installed_at FROM plugin_versions");
        REQUIRE_FALSE(select(Upgrade));
        CHECK(fs::is_regular_file(versions / "1.1.0/provider.zip"));
        CHECK(startup().value() == a);
        execute("DELETE FROM plugin_versions WHERE version='1.1.0'");
        REQUIRE(select(Upgrade));
        REQUIRE(startup().value() == b);
        REQUIRE(select(Upgrade));
        REQUIRE(select(Rollback));
        CHECK(startup().value() == a);
        REQUIRE(select(Rollback));
        CHECK(startup().value() == b);
    }

    SECTION("bad signature and failed initialization cannot replace a healthy version")
    {
        auto bad{fixture::sign_search_files(key, payload(script))};
        bad.front().second += "changed";
        distribute("1.1.0", fixture::archive_bytes(bad));
        REQUIRE_FALSE(select(Upgrade));
        CHECK(startup().value() == a);
        auto broken{script};
        broken.replace(broken.find("initialize() {}"), 15, "initialize() { throw Error(); }");
        distribute("1.1.0", fixture::archive_bytes(fixture::sign_search_files(key, payload(broken))));
        const auto failed{select(Upgrade)};
        REQUIRE_FALSE(failed);
        CHECK(failed.error().messageKey_ == "plugin.runtime_initialize_failed");
        CHECK(startup().value() == a);
        distribute("1.1.0", b);
        CHECK(select(Upgrade));
    }

    SECTION("disabled intent survives upgrade, restart and rollback without a worker")
    {
        {
            const auto db{data::DatabaseService::open(profile)};
            REQUIRE(db);
            REQUIRE((*db)->set_plugin_activation(id, {key.publicKey_, false}));
        }
        fs::remove(worker);
        REQUIRE(select(Upgrade));
        CHECK(startup().value() == b);
        REQUIRE(select(Rollback));
        CHECK(startup().value() == a);
        const auto db{data::DatabaseService::open(profile)};
        REQUIRE(db);
        CHECK((*db)->load_plugin_activation(id).value() == data::PluginActivation{key.publicKey_, false});
    }

    SECTION("re-enable rechecks the committed file and never falls back to distribution")
    {
        const auto loader{select(Startup)};
        REQUIRE(loader);
        const auto slot{versions / "1.0.0/provider.zip"};
        const auto changed{fixture::archive_bytes(fixture::sign_files(key, payload(script + "\n")))};
        write_archive(slot, changed);
        CHECK_FALSE((*loader)());
        CHECK_FALSE(startup());
        distribute("1.0.0", changed);
        CHECK_FALSE(select(Upgrade));
        fs::remove(slot);
        fs::create_symlink(root / "1.0.0/local-provider.zip", slot);
        CHECK_FALSE((*loader)());
    }

    SECTION("a version directory alias cannot redirect package publication")
    {
        fs::create_directory_symlink(prefix, versions / "1.1.0");
        CHECK_FALSE(select(Upgrade));
        CHECK_FALSE(fs::exists(prefix / "provider.zip"));
        CHECK(startup().value() == a);
    }
}

TEST_CASE("S4-B6 disabled legacy startup defers distribution access to explicit enable", "[provider][slots]")
{
    namespace desktop = tone_ferry::ui::desktop;
    namespace data    = tone_ferry::core::data;
    const QTemporaryDir temp;
    REQUIRE(temp.isValid());
    const fs::path prefix{temp.path().toStdString()};
    const auto     bin{prefix / fs::path{TONE_FERRY_TEST_BINDIR}.relative_path()};
    const auto     profile{prefix / "profile"};
    const auto     lock{tone_ferry::platform::arch::InstanceLock::acquire(profile)};
    REQUIRE(lock);
    const fixture::FixtureKey key{42};
    {
        const auto db{data::DatabaseService::open(profile)};
        REQUIRE(db);
        REQUIRE((*db)->set_plugin_activation(
            tone_ferry::core::domain::PluginId{std::string{plugin::kOfficialLocalPluginId}}, {key.publicKey_, false}));
    }
    const auto deferred{
        desktop::select_local_provider(bin, profile, key.publicKey_, desktop::ProviderMaintenance::Startup)};
    REQUIRE(deferred);
    CHECK_FALSE((*deferred)());
    const auto root{prefix / fs::path{TONE_FERRY_TEST_DATADIR}.relative_path() / "toneferry/plugins/local-file"};
    fs::create_directories(bin);
    fs::create_directories(root / "1.0.0");
    const auto bytes{fixture::archive_bytes(fixture::signed_files(key))};
    write_archive(root / "1.0.0/local-provider.zip", bytes);
    fs::create_symlink("1.0.0", root / "distributed");
    CHECK((*deferred)().value() == bytes);
    CHECK_FALSE(fs::exists(profile / "plugins/toneferry.local-file/versions"));
}
