#include <QTemporaryDir>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cerrno>
#include <cstddef>
#include <fcntl.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <signal.h>
#include <sqlite3.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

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

/* en: Only the forked writer sees an unsupported O_TMPFILE. Leave directory opens and ordinary file
 * creation intact so the real filesystem exercises the named fallback without a production test flag.
 * zh_CN: 仅让派生的写入子进程遇到不支持 O_TMPFILE 的情况。保留目录打开和普通建文件操作，
 * 在真实文件系统上覆盖具名回退，无需生产测试开关。 */
bool disable_anonymous_staging()
{
    constexpr auto   kFlags{offsetof(seccomp_data, args[2]) + (std::endian::native == std::endian::big ? 4 : 0)};
    sock_filter      rules[]{BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)),
                             BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_openat, 0, 3),
                             BPF_STMT(BPF_LD | BPF_W | BPF_ABS, kFlags),
                             BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, O_TMPFILE & ~O_DIRECTORY, 0, 1),
                             BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EOPNOTSUPP),
                             BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW)};
    const sock_fprog filter{static_cast<unsigned short>(std::size(rules)), rules};
    return ::prctl(PR_SET_NO_NEW_PRIVS, 1UL, 0UL, 0UL, 0UL) == 0 &&
           ::prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &filter) == 0;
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

    SECTION("interruption during candidate write retains old slots and never sweeps unrelated files")
    {
        /* en: Disable JS so only this disposable child writes in the test profile. A large signed candidate
         * reaches the file limit well after SQLite opens its small existing database and shared-memory files.
         * zh_CN: 停用 JS，让隔离子进程独自在测试目录写入。已建小库和共享内存文件能正常打开，
         * 只有较大的签名候选写入途中才达到文件大小限制。 */
        {
            const auto db{data::DatabaseService::open(profile)};
            REQUIRE(db);
            REQUIRE((*db)->set_plugin_activation(id, {key.publicKey_, false}));
        }
        const auto large{
            fixture::archive_bytes(fixture::sign_search_files(key, payload(script + std::string(262144, ' '))))};
        distribute("1.1.0", large);
        const auto slot{versions / "1.1.0"};
        REQUIRE(fs::create_directory(slot));
        fs::permissions(slot, fs::perms::owner_all);
        const auto probe{::open(slot.c_str(), O_WRONLY | O_TMPFILE | O_CLOEXEC, 0600)};
        const bool anonymous{probe >= 0};
        if (anonymous)
            ::close(probe);
        const auto lookalike{slot / ".stage-11111111-1111-4111-8111-111111111111"};
        const auto saved{prefix / "recovery.zip"};
        write_archive(lookalike, b);
        fs::permissions(lookalike, fs::perms::owner_read | fs::perms::owner_write);
        write_archive(saved, a);
        fs::create_symlink(saved, slot / ".stage-22222222-2222-4222-8222-222222222222");
        fs::create_hard_link(saved, slot / ".stage-33333333-3333-4333-8333-333333333333");

        const bool forceNamed{GENERATE(false, true)};
        CAPTURE(forceNamed, anonymous);
        constexpr rlim_t kLimit{131072};
        enum class Attempt
        {
            Interrupt,
            WriteError,
            Retry
        };
        const auto run{[&](Attempt attempt) {
            const auto child{::fork()};
            if (child == 0)
            {
                if (forceNamed && !disable_anonymous_staging())
                    ::_exit(78);
                if (attempt == Attempt::Retry)
                    ::_exit(select(Upgrade) ? 0 : 79);
                const rlimit maximum{kLimit, kLimit};
                const auto   handler{attempt == Attempt::Interrupt ? +[](int) { ::_exit(75); } : SIG_IGN};
                if (::signal(SIGXFSZ, handler) == SIG_ERR || ::setrlimit(RLIMIT_FSIZE, &maximum) != 0)
                    ::_exit(76);
                const auto result{select(Upgrade)};
                ::_exit(!result && result.error().code_ == StorageFailure &&
                                result.error().messageKey_ == "plugin.slot_write"
                            ? 0
                            : 77);
            }
            REQUIRE(child > 0);
            int   status{};
            pid_t waited{};
            do
            {
                waited = ::waitpid(child, &status, 0);
            }
            while (waited < 0 && errno == EINTR);
            REQUIRE(waited == child);
            REQUIRE(WIFEXITED(status));
            REQUIRE(WEXITSTATUS(status) == (attempt == Attempt::Interrupt ? 75 : 0));
        }};

        run(Attempt::Interrupt);
        CHECK_FALSE(fs::exists(slot / "provider.zip"));
        fs::path partial;
        if (forceNamed || !anonymous)
        {
            /* en: Process death leaves an unowned partial file. A handled error must remove only its own
             * temporary file, and a successful retry must not adopt or sweep the old partial file.
             * zh_CN: 进程退出留下归属不明的残件。可处理的错误只应清除本次暂存文件，
             * 后续成功重试也不得接管或清扫旧残件。 */
            REQUIRE(std::ranges::distance(fs::directory_iterator{slot}) == 4);
            for (const auto& entry : fs::directory_iterator{slot})
                if (!entry.is_symlink() && entry.file_size() == kLimit)
                    partial = entry.path();
            REQUIRE(partial.filename().string().starts_with(".stage-"));
            run(Attempt::WriteError);
            CHECK(std::ranges::distance(fs::directory_iterator{slot}) == 4);
            CHECK(fs::file_size(partial) == kLimit);
        }
        else
            CHECK(std::ranges::distance(fs::directory_iterator{slot}) == 3);
        REQUIRE(startup().value() == a);
        run(Attempt::Retry);
        if (!partial.empty())
        {
            CHECK(fs::file_size(partial) == kLimit);
            CHECK(std::ranges::distance(fs::directory_iterator{slot}) == 5);
        }
        CHECK(startup().value() == large);
        REQUIRE(select(Rollback));
        CHECK(startup().value() == a);
        CHECK(desktop::read_signed_provider_archive(lookalike, key.publicKey_).value().bytes_ == b);
        CHECK(desktop::read_signed_provider_archive(saved, key.publicKey_).value().bytes_ == a);
        CHECK(fs::is_symlink(slot / ".stage-22222222-2222-4222-8222-222222222222"));
        CHECK(fs::hard_link_count(saved) == 2);
        CHECK(fs::is_regular_file(slot / "provider.zip"));
    }

    SECTION("a backup still needs a version outside the current slot pair")
    {
        const domain::OperationContext request{
            .operationId_ = domain::OperationId{domain::Uuid::random_v4()},
            .deadline_    = domain::SteadyTimePoint::clock::now() + std::chrono::seconds{10},
            .cancellation_{},
            .retryBudget_{},
            .provider_ = domain::ProviderId{std::string{plugin::kOfficialLocalPluginId}}};
        const auto&                owner{*request.provider_};
        const domain::LocalAssetId original{domain::Uuid::random_v4()};
        const domain::LocalAssetId later{domain::Uuid::random_v4()};
        fs::path                   backup;
        {
            const auto db{data::DatabaseService::open(profile)};
            REQUIRE(db);
            /* en: Two searchable assets straddle the snapshot so reopening the live database cannot pass.
             * zh_CN: 在备份前后分别加入可搜索资产，避免误开当前库也能通过。 */
            const auto add{[&](domain::LocalAssetId asset, std::string name, std::uint64_t revision) {
                REQUIRE((*db)->stage_local_asset(asset, owner, {prefix / name, name, "1", "2", 100, 0}));
                REQUIRE((*db)->change_local_asset(asset, owner, data::LocalAssetChange::Activate));
                const data::LocalQueueItem item{domain::QueueItemId{domain::Uuid::random_v4()},
                                                domain::TrackId{domain::Uuid::random_v4()}};
                REQUIRE((*db)->insert_local_playback(item, asset, domain::SourceId{asset.value()}, owner, revision,
                                                     request.deadline_));
            }};
            add(original, "snapshot-a.flac", 0);
            backup = (*db)->create_backup().value();
            add(later, "snapshot-b.flac", 1);
            REQUIRE((*db)->search_local_sources("snapshot", 10, request).value().items_.size() == 2);
        }
        REQUIRE(select(Upgrade));
        std::string raw{fixture::kSearchManifest};
        raw.replace(raw.find("1.1.0"), 5, "1.1.1");
        const auto canonical{plugin::canonical_manifest_json(raw)};
        REQUIRE(canonical);
        const auto c{fixture::archive_bytes(fixture::sign_files(key, payload(script), {raw, *canonical}))};
        distribute("1.1.1", c);
        REQUIRE(select(Upgrade));
        REQUIRE(startup().value() == c);
        {
            const auto db{data::DatabaseService::open(profile)};
            REQUIRE(db);
            const auto pair{(*db)->load_plugin_slots(id, key.publicKey_)};
            REQUIRE(pair);
            REQUIRE(pair->active_);
            REQUIRE(pair->previous_);
            CHECK(pair->active_->version_ == "1.1.1");
            CHECK(pair->previous_->version_ == "1.1.0");
        }
        /* en: Simulate choosing the restored database only in this disposable profile. Preserve the newer
         * database and use the actual version files, including A which no longer occupied either slot.
         * zh_CN: 仅在隔离测试目录内模拟切换到恢复库。另存较新数据库，复用原版本文件，
         * 包括已经不在两个当前槽中的 A。 */
        const auto restored{profile / "toneferry.db.restore"};
        REQUIRE(data::DatabaseService::restore_backup(backup, restored));
        REQUIRE_FALSE(fs::exists(profile / "toneferry.db-wal"));
        REQUIRE_FALSE(fs::exists(profile / "toneferry.db-shm"));
        fs::rename(profile / "toneferry.db", profile / "current.db");
        fs::rename(restored, profile / "toneferry.db");
        CHECK(startup().value() == a);
        const auto db{data::DatabaseService::open(profile)};
        REQUIRE(db);
        const auto page{(*db)->search_local_sources("snapshot", 10, request)};
        REQUIRE(page);
        REQUIRE(page->items_.size() == 1);
        CHECK(page->items_.front().stableId_ == original);
        CHECK(page->items_.front().title_ == "snapshot-a.flac");
        REQUIRE((*db)->load_active_local_asset(original, owner));
        const auto missing{(*db)->load_active_local_asset(later, owner)};
        REQUIRE_FALSE(missing);
        CHECK(missing.error().code_ == domain::ErrorCode::NotFound);
        CHECK(fs::is_regular_file(versions / "1.1.0/provider.zip"));
        CHECK(fs::is_regular_file(versions / "1.1.1/provider.zip"));
    }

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
        /* en: A retry can bring a different signed payload under the same version. The uncommitted file
         * belongs to the original attempt and must remain intact until an identical candidate returns.
         * zh_CN: 重试时同一版本可能携带不同的已签名内容。未提交的文件属于原安装尝试，
         * 必须原样保留，直到相同的候选包再次到达。 */
        const auto changed{fixture::archive_bytes(fixture::sign_search_files(key, payload(script + "\n")))};
        distribute("1.1.0", changed);
        const auto retry{select(Upgrade)};
        REQUIRE_FALSE(retry);
        CHECK(retry.error().code_ == IntegrityFailure);
        CHECK(retry.error().messageKey_ == "plugin.slot_identity_mismatch");
        CHECK(startup().value() == a);
        REQUIRE_FALSE(select(Rollback));
        CHECK(desktop::read_signed_provider_archive(versions / "1.1.0/provider.zip", key.publicKey_).value().bytes_ ==
              b);
        distribute("1.1.0", b);
        REQUIRE(select(Upgrade));
        REQUIRE(startup().value() == b);
        REQUIRE(select(Upgrade));
        CHECK(std::ranges::distance(fs::directory_iterator{versions / "1.1.0"}) == 1);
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
