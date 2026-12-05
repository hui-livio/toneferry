#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cerrno>
#include <csignal>
#include <spawn.h>
#include <sys/wait.h>

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;
import ToneFerry.Platform.QuickJS;
import ToneFerry.Test.OfficialPluginFixture;

namespace {
std::atomic<pid_t> rejectSignalFor{0};

struct SpawnGate {
    std::promise<bool>  enteredWithEmptyEnvironment_;
    std::promise<void>  release_;
    std::promise<pid_t> spawned_;
};
std::atomic<std::shared_ptr<SpawnGate>>   nextSpawnGate;
std::atomic<std::shared_ptr<std::string>> blockingWorkerEnvironmentEntry;
} /* namespace */

extern "C" int __real_posix_spawn(pid_t* pid, const char* path, const posix_spawn_file_actions_t* actions,
                                  const posix_spawnattr_t* attributes, char* const* argv, char* const* envp);
extern "C" int __wrap_posix_spawn(pid_t* pid, const char* path, const posix_spawn_file_actions_t* actions,
                                  const posix_spawnattr_t* attributes, char* const* argv, char* const* envp) {
    const auto gate = nextSpawnGate.exchange({});
    if (gate) {
        gate->enteredWithEmptyEnvironment_.set_value(envp != nullptr && envp[0] == nullptr);
        /* 模拟执行前动作阻塞 posix_spawn()，使其暂时无法返回 PID。 */
        if (gate->release_.get_future().wait_for(std::chrono::seconds{3}) != std::future_status::ready) {
            gate->spawned_.set_value(-1);
            return ETIMEDOUT;
        }
    }
    /* 同步目录只传给测试 Worker，避免更改宿主环境。 */
    const auto                 entry = std::string_view{path} == TONE_FERRY_QUICKJS_BLOCKING_WORKER_FIXTURE
                                           ? blockingWorkerEnvironmentEntry.load()
                                           : nullptr;
    const std::array<char*, 2> fixtureEnvironment{entry ? entry->data() : nullptr, nullptr};
    const int                  result =
        __real_posix_spawn(pid, path, actions, attributes, argv, entry ? fixtureEnvironment.data() : envp);
    if (gate) {
        gate->spawned_.set_value(result == 0 ? *pid : -1);
    }
    return result;
}

extern "C" int __real_kill(pid_t pid, int signal);
extern "C" int __wrap_kill(pid_t pid, int signal) {
    if (signal == SIGKILL && pid > 0 && pid == rejectSignalFor.load()) {
        errno = EPERM;
        return -1;
    }
    return __real_kill(pid, signal);
}

namespace {

namespace domain  = tone_ferry::core::domain;
namespace runtime = tone_ferry::platform::quickjs;
namespace fixture = tone_ferry::test::official_plugin;
using namespace std::chrono_literals;

[[nodiscard]] domain::OperationContext operation() {
    return {.operationId_ = domain::OperationId{domain::Uuid::random_v4()},
            .deadline_    = std::chrono::steady_clock::now() + 10s,
            .cancellation_{},
            .retryBudget_{}};
}

[[nodiscard]] domain::Result<void> check_startup(std::span<const std::byte>                              archive,
                                                 const std::optional<fixture::plugin::Ed25519PublicKey>& key,
                                                 const domain::OperationContext&                         context) {
    return runtime::check_official_plugin_startup(TONE_FERRY_QUICKJS_STARTUP_WORKER, archive, key, context);
}

TEST_CASE("signed entry and bundle modules initialize to completion", "[plugin][quickjs]") {
    constexpr auto            kEntry = R"(
        import { data } from './modules/start.mjs';
        const ready = await Promise.resolve(data);
        export default {
            expected: 42,
            async initialize(ctx) {
                await Promise.resolve();
                if (ready !== this.expected || Object.isExtensible(ctx) ||
                    typeof require !== 'undefined' || typeof process !== 'undefined' ||
                    typeof document !== 'undefined' || typeof fetch !== 'undefined' ||
                    typeof host !== 'undefined') throw Error('unexpected environment');
            }
        };
    )";
    const fixture::FixtureKey key{1};
    fixture::Files            payload{
        {"index.js",          kEntry                               },
        {"modules/start.mjs", "export { data } from './value.mjs';"},
        {"modules/value.mjs", "export const data = 42;"            },
    };
    const auto archive = fixture::archive_bytes(fixture::sign_files(key, std::move(payload)));
    REQUIRE(check_startup(archive, key.publicKey_, operation()));
}

TEST_CASE("signed local provider uses only scoped media references for import and playback", "[plugin][quickjs]") {
    std::ifstream source{TONE_FERRY_LOCAL_FILE_PROVIDER_SOURCE, std::ios::binary};
    REQUIRE(source.is_open());
    const std::string provider{std::istreambuf_iterator<char>{source}, std::istreambuf_iterator<char>{}};
    REQUIRE_FALSE(provider.empty());

    /* 用签名入口装配本地媒体 Host 替身，并调用包内实际 Provider。 */
    constexpr auto            kEntry{R"(
        import provider from './local_file.js';

        function check(value) {
            if (!value) throw Error('local provider contract');
        }

        export default {
            async initialize(ctx) {
                await provider.initialize(ctx);
                const assetRef = 'asset-scope-a';
                const nextAssetRef = 'asset-scope-b';
                const playbackRef = 'playback-scope-b';
                const stableId = 'ae0d0102-64bd-48cd-a901-584cdc7a322e';
                const denied = Object.freeze({ ok: false, error: { code: 'forbidden',
                    messageKey: 'local_media.reference_forbidden' } });
                const calls = [];
                const context = Object.freeze({
                    localMedia: Object.freeze({
                        async describe(ref) {
                            calls.push(['describe', ref]);
                            return ref === assetRef ? { ok: true, value: { asset: stableId,
                                displayName: 'Sample.flac', mediaType: 'audio/flac', sizeBytes: 26,
                                path: '/private/probe.flac' } } : denied;
                        },
                        async createPlaybackRef(ref) {
                            calls.push(['resolve', ref]);
                            return ref === nextAssetRef ? { ok: true, value: playbackRef } : denied;
                        }
                    })
                });
                const imported = await provider.importLocal(context, { assetRef, path: '/ignored' });
                check(imported.ok && imported.value.stableId === stableId && imported.value.title === 'Sample.flac');
                check(Object.keys(imported.value).length === 2);
                const resolved = await provider.resolvePlayback(context, { assetRef: nextAssetRef });
                check(resolved.ok && resolved.value.kind === 'local' && resolved.value.playbackRef === playbackRef);
                check(Object.keys(resolved.value).length === 2);
                check(await provider.importLocal(context, { assetRef: 'revoked' }) === denied);
                check(await provider.resolvePlayback(context, { assetRef: 'other-provider' }) === denied);
                check(JSON.stringify(calls) === JSON.stringify([['describe', assetRef], ['resolve', nextAssetRef],
                    ['describe', 'revoked'], ['resolve', 'other-provider']]));
            }
        };
    )"};
    const fixture::FixtureKey key{1};
    fixture::Files            payload{
        {"index.js",      kEntry  },
        {"local_file.js", provider},
    };
    const auto archive{fixture::archive_bytes(fixture::sign_files(key, std::move(payload)))};
    REQUIRE(check_startup(archive, key.publicKey_, operation()));
}

TEST_CASE("startup rejects unverified or incompatible packages before compiling JS", "[plugin][quickjs]") {
    const fixture::FixtureKey key{1};
    fixture::Files            payload{
        {"index.js", "invalid JavaScript !"}
    };
    std::string      raw{fixture::kManifest};
    std::string      canonical{fixture::kCanonicalManifest};
    auto             expectedCode = domain::ErrorCode::IntegrityFailure;
    std::string_view expectedKey;
    bool             tamper = false;
    bool             pinned = true;
    SECTION("tampered code") {
        tamper      = true;
        expectedKey = "plugin.package_signature_invalid";
    }
    SECTION("missing trusted key") {
        pinned      = false;
        expectedKey = "plugin.official_key_unconfigured";
    }
    SECTION("valid signature but wrong declared runtime") {
        const std::string_view oldVersion{"0.18.0"};
        raw.replace(raw.find(oldVersion), oldVersion.size(), "0.18.1");
        canonical.replace(canonical.find(oldVersion), oldVersion.size(), "0.18.1");
        expectedCode = domain::ErrorCode::Unsupported;
        expectedKey  = "plugin.load_package_runtime_incompatible";
    }
    auto files = fixture::sign_files(key, std::move(payload), {.raw_ = raw, .canonical_ = canonical});
    if (tamper) {
        files.front().second += " x";
    }
    const std::optional pin    = pinned ? std::optional{key.publicKey_} : std::nullopt;
    const auto          result = check_startup(fixture::archive_bytes(files), pin, operation());
    REQUIRE_FALSE(result);
    CHECK(result.error().code_ == expectedCode);
    CHECK(result.error().messageKey_ == expectedKey);
}

TEST_CASE("startup denies non-bundle imports and dynamic imports", "[plugin][quickjs]") {
    const std::string_view script = GENERATE(
        "import 'qjs:os'; export default { initialize() {} };",
        "import '/modules/sibling.js'; export default { initialize() {} };",
        "import 'https://example.test/provider.js'; export default { initialize() {} };",
        "import './missing.js'; export default { initialize() {} };",
        "import './missing.js' with {}; export default { initialize() {} };",
        "import './modules/../entry-helper.js'; export default { initialize() {} };",
        "import './entry-helper.js' with { type: 'json' }; export default { initialize() {} };",
        "import './entry-helper.js'; export default { async initialize() { await import('./entry-helper.js'); } };",
        "export default { async initialize() { await import('./entry-helper.js', { with: {} }); } };",
        "import('./entry-helper.js'); export default { initialize() { throw new Error('must not run'); } };",
        "export default { async initialize() { void import('./entry-helper.js'); } };",
        "export default { initialize() { queueMicrotask(() => queueMicrotask(() => import('./entry-helper.js'))); } };",
        "import './modules/sibling.js'; export default { initialize() {} };");
    CAPTURE(script);
    const fixture::FixtureKey key{1};
    fixture::Files            payload{
        {"index.js",           std::string{script}           },
        {"entry-helper.js",    "export {};"                  },
        {"modules/sibling.js", "import '../entry-helper.js';"},
    };
    const auto archive = fixture::archive_bytes(fixture::sign_files(key, std::move(payload)));
    const auto result  = check_startup(archive, key.publicKey_, operation());
    REQUIRE_FALSE(result);
    CHECK(result.error().code_ == domain::ErrorCode::Forbidden);
    CHECK(result.error().messageKey_ == "plugin.runtime_import_denied");
}

TEST_CASE("startup treats an empty static import-attribute clause as no attributes", "[plugin][quickjs]") {
    constexpr auto            kEntry = R"(
        import { answer } from './helper.js' with {};
        export default { initialize() { if (answer !== 42) throw Error('unexpected export'); } };
    )";
    const fixture::FixtureKey key{1};
    const fixture::Files      payload{
        {"index.js",  kEntry                     },
        {"helper.js", "export const answer = 42;"}
    };
    const auto archive = fixture::archive_bytes(fixture::sign_files(key, payload));
    REQUIRE(check_startup(archive, key.publicKey_, operation()));
}

TEST_CASE("startup rejects ambiguous NUL module names before QuickJS resolves them", "[plugin][quickjs]") {
    using namespace std::string_view_literals;
    const std::string_view moduleName =
        GENERATE("./helper.js\0suffix"sv, R"(./helper.js\0suffix)"sv, R"(./helper.js\x00suffix)"sv,
                 R"(./helper.js\u0000suffix)"sv, R"(./helper.js\u{000000}suffix)"sv);
    std::string source      = "import '";
    source                 += moduleName;
    source                 += "'; export default { initialize() {} };";
    std::string entry       = source;
    std::string dependency  = "export {};";
    SECTION("entry") {}
    SECTION("dependency") {
        entry       = "import './dependency.js'; export default { initialize() {} };";
        dependency  = "export * from '";
        dependency += moduleName;
        dependency += "';";
    }
    const fixture::FixtureKey key{1};
    fixture::Files            payload{
        {"index.js",      std::move(entry)     },
        {"dependency.js", std::move(dependency)},
        {"helper.js",     "export {};"         },
    };
    const auto archive = fixture::archive_bytes(fixture::sign_files(key, std::move(payload)));
    const auto result  = check_startup(archive, key.publicKey_, operation());
    REQUIRE_FALSE(result);
    CHECK(result.error().code_ == domain::ErrorCode::Forbidden);
    CHECK(result.error().messageKey_ == "plugin.runtime_import_denied");
}

TEST_CASE("startup awaits thenables without using plugin-controlled Promise.resolve", "[plugin][quickjs]") {
    constexpr auto            kEntry = R"(
        import { answer } from './hel\x70er.js';
        Promise.resolve = () => { throw Error('replaced resolve'); };
        export default {
            initialize() {
                return { then(resolve, reject) {
                    queueMicrotask(() => answer === 42 && '\\0'.length === 2 ? resolve() : reject());
                } };
            }
        };
    )";
    const fixture::FixtureKey key{1};
    fixture::Files            payload{
        {"index.js",  kEntry                     },
        {"helper.js", "export const answer = 42;"}
    };
    const auto archive = fixture::archive_bytes(fixture::sign_files(key, std::move(payload)));
    REQUIRE(check_startup(archive, key.publicKey_, operation()));
}

TEST_CASE("startup reports bounded failures without returning script text", "[plugin][quickjs]") {
    std::string_view script;
    std::string_view expectedKey;
    SECTION("syntax error") {
        script      = "export default {";
        expectedKey = "plugin.runtime_compile_failed";
    }
    SECTION("top-level rejection") {
        script      = "await Promise.reject(Error('private data'));";
        expectedKey = "plugin.runtime_evaluation_failed";
    }
    SECTION("no provider") {
        script      = "export const other = 12;";
        expectedKey = "plugin.runtime_provider_missing";
    }
    SECTION("missing initialize") {
        script      = "export default {};";
        expectedKey = "plugin.runtime_initialize_missing";
    }
    SECTION("async initialize failure") {
        script      = "export default { async initialize() { await 0; throw Error('private data'); } };";
        expectedKey = "plugin.runtime_initialize_failed";
    }
    SECTION("thenable rejects") {
        script = "export default { initialize() { return { then(resolve, reject) { reject('private data'); } }; } };";
        expectedKey = "plugin.runtime_initialize_failed";
    }
    SECTION("thenable never settles") {
        script      = "export default { initialize() { return { then() {} }; } };";
        expectedKey = "plugin.runtime_promise_unsettled";
    }
    SECTION("pending promise with no producer") {
        script      = "export default { initialize() { return new Promise(() => {}); } };";
        expectedKey = "plugin.runtime_promise_unsettled";
    }
    SECTION("infinite loop") {
        script      = "export default { initialize() { for (;;) {} } };";
        expectedKey = "plugin.runtime_interrupt_budget_exceeded";
    }
    SECTION("too many jobs") {
        script      = "export default { async initialize() { while (true) await 0; } };";
        expectedKey = "plugin.runtime_job_budget_exceeded";
    }
    SECTION("detached jobs use the same budget") {
        script      = "export default { initialize() { queueMicrotask(function spin() { queueMicrotask(spin); }); } };";
        expectedKey = "plugin.runtime_job_budget_exceeded";
    }
    SECTION("blocking Atomics.wait is disabled") {
        script = "export default { initialize() { Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0); } };";
        expectedKey = "plugin.runtime_initialize_failed";
    }
    SECTION("script cannot impersonate a heap quota failure") {
        script      = "export default { initialize() { throw Error('out of memory'); } };";
        expectedKey = "plugin.runtime_initialize_failed";
    }
    const fixture::FixtureKey key{1};
    fixture::Files            payload{
        {"index.js", std::string{script}}
    };
    const auto archive = fixture::archive_bytes(fixture::sign_files(key, std::move(payload)));
    const auto context = operation();
    const auto result  = check_startup(archive, key.publicKey_, context);
    REQUIRE_FALSE(result);
    CHECK(result.error().operation_ == context.operationId_);
    CHECK(result.error().code_ == domain::ErrorCode::PluginFailure);
    CHECK(result.error().messageKey_ == expectedKey);
    CHECK(result.error().safeDetails_.empty());
}

TEST_CASE("startup reports heap quota exhaustion even if the plugin handles it", "[plugin][quickjs]") {
    std::string_view script;
    SECTION("module evaluation") {
        script = R"(
            new Uint8Array(80 * 1024 * 1024);
            export default { initialize() {} };
        )";
    }
    SECTION("initializer property lookup") {
        script = R"(
            export default { get initialize() { return 'a'.repeat(80 * 1024 * 1024); } };
        )";
    }
    SECTION("initializer retaining multiple allocations") {
        script = R"(
            export default { initialize() {
                const first = new ArrayBuffer(36 * 1024 * 1024);
                const second = new ArrayBuffer(36 * 1024 * 1024);
                return [first, second];
            } };
        )";
    }
    SECTION("caught buffer growth failure in a detached job") {
        script = R"(
            export default { initialize() {
                queueMicrotask(() => {
                    const limit = 80 * 1024 * 1024;
                    const buffer = new ArrayBuffer(1024, { maxByteLength: limit });
                    try { buffer.resize(limit); } catch {}
                });
            } };
        )";
    }
    const fixture::FixtureKey key{1};
    const auto archive = fixture::archive_bytes(fixture::sign_files(key, {
                                                                             {"index.js", std::string{script}}
    }));
    const auto context = operation();
    const auto result  = check_startup(archive, key.publicKey_, context);
    REQUIRE_FALSE(result);
    CHECK(result.error().code_ == domain::ErrorCode::PluginFailure);
    CHECK(result.error().messageKey_ == "plugin.runtime_heap_budget_exceeded");
    CHECK(result.error().operation_ == context.operationId_);
    CHECK_FALSE(result.error().retryable_);
    CHECK(result.error().safeDetails_.empty());
}

TEST_CASE("startup reuses heap quota after buffer shrink and release", "[plugin][quickjs]") {
    constexpr auto            kEntry = R"(
        export default { initialize() {
            const MiB = 1024 * 1024;
            const buffer = new ArrayBuffer(36 * MiB, { maxByteLength: 40 * MiB });
            new Uint8Array(buffer)[0] = 42;
            buffer.resize(4 * MiB);
            const temporary = new ArrayBuffer(36 * MiB);
            temporary.transfer(0);
            buffer.resize(40 * MiB);
            if (new Uint8Array(buffer)[0] !== 42 || buffer.byteLength !== 40 * MiB || !temporary.detached) {
                throw Error('buffer contents changed');
            }
        } };
    )";
    const fixture::FixtureKey key{1};
    const auto                archive = fixture::archive_bytes(fixture::sign_files(key, {
                                                                                            {"index.js", kEntry}
    }));
    REQUIRE(check_startup(archive, key.publicKey_, operation()));
}

TEST_CASE("startup reports only Promise rejections that remain unhandled", "[plugin][quickjs]") {
    std::string_view entry;
    std::string_view expectedError = "plugin.runtime_unhandled_rejection";
    SECTION("module rejects a detached promise") {
        entry = "void Promise.reject('private data'); export default { initialize() {} };";
    }
    SECTION("detached Promise reaction throws") {
        entry =
            "export default { initialize() { void Promise.resolve().then(() => { throw Error('private data'); }); } };";
    }
    SECTION("catch attached during subsequent microtask") {
        entry = "export default { initialize() { const p = Promise.reject('handled'); queueMicrotask(() => p.catch(() "
                "=> {})); } };";
        expectedError = {};
    }
    SECTION("initialize handles a Promise rejected during module evaluation") {
        entry = "const p = Promise.reject('handled'); export default { initialize() { return p.catch(() => {}); } };";
        expectedError = {};
    }
    SECTION("the tracker has a bounded capacity") {
        entry         = "export default { initialize() { for (let i = 0; i < 300; i++) void Promise.reject(i); } };";
        expectedError = "plugin.runtime_rejection_budget_exceeded";
    }
    const fixture::FixtureKey key{1};
    fixture::Files            payload{
        {"index.js", std::string{entry}}
    };
    const auto archive = fixture::archive_bytes(fixture::sign_files(key, std::move(payload)));
    const auto context = operation();
    const auto result  = check_startup(archive, key.publicKey_, context);
    if (expectedError.empty()) {
        REQUIRE(result);
    } else {
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ == domain::ErrorCode::PluginFailure);
        CHECK(result.error().messageKey_ == expectedError);
        CHECK(result.error().operation_ == context.operationId_);
        CHECK(result.error().safeDetails_.empty());
    }
}

class BlockingWorkerFixture {
public:
    BlockingWorkerFixture() {
        char path[] = "/tmp/toneferry-startup-fixture-XXXXXX";
        REQUIRE(::mkdtemp(path) != nullptr);
        root_ = path;
        blockingWorkerEnvironmentEntry.store(
            std::make_shared<std::string>("TONE_FERRY_STARTUP_TEST_DIRECTORY=" + root_.native()));
    }
    BlockingWorkerFixture(const BlockingWorkerFixture&)            = delete;
    BlockingWorkerFixture& operator=(const BlockingWorkerFixture&) = delete;
    ~BlockingWorkerFixture() {
        rejectSignalFor.store(0);
        blockingWorkerEnvironmentEntry.store({});
        std::error_code ignored;
        std::filesystem::remove_all(root_, ignored);
    }

    [[nodiscard]] pid_t await_entry(domain::SteadyTimePoint deadline) const {
        const auto marker = root_ / "entered";
        while (std::chrono::steady_clock::now() < deadline) {
            std::ifstream file(marker);
            pid_t         pid{};
            if (file >> pid) {
                return pid;
            }
            std::this_thread::sleep_for(2ms);
        }
        return -1;
    }

    void release() const {
        std::ofstream marker(root_ / "release");
        REQUIRE(marker.good());
    }

    void reject_allocation_on_teardown() const {
        std::ofstream marker(root_ / "reject-on-teardown");
        REQUIRE(marker.good());
    }

private:
    std::filesystem::path root_;
};

TEST_CASE("startup checks heap quota after QuickJS teardown", "[plugin][quickjs]") {
    const BlockingWorkerFixture worker;
    const fixture::FixtureKey   key{1};
    const fixture::Files        payload{
        {"index.js", "export default { initialize() {} };"}
    };
    const auto archive = fixture::archive_bytes(fixture::sign_files(key, payload));
    const auto context = operation();
    const auto check   = [&] {
        return runtime::check_official_plugin_startup(TONE_FERRY_QUICKJS_BLOCKING_WORKER_FIXTURE, archive,
                                                      key.publicKey_, context);
    };
    REQUIRE(check());
    worker.reject_allocation_on_teardown();
    const auto result = check();
    REQUIRE_FALSE(result);
    CHECK(result.error().code_ == domain::ErrorCode::PluginFailure);
    CHECK(result.error().messageKey_ == "plugin.runtime_heap_budget_exceeded");
    CHECK(result.error().operation_ == context.operationId_);
    CHECK_FALSE(result.error().retryable_);
    CHECK(result.error().safeDetails_.empty());
}

[[nodiscard]] bool await_reap(pid_t pid) {
    const auto deadline = std::chrono::steady_clock::now() + 1s;
    do {
        siginfo_t info{};
        /* WNOWAIT 只观察退出状态，子进程仍由后台回收器负责回收。 */
        if (::waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOHANG | WNOWAIT) < 0 && errno == ECHILD) {
            return true;
        }
        std::this_thread::sleep_for(2ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
}

TEST_CASE("a signed local provider keeps its worker and state until shutdown", "[plugin][quickjs]") {
    const auto failDispose{GENERATE(false, true)};
    CAPTURE(failDispose);
    const fixture::FixtureKey key{1};
    const std::string_view    script{failDispose ? R"(
        export default { initialize() {}, importLocal() {}, resolvePlayback() {},
            dispose() { throw Error('private provider state'); } };
    )"
                                                 : R"(
        export default {
            async initialize() { this.ready = await Promise.resolve(42); },
            importLocal() {}, resolvePlayback() {},
            async dispose(ctx) {
                await Promise.resolve();
                if (this.ready !== 42 || Object.isExtensible(ctx)) throw Error('wrong provider instance');
                this.ready = 0;
            }
        };
    )"};
    fixture::Files            payload{
        {"index.js", std::string{script}}
    };
    const auto archive{fixture::archive_bytes(fixture::sign_files(key, std::move(payload)))};
    const auto gate{std::make_shared<SpawnGate>()};
    auto       spawned{gate->spawned_.get_future()};
    gate->release_.set_value();
    nextSpawnGate.store(gate);
    auto provider{
        runtime::LocalProviderSession::start(TONE_FERRY_QUICKJS_STARTUP_WORKER, archive, key.publicKey_, operation())};
    nextSpawnGate.store({});
    REQUIRE(provider);
    REQUIRE(spawned.wait_for(1s) == std::future_status::ready);
    const auto pid{spawned.get()};
    REQUIRE(pid > 0);
    siginfo_t info{};
    REQUIRE(::waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOHANG | WNOWAIT) == 0);
    REQUIRE(info.si_pid == 0);

    const auto context{operation()};
    const auto stopped{(*provider)->shutdown(context)};
    REQUIRE(stopped.has_value() == !failDispose);
    if (failDispose) {
        CHECK(stopped.error().code_ == domain::ErrorCode::PluginFailure);
        CHECK(stopped.error().messageKey_ == "plugin.runtime_dispose_failed");
        CHECK(stopped.error().operation_ == context.operationId_);
    }
    const auto repeated{(*provider)->shutdown(operation())};
    REQUIRE(repeated.has_value() == stopped.has_value());
    if (failDispose) {
        CHECK(repeated.error().code_ == stopped.error().code_);
        CHECK(repeated.error().messageKey_ == stopped.error().messageKey_);
        CHECK(repeated.error().operation_ == stopped.error().operation_);
    }
    CHECK(await_reap(pid));
}

TEST_CASE("a local provider session checks its signature and declared methods", "[plugin][quickjs]") {
    enum class Fault { Tampered, MissingMethod, RemovedByInitializer, RejectionFromGetter };
    const auto fault{
        GENERATE(Fault::Tampered, Fault::MissingMethod, Fault::RemovedByInitializer, Fault::RejectionFromGetter)};
    CAPTURE(std::to_underlying(fault));
    const fixture::FixtureKey key{1};
    std::string               script{"export default { initialize() {}, importLocal() {} };"};
    if (fault == Fault::RemovedByInitializer) {
        script =
            "export default { initialize() { delete this.resolvePlayback; }, importLocal() {}, resolvePlayback() {} };";
    } else if (fault == Fault::RejectionFromGetter) {
        script = "export default { initialize() {}, importLocal() {}, get resolvePlayback() {"
                 " Promise.resolve().then(() => { throw Error('private'); }); return () => {}; } };";
    }
    fixture::Files payload{
        {"index.js", std::move(script)}
    };
    auto       files{fixture::sign_files(key, std::move(payload))};
    const bool tamper{fault == Fault::Tampered};
    if (tamper) {
        files.front().second += " x";
    }
    const auto archive{fixture::archive_bytes(files)};
    const auto provider{
        runtime::LocalProviderSession::start(TONE_FERRY_QUICKJS_STARTUP_WORKER, archive, key.publicKey_, operation())};
    REQUIRE_FALSE(provider);
    CHECK(provider.error().code_ == (tamper ? domain::ErrorCode::IntegrityFailure : domain::ErrorCode::PluginFailure));
    const auto expected{tamper                                ? "plugin.package_signature_invalid"
                        : fault == Fault::RejectionFromGetter ? "plugin.runtime_unhandled_rejection"
                                                              : "plugin.runtime_provider_capability_missing"};
    CHECK(provider.error().messageKey_ == expected);
}

TEST_CASE("the signed local file provider shuts down without a dispose hook", "[plugin][quickjs]") {
    std::ifstream source{TONE_FERRY_LOCAL_FILE_PROVIDER_SOURCE, std::ios::binary};
    REQUIRE(source.is_open());
    std::string providerCode{std::istreambuf_iterator<char>{source}, std::istreambuf_iterator<char>{}};
    REQUIRE_FALSE(providerCode.empty());
    const fixture::FixtureKey key{1};
    fixture::Files            payload{
        {"index.js", std::move(providerCode)}
    };
    const auto archive{fixture::archive_bytes(fixture::sign_files(key, std::move(payload)))};
    const auto provider{
        runtime::LocalProviderSession::start(TONE_FERRY_QUICKJS_STARTUP_WORKER, archive, key.publicKey_, operation())};
    REQUIRE(provider);
    REQUIRE((*provider)->shutdown(operation()));
}

TEST_CASE("a local provider session reaps a worker blocked in dispose", "[plugin][quickjs]") {
    using Clock = std::chrono::steady_clock;
    const bool cancel{GENERATE(true, false)};
    CAPTURE(cancel);
    const BlockingWorkerFixture worker;
    const fixture::FixtureKey   key{1};
    fixture::Files              payload{
        {"index.js", "export default { initialize() {}, importLocal() {}, resolvePlayback() {},"
                     " dispose() { blockInNative(); } };"}
    };
    const auto                         archive{fixture::archive_bytes(fixture::sign_files(key, std::move(payload)))};
    std::promise<domain::Result<void>> delivered;
    auto                               result{delivered.get_future()};
    auto                               context{operation()};
    if (!cancel) {
        context.deadline_ = Clock::now() + 2s;
    }
    std::jthread caller{[&] {
        auto provider{runtime::LocalProviderSession::start(TONE_FERRY_QUICKJS_BLOCKING_WORKER_FIXTURE, archive,
                                                           key.publicKey_, operation())};
        delivered.set_value(provider ? (*provider)->shutdown(context) : std::unexpected(provider.error()));
    }};
    const auto   pid{worker.await_entry(std::min(context.deadline_, Clock::now() + 3s))};
    REQUIRE(pid > 0);
    if (cancel) {
        context.cancellation_.cancel();
    }
    const auto waitUntil{cancel ? Clock::now() + 1s : context.deadline_ + 1s};
    REQUIRE(result.wait_until(waitUntil) == std::future_status::ready);
    const auto stopped{result.get()};
    REQUIRE_FALSE(stopped);
    CHECK(stopped.error().code_ == (cancel ? domain::ErrorCode::Cancelled : domain::ErrorCode::DeadlineExceeded));
    CHECK(stopped.error().operation_ == context.operationId_);
    CHECK(await_reap(pid));
}

TEST_CASE("startup stops waiting while initialize is blocked in a native JS call", "[plugin][quickjs]") {
    using Clock             = std::chrono::steady_clock;
    const auto cancel       = GENERATE(false, true);
    const auto rejectSignal = GENERATE(false, true);
    CAPTURE(cancel, rejectSignal);
    BlockingWorkerFixture     blockingWorker;
    const fixture::FixtureKey key{1};
    constexpr auto            kEntry = "export default { initialize() { blockInNative(); } };";
    const fixture::Files      payload{
        {"index.js", kEntry}
    };
    const auto archive = fixture::archive_bytes(fixture::sign_files(key, payload));
    auto       context = operation();
    if (!cancel) {
        context.deadline_ = Clock::now() + 1s;
    }

    std::promise<domain::Result<void>> delivered;
    auto                               result = delivered.get_future();
    std::jthread                       caller{[&] {
        delivered.set_value(runtime::check_official_plugin_startup(TONE_FERRY_QUICKJS_BLOCKING_WORKER_FIXTURE, archive,
                                                                   key.publicKey_, context));
    }};
    /* 等待 JS 进入原生回调的握手信号，确保测试从实际阻塞点触发关停。 */
    const auto pid = blockingWorker.await_entry(std::min(context.deadline_, Clock::now() + 1s));
    REQUIRE(pid > 0);
    if (rejectSignal) {
        rejectSignalFor.store(pid);
    }
    REQUIRE(Clock::now() < context.deadline_);
    auto latestReturn = context.deadline_ + 350ms;
    if (cancel) {
        context.cancellation_.cancel();
        latestReturn = Clock::now() + 350ms;
    }
    REQUIRE(result.wait_until(latestReturn) == std::future_status::ready);
    const auto status = result.get();
    caller.join(); /* 调用线程退出后，监督器仍须持有子进程。 */
    REQUIRE_FALSE(status);
    CHECK(status.error().code_ == (cancel ? domain::ErrorCode::Cancelled : domain::ErrorCode::DeadlineExceeded));
    CHECK(status.error().operation_ == context.operationId_);
    if (rejectSignal) {
        const auto cleanup = status.error().safeDetails_.find("workerCleanup");
        REQUIRE(cleanup != status.error().safeDetails_.end());
        CHECK(cleanup->second == "signal_failed");
        siginfo_t info{};
        REQUIRE(::waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOHANG | WNOWAIT) == 0);
        CHECK(info.si_pid == 0); /* 调用返回时，Worker 应仍阻塞在原生回调内。 */
        blockingWorker.release();
    }
    CHECK(await_reap(pid));
}

TEST_CASE("startup returns before a stalled spawn completes", "[plugin][quickjs]") {
    using Clock       = std::chrono::steady_clock;
    const auto cancel = GENERATE(false, true);
    CAPTURE(cancel);
    const fixture::FixtureKey key{1};
    const fixture::Files      payload{
        {"index.js", "export default { initialize() {} };"}
    };
    const auto                         archive = fixture::archive_bytes(fixture::sign_files(key, payload));
    auto                               context = operation();
    auto                               gate    = std::make_shared<SpawnGate>();
    auto                               entered = gate->enteredWithEmptyEnvironment_.get_future();
    auto                               spawned = gate->spawned_.get_future();
    std::promise<domain::Result<void>> delivered;
    auto                               result = delivered.get_future();
    if (!cancel) {
        context.deadline_ = Clock::now() + 1s;
    }
    nextSpawnGate.store(gate);
    const std::jthread caller{[&] { delivered.set_value(check_startup(archive, key.publicKey_, context)); }};
    const auto         entryStatus = entered.wait_until(std::min(context.deadline_, Clock::now() + 1s));
    nextSpawnGate.store({});
    REQUIRE(entryStatus == std::future_status::ready);
    CHECK(entered.get());
    REQUIRE(Clock::now() < context.deadline_);
    auto latestReturn = context.deadline_ + 350ms;
    if (cancel) {
        context.cancellation_.cancel();
        latestReturn = Clock::now() + 350ms;
    }
    REQUIRE(result.wait_until(latestReturn) == std::future_status::ready);
    const auto status = result.get();
    REQUIRE_FALSE(status);
    CHECK(status.error().operation_ == context.operationId_);
    CHECK(status.error().code_ == (cancel ? domain::ErrorCode::Cancelled : domain::ErrorCode::DeadlineExceeded));
    const auto cleanup = status.error().safeDetails_.find("workerCleanup");
    REQUIRE(cleanup != status.error().safeDetails_.end());
    CHECK(cleanup->second == "pending_launch");
    CHECK(spawned.wait_for(0ms) == std::future_status::timeout);

    /* 另一个请求应能启动 Worker，即使上一次放弃的 spawn 仍在阻塞。 */
    auto unrelated      = operation();
    unrelated.deadline_ = Clock::now() + 500ms;
    CHECK(check_startup(archive, key.publicKey_, unrelated));

    gate->release_.set_value();
    REQUIRE(spawned.wait_for(1s) == std::future_status::ready);
    const auto pid = spawned.get();
    REQUIRE(pid > 0);
    CHECK(await_reap(pid));
}

TEST_CASE("abandoned spawns keep their supervision slots until cleanup", "[plugin][quickjs]") {
    constexpr std::size_t                             kCapacity = 8;
    std::array<std::shared_ptr<SpawnGate>, kCapacity> stalled;
    const fixture::FixtureKey                         key{1};
    const auto                                        archive = fixture::archive_bytes(fixture::signed_files(key));
    for (auto& gate : stalled) {
        gate                                       = std::make_shared<SpawnGate>();
        auto                               entered = gate->enteredWithEmptyEnvironment_.get_future();
        auto                               context = operation();
        std::promise<domain::Result<void>> delivered;
        auto                               result = delivered.get_future();
        nextSpawnGate.store(gate);
        const std::jthread caller{[&] { delivered.set_value(check_startup(archive, key.publicKey_, context)); }};
        const auto         entryStatus = entered.wait_for(1s);
        nextSpawnGate.store({});
        context.cancellation_.cancel();
        REQUIRE(entryStatus == std::future_status::ready);
        CHECK(entered.get());
        REQUIRE(result.wait_for(350ms) == std::future_status::ready);
        const auto status = result.get();
        REQUIRE_FALSE(status);
        CHECK(status.error().code_ == domain::ErrorCode::Cancelled);
    }

    const auto overflow = check_startup(archive, key.publicKey_, operation());
    for (const auto& gate : stalled) {
        gate->release_.set_value();
    }
    for (const auto& gate : stalled) {
        auto spawned = gate->spawned_.get_future();
        REQUIRE(spawned.wait_for(1s) == std::future_status::ready);
        const auto pid = spawned.get();
        REQUIRE(pid > 0);
        CHECK(await_reap(pid));
    }
    REQUIRE_FALSE(overflow);
    CHECK(overflow.error().code_ == domain::ErrorCode::Busy);
}

TEST_CASE("startup transfers multi-chunk signed archives to the worker", "[plugin][quickjs]") {
    const fixture::FixtureKey key{1};
    constexpr std::size_t     kLargeResourceSize = 1024 * 1024;
    fixture::Files            payload{
        {"index.js", "export default { initialize() {} };"},
        {"resources/large.bin", std::string(kLargeResourceSize, 'x')},
    };
    const auto archive = fixture::archive_bytes(fixture::sign_files(key, std::move(payload)));
    REQUIRE(check_startup(archive, key.publicKey_, operation()));
}

TEST_CASE("startup fails closed without a working trusted executable", "[plugin][quickjs]") {
    const fixture::FixtureKey key{1};
    const fixture::Files      payload{
        {"index.js", "export default { initialize() {} };"}
    };
    const auto archive = fixture::archive_bytes(fixture::sign_files(key, payload));
    const auto context = operation();
    SECTION("never searches PATH") {
        const auto result = runtime::check_official_plugin_startup("toneferry_quickjs_startup_worker", archive,
                                                                   key.publicKey_, context);
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ == domain::ErrorCode::InvalidArgument);
    }
    SECTION("helper exits without sending a reply") {
        const auto result = runtime::check_official_plugin_startup("/bin/false", archive, key.publicKey_, context);
        REQUIRE_FALSE(result);
        CHECK(result.error().messageKey_ == "plugin.runtime_worker_failed");
    }
}

TEST_CASE("startup observes preflight cancellation and deadline", "[plugin][quickjs]") {
    auto context      = operation();
    auto expectedCode = domain::ErrorCode::DeadlineExceeded;
    SECTION("expired") { context.deadline_ = domain::SteadyTimePoint::min(); }
    SECTION("cancelled even if also expired") {
        context.deadline_ = domain::SteadyTimePoint::min();
        context.cancellation_.cancel();
        expectedCode = domain::ErrorCode::Cancelled;
    }
    const auto result = check_startup({}, std::nullopt, context);
    REQUIRE_FALSE(result);
    CHECK(result.error().code_ == expectedCode);
}

} /* namespace */
