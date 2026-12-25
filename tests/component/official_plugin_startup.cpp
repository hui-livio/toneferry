#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cerrno>
#include <csignal>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>

#if defined(TONE_FERRY_TEST_QT_DEVICE)
#include <QCoreApplication>
#endif

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;
import ToneFerry.Platform.Arch.LocalFileHost;
#if defined(TONE_FERRY_TEST_QT_DEVICE)
import ToneFerry.Platform.Arch.QtAudioOutput;
#endif
#if defined(TONE_FERRY_TEST_LOCAL_FLAC)
import ToneFerry.Platform.FFmpeg.LocalFlacDecoder;
import ToneFerry.Test.MockAudioOutput;
#endif
import ToneFerry.Platform.QuickJS;
import ToneFerry.Test.OfficialPluginFixture;

namespace
{
std::atomic<pid_t> rejectSignalFor{0};

struct SpawnGate
{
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
                                  const posix_spawnattr_t* attributes, char* const* argv, char* const* envp)
{
    const auto gate = nextSpawnGate.exchange({});
    if (gate)
    {
        gate->enteredWithEmptyEnvironment_.set_value(envp != nullptr && envp[0] == nullptr);
        /* 模拟执行前动作阻塞 posix_spawn()，使其暂时无法返回 PID。 */
        if (gate->release_.get_future().wait_for(std::chrono::seconds{3}) != std::future_status::ready)
        {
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
    if (gate)
    {
        gate->spawned_.set_value(result == 0 ? *pid : -1);
    }
    return result;
}

extern "C" int __real_kill(pid_t pid, int signal);

extern "C" int __wrap_kill(pid_t pid, int signal)
{
    if (signal == SIGKILL && pid > 0 && pid == rejectSignalFor.load())
    {
        errno = EPERM;
        return -1;
    }
    return __real_kill(pid, signal);
}

namespace
{

namespace app     = tone_ferry::core::application;
namespace audio   = tone_ferry::core::audio;
namespace arch    = tone_ferry::platform::arch;
namespace domain  = tone_ferry::core::domain;
namespace runtime = tone_ferry::platform::quickjs;
namespace fixture = tone_ferry::test::official_plugin;
using namespace std::chrono_literals;

class SessionMediaHost final : public fixture::plugin::LocalMediaHost
{
public:
    explicit SessionMediaHost(Clock clock = domain::SteadyTimePoint::clock::now)
        : LocalMediaHost(std::move(clock), fixture::plugin::LocalMediaCapabilityStore{5min, 5min, 64, 1})
    {
    }

    const domain::LocalAssetId asset_{domain::Uuid::random_v4()};
    unsigned                   descriptions_{};
    unsigned                   opens_{};
    bool                       revoked_{};
    bool                       identityChanged_{};

private:
    domain::Result<fixture::plugin::LocalMediaDescription>
    do_prepare_authorization(const fixture::plugin::LocalFileSelection&, const domain::OperationContext&) override
    {
        return fixture::plugin::LocalMediaDescription{
            .asset_ = asset_, .displayName_ = "Local.flac", .mediaType_ = "audio/flac", .sizeBytes_ = 8};
    }

    domain::Result<void> do_activate_authorization(domain::LocalAssetId, const domain::OperationContext&) override
    {
        return {};
    }

    domain::Result<void> do_rollback_authorize(const fixture::plugin::LocalMediaDescription&,
                                               const domain::OperationContext&) override
    {
        return {};
    }

    domain::Result<void> do_check_authorization(domain::LocalAssetId, const domain::OperationContext&) override
    {
        return {};
    }

    domain::Result<fixture::plugin::LocalMediaDescription> do_describe(domain::LocalAssetId,
                                                                       const domain::OperationContext&) override
    {
        ++descriptions_;
        if (identityChanged_)
        {
            return std::unexpected(domain::ServiceError{.code_        = domain::ErrorCode::IntegrityFailure,
                                                        .messageKey_  = "test.file_identity_changed",
                                                        .safeDetails_ = {}});
        }
        return fixture::plugin::LocalMediaDescription{
            .asset_ = asset_, .displayName_ = "Local.flac", .mediaType_ = "audio/flac", .sizeBytes_ = 8};
    }

    domain::Result<ByteStream> do_open_stream(domain::LocalAssetId, const domain::OperationContext&) override
    {
        ++opens_;
        return std::unexpected(domain::ServiceError{
            .code_ = domain::ErrorCode::StreamOpenFailed, .messageKey_ = "test.no_file", .safeDetails_ = {}});
    }

    domain::Result<void> do_persist_revocation(domain::LocalAssetId, const domain::OperationContext&) override
    {
        revoked_ = true;
        return {};
    }

    domain::Result<bool> do_is_revocation_persisted(domain::LocalAssetId, const domain::OperationContext&) override
    {
        return revoked_;
    }

    domain::Result<void> do_cleanup_revoked_asset(domain::LocalAssetId, const domain::OperationContext&) override
    {
        return {};
    }
};

[[nodiscard]] domain::OperationContext operation(std::chrono::seconds budget = 10s)
{
    return {.operationId_ = domain::OperationId{domain::Uuid::random_v4()},
            .deadline_    = std::chrono::steady_clock::now() + budget,
            .cancellation_{},
            .retryBudget_{}};
}

class TemporaryDirectory
{
public:
    TemporaryDirectory()
    {
        char path[] = "/tmp/toneferry-local-file-XXXXXX";
        REQUIRE(::mkdtemp(path) != nullptr);
        path_ = path;
    }

    ~TemporaryDirectory()
    {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }

    TemporaryDirectory(const TemporaryDirectory&)            = delete;
    TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;
    std::filesystem::path path_;
};

void write_file(const std::filesystem::path& path, std::string_view bytes)
{
    std::ofstream out{path, std::ios::binary};
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();
    REQUIRE(out.good());
}

struct ProviderServices final : app::ICompositionServices
{
    std::vector<std::byte>                         archive_;
    fixture::plugin::Ed25519PublicKey              key_;
    std::unique_ptr<runtime::LocalProviderSession> session_{};
    std::thread::id                                startedOn_{};
    std::thread::id                                stoppedOn_{};
    unsigned                                       stops_{};

    ProviderServices(std::vector<std::byte> archive, fixture::plugin::Ed25519PublicKey key)
        : archive_{std::move(archive)}, key_{key}
    {
    }

    app::Status open_storage() override
    {
        return {};
    }

    app::Status start_plugin_worker() override
    {
        startedOn_ = std::this_thread::get_id();
        auto started{
            runtime::LocalProviderSession::start(TONE_FERRY_QUICKJS_STARTUP_WORKER, archive_, key_, operation())};
        if (!started)
        {
            return std::unexpected(std::move(started.error()));
        }
        session_ = std::move(*started);
        return {};
    }

    app::Status stop_plugin_worker(domain::SteadyTimePoint deadline) override
    {
        stoppedOn_ = std::this_thread::get_id();
        ++stops_;
        auto session{std::move(session_)};
        if (!session)
        {
            return {};
        }
        auto context{operation()};
        context.deadline_ = deadline;
        return session->shutdown(context);
    }

    void notify_closing() noexcept override
    {
    }

    app::Status quiesce_work(domain::SteadyTimePoint) noexcept override
    {
        return {};
    }

    domain::Result<app::PlaybackCheckpoint> capture_playback_state(const domain::Result<audio::OutputTiming>&,
                                                                   domain::SteadyTimePoint) override
    {
        return app::PlaybackCheckpoint{};
    }

    app::Status save_playback_state(app::PlaybackCheckpoint, domain::SteadyTimePoint) override
    {
        return {};
    }

    app::Status checkpoint_storage(domain::SteadyTimePoint) override
    {
        return {};
    }

    void close_storage() noexcept override
    {
    }

    void release_platform() noexcept override
    {
    }
};

[[nodiscard]] domain::Result<void> check_startup(std::span<const std::byte>                              archive,
                                                 const std::optional<fixture::plugin::Ed25519PublicKey>& key,
                                                 const domain::OperationContext&                         context)
{
    return runtime::check_official_plugin_startup(TONE_FERRY_QUICKJS_STARTUP_WORKER, archive, key, context);
}

TEST_CASE("signed entry and bundle modules initialize to completion", "[plugin][quickjs]")
{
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

TEST_CASE("signed local provider uses only scoped media references for import and playback", "[plugin][quickjs]")
{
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

TEST_CASE("startup rejects unverified or incompatible packages before compiling JS", "[plugin][quickjs]")
{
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
    SECTION("tampered code")
    {
        tamper      = true;
        expectedKey = "plugin.package_signature_invalid";
    }
    SECTION("missing trusted key")
    {
        pinned      = false;
        expectedKey = "plugin.official_key_unconfigured";
    }
    SECTION("valid signature but wrong declared runtime")
    {
        const std::string_view oldVersion{"0.18.0"};
        raw.replace(raw.find(oldVersion), oldVersion.size(), "0.18.1");
        canonical.replace(canonical.find(oldVersion), oldVersion.size(), "0.18.1");
        expectedCode = domain::ErrorCode::Unsupported;
        expectedKey  = "plugin.load_package_runtime_incompatible";
    }
    auto files = fixture::sign_files(key, std::move(payload), {.raw_ = raw, .canonical_ = canonical});
    if (tamper)
    {
        files.front().second += " x";
    }
    const std::optional pin    = pinned ? std::optional{key.publicKey_} : std::nullopt;
    const auto          result = check_startup(fixture::archive_bytes(files), pin, operation());
    REQUIRE_FALSE(result);
    CHECK(result.error().code_ == expectedCode);
    CHECK(result.error().messageKey_ == expectedKey);
}

TEST_CASE("startup denies non-bundle imports and dynamic imports", "[plugin][quickjs]")
{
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

TEST_CASE("startup treats an empty static import-attribute clause as no attributes", "[plugin][quickjs]")
{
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

TEST_CASE("startup rejects ambiguous NUL module names before QuickJS resolves them", "[plugin][quickjs]")
{
    using namespace std::string_view_literals;
    const std::string_view moduleName =
        GENERATE("./helper.js\0suffix"sv, R"(./helper.js\0suffix)"sv, R"(./helper.js\x00suffix)"sv,
                 R"(./helper.js\u0000suffix)"sv, R"(./helper.js\u{000000}suffix)"sv);
    std::string source      = "import '";
    source                 += moduleName;
    source                 += "'; export default { initialize() {} };";
    std::string entry       = source;
    std::string dependency  = "export {};";
    SECTION("entry")
    {
    }
    SECTION("dependency")
    {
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

TEST_CASE("startup awaits thenables without using plugin-controlled Promise.resolve", "[plugin][quickjs]")
{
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

TEST_CASE("startup reports bounded failures without returning script text", "[plugin][quickjs]")
{
    std::string_view script;
    std::string_view expectedKey;
    SECTION("syntax error")
    {
        script      = "export default {";
        expectedKey = "plugin.runtime_compile_failed";
    }
    SECTION("top-level rejection")
    {
        script      = "await Promise.reject(Error('private data'));";
        expectedKey = "plugin.runtime_evaluation_failed";
    }
    SECTION("no provider")
    {
        script      = "export const other = 12;";
        expectedKey = "plugin.runtime_provider_missing";
    }
    SECTION("missing initialize")
    {
        script      = "export default {};";
        expectedKey = "plugin.runtime_initialize_missing";
    }
    SECTION("async initialize failure")
    {
        script      = "export default { async initialize() { await 0; throw Error('private data'); } };";
        expectedKey = "plugin.runtime_initialize_failed";
    }
    SECTION("thenable rejects")
    {
        script = "export default { initialize() { return { then(resolve, reject) { reject('private data'); } }; } };";
        expectedKey = "plugin.runtime_initialize_failed";
    }
    SECTION("thenable never settles")
    {
        script      = "export default { initialize() { return { then() {} }; } };";
        expectedKey = "plugin.runtime_promise_unsettled";
    }
    SECTION("pending promise with no producer")
    {
        script      = "export default { initialize() { return new Promise(() => {}); } };";
        expectedKey = "plugin.runtime_promise_unsettled";
    }
    SECTION("infinite loop")
    {
        script      = "export default { initialize() { for (;;) {} } };";
        expectedKey = "plugin.runtime_interrupt_budget_exceeded";
    }
    SECTION("too many jobs")
    {
        script      = "export default { async initialize() { while (true) await 0; } };";
        expectedKey = "plugin.runtime_job_budget_exceeded";
    }
    SECTION("detached jobs use the same budget")
    {
        script      = "export default { initialize() { queueMicrotask(function spin() { queueMicrotask(spin); }); } };";
        expectedKey = "plugin.runtime_job_budget_exceeded";
    }
    SECTION("blocking Atomics.wait is disabled")
    {
        script = "export default { initialize() { Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0); } };";
        expectedKey = "plugin.runtime_initialize_failed";
    }
    SECTION("script cannot impersonate a heap quota failure")
    {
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

TEST_CASE("startup reports heap quota exhaustion even if the plugin handles it", "[plugin][quickjs]")
{
    std::string_view script;
    SECTION("module evaluation")
    {
        script = R"(
            new Uint8Array(80 * 1024 * 1024);
            export default { initialize() {} };
        )";
    }
    SECTION("initializer property lookup")
    {
        script = R"(
            export default { get initialize() { return 'a'.repeat(80 * 1024 * 1024); } };
        )";
    }
    SECTION("initializer retaining multiple allocations")
    {
        script = R"(
            export default { initialize() {
                const first = new ArrayBuffer(36 * 1024 * 1024);
                const second = new ArrayBuffer(36 * 1024 * 1024);
                return [first, second];
            } };
        )";
    }
    SECTION("caught buffer growth failure in a detached job")
    {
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

TEST_CASE("startup reuses heap quota after buffer shrink and release", "[plugin][quickjs]")
{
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

TEST_CASE("startup reports only Promise rejections that remain unhandled", "[plugin][quickjs]")
{
    std::string_view entry;
    std::string_view expectedError = "plugin.runtime_unhandled_rejection";
    SECTION("module rejects a detached promise")
    {
        entry = "void Promise.reject('private data'); export default { initialize() {} };";
    }
    SECTION("detached Promise reaction throws")
    {
        entry =
            "export default { initialize() { void Promise.resolve().then(() => { throw Error('private data'); }); } };";
    }
    SECTION("catch attached during subsequent microtask")
    {
        entry = "export default { initialize() { const p = Promise.reject('handled'); queueMicrotask(() => p.catch(() "
                "=> {})); } };";
        expectedError = {};
    }
    SECTION("initialize handles a Promise rejected during module evaluation")
    {
        entry = "const p = Promise.reject('handled'); export default { initialize() { return p.catch(() => {}); } };";
        expectedError = {};
    }
    SECTION("the tracker has a bounded capacity")
    {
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
    if (expectedError.empty())
    {
        REQUIRE(result);
    }
    else
    {
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ == domain::ErrorCode::PluginFailure);
        CHECK(result.error().messageKey_ == expectedError);
        CHECK(result.error().operation_ == context.operationId_);
        CHECK(result.error().safeDetails_.empty());
    }
}

class BlockingWorkerFixture
{
public:
    BlockingWorkerFixture()
    {
        char path[] = "/tmp/toneferry-startup-fixture-XXXXXX";
        REQUIRE(::mkdtemp(path) != nullptr);
        root_ = path;
        blockingWorkerEnvironmentEntry.store(
            std::make_shared<std::string>("TONE_FERRY_STARTUP_TEST_DIRECTORY=" + root_.native()));
    }

    BlockingWorkerFixture(const BlockingWorkerFixture&)            = delete;
    BlockingWorkerFixture& operator=(const BlockingWorkerFixture&) = delete;

    ~BlockingWorkerFixture()
    {
        rejectSignalFor.store(0);
        blockingWorkerEnvironmentEntry.store({});
        std::error_code ignored;
        std::filesystem::remove_all(root_, ignored);
    }

    [[nodiscard]] pid_t await_entry(domain::SteadyTimePoint deadline) const
    {
        const auto marker = root_ / "entered";
        while (std::chrono::steady_clock::now() < deadline)
        {
            std::ifstream file(marker);
            pid_t         pid{};
            if (file >> pid)
            {
                return pid;
            }
            std::this_thread::sleep_for(2ms);
        }
        return -1;
    }

    void release() const
    {
        std::ofstream marker(root_ / "release");
        REQUIRE(marker.good());
    }

    void reject_allocation_on_teardown() const
    {
        std::ofstream marker(root_ / "reject-on-teardown");
        REQUIRE(marker.good());
    }

private:
    std::filesystem::path root_;
};

TEST_CASE("startup checks heap quota after QuickJS teardown", "[plugin][quickjs]")
{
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

[[nodiscard]] bool await_reap(pid_t pid)
{
    const auto deadline = std::chrono::steady_clock::now() + 1s;
    do
    {
        siginfo_t info{};
        /* WNOWAIT 只观察退出状态，子进程仍由后台回收器负责回收。 */
        if (::waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOHANG | WNOWAIT) < 0 && errno == ECHILD)
        {
            return true;
        }
        std::this_thread::sleep_for(2ms);
    }
    while (std::chrono::steady_clock::now() < deadline);
    return false;
}

TEST_CASE("a signed local provider keeps its worker and state until shutdown", "[plugin][quickjs]")
{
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
    if (failDispose)
    {
        CHECK(stopped.error().code_ == domain::ErrorCode::PluginFailure);
        CHECK(stopped.error().messageKey_ == "plugin.runtime_dispose_failed");
        CHECK(stopped.error().operation_ == context.operationId_);
    }
    const auto repeated{(*provider)->shutdown(operation())};
    REQUIRE(repeated.has_value() == stopped.has_value());
    if (failDispose)
    {
        CHECK(repeated.error().code_ == stopped.error().code_);
        CHECK(repeated.error().messageKey_ == stopped.error().messageKey_);
        CHECK(repeated.error().operation_ == stopped.error().operation_);
    }
    CHECK(await_reap(pid));
}

TEST_CASE("a local provider session checks its signature and declared methods", "[plugin][quickjs]")
{
    enum class Fault
    {
        Tampered,
        MissingMethod,
        MissingLyrics,
        MissingImport,
        RemovedByInitializer,
        RejectionFromGetter
    };
    const auto fault{GENERATE(Fault::Tampered, Fault::MissingMethod, Fault::MissingLyrics, Fault::MissingImport,
                              Fault::RemovedByInitializer, Fault::RejectionFromGetter)};
    CAPTURE(std::to_underlying(fault));
    const fixture::FixtureKey key{1};
    std::string               script{"export default { initialize() {}, importLocal() {} };"};
    if (fault == Fault::MissingLyrics)
    {
        script = "export default { initialize() {}, importLocal() {}, resolvePlayback() {} };";
    }
    else if (fault == Fault::MissingImport)
    {
        script = "export default { initialize() {}, resolvePlayback() {} };";
    }
    else if (fault == Fault::RemovedByInitializer)
    {
        script =
            "export default { initialize() { delete this.resolvePlayback; }, importLocal() {}, resolvePlayback() {} };";
    }
    else if (fault == Fault::RejectionFromGetter)
    {
        script = "export default { initialize() {}, importLocal() {}, get resolvePlayback() {"
                 " Promise.resolve().then(() => { throw Error('private'); }); return () => {}; } };";
    }
    fixture::Files payload{
        {"index.js", std::move(script)}
    };
    auto       files{fault == Fault::MissingLyrics ? fixture::sign_lyrics_files(key, std::move(payload))
                                                   : fixture::sign_files(key, std::move(payload))};
    const bool tamper{fault == Fault::Tampered};
    if (tamper)
    {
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

TEST_CASE("official worker refuses invalid signed local manifests before initialization", "[plugin][quickjs][a1]")
{
    const fixture::FixtureKey key{1};
    std::string               raw{fixture::kManifest};
    std::string               canonical{fixture::kCanonicalManifest};
    const auto                replaceField{[&](std::string_view field, std::string_view value) {
        for (auto* document : {&raw, &canonical})
        {
            document->replace(document->find(field), field.size(), value);
        }
    }};
    auto                      code{domain::ErrorCode::IntegrityFailure};
    std::string_view          expected{"plugin.package_official_capabilities_invalid"};
    SECTION("import alone cannot play")
    {
        replaceField(R"(,"playback")", "");
    }
    SECTION("an implemented search method still lacks session dispatch")
    {
        replaceField(R"("playback")", R"("playback","search")");
    }
    SECTION("account access")
    {
        replaceField(R"("localMedia":true)",
                     R"("account":{"profile":true,"refresh":false,"signing":false},"localMedia":true)");
        expected = "plugin.package_official_scope_invalid";
    }
    SECTION("unsupported host version")
    {
        replaceField(R"("host":"1.0")", R"("host":"1.1")");
        code     = domain::ErrorCode::Unsupported;
        expected = "plugin.load_host_api_incompatible";
    }
    fixture::Files payload{
        {"index.js", "export default { initialize() {}, importLocal() {}, resolvePlayback() {}, search() {} };"}
    };
    const auto archive{fixture::archive_bytes(fixture::sign_files(key, std::move(payload), {raw, canonical}))};
    const auto provider{
        runtime::LocalProviderSession::start(TONE_FERRY_QUICKJS_STARTUP_WORKER, archive, key.publicKey_, operation())};
    REQUIRE_FALSE(provider);
    CHECK(provider.error().code_ == code);
    CHECK(provider.error().messageKey_ == expected);
}

TEST_CASE("the signed local file provider completes its lifecycle hooks", "[plugin][quickjs]")
{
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

TEST_CASE("local provider session calls the host with operation-scoped capabilities", "[plugin][quickjs]")
{
    std::ifstream source{TONE_FERRY_LOCAL_FILE_PROVIDER_SOURCE, std::ios::binary};
    REQUIRE(source.is_open());
    const std::string         code{std::istreambuf_iterator<char>{source}, std::istreambuf_iterator<char>{}};
    const fixture::FixtureKey key{1};
    fixture::Files            payload{
        {"index.js", code}
    };
    const auto archive{fixture::archive_bytes(fixture::sign_files(key, std::move(payload)))};
    auto       context{operation()};
    context.provider_           = domain::ProviderId{std::string{fixture::plugin::kOfficialLocalPluginId}};
    context.playbackSessionId_  = domain::PlaybackSessionId{domain::Uuid::random_v4()};
    context.playbackGeneration_ = 1;
    SessionMediaHost host;
    const auto       grant{host.authorize({.path_ = "test.flac", .displayName_ = "Local.flac"}, context)};
    REQUIRE(grant);
    const auto session{
        runtime::LocalProviderSession::start(TONE_FERRY_QUICKJS_STARTUP_WORKER, archive, key.publicKey_, operation())};
    REQUIRE(session);
    const auto imported{(*session)->import_local(host, grant->assetRef_, context)};
    REQUIRE(imported);
    CHECK(imported->asset_ == host.asset_);
    CHECK(imported->displayName_ == "Local.flac");
    CHECK(host.descriptions_ == 1);

    auto playbackContext{context};
    playbackContext.operationId_ = domain::OperationId{domain::Uuid::random_v4()};
    const auto stale{(*session)->resolve_playback(host, grant->assetRef_, playbackContext)};
    REQUIRE_FALSE(stale);
    CHECK(stale.error().code_ == domain::ErrorCode::Forbidden);
    const auto fresh{host.reissue_asset_ref(host.asset_, playbackContext)};
    REQUIRE(fresh);
    auto other{playbackContext};
    other.provider_ = domain::ProviderId{"fixture.other"};
    const auto foreign{(*session)->resolve_playback(host, *fresh, other)};
    REQUIRE_FALSE(foreign);
    CHECK(foreign.error().code_ == domain::ErrorCode::Forbidden);
    const auto playback{(*session)->resolve_playback(host, *fresh, playbackContext)};
    REQUIRE(playback);
    CHECK(host.opens_ == 0);
    CHECK_FALSE(host.open_stream(*playback, playbackContext));
    CHECK(host.opens_ == 1);

    REQUIRE(host.revoke(grant->assetRef_, context));
    const auto revoked{(*session)->import_local(host, grant->assetRef_, context)};
    REQUIRE_FALSE(revoked);
    CHECK(revoked.error().operation_ == context.operationId_);
    CHECK(host.descriptions_ == 1);
    CHECK_FALSE(host.open_stream(*playback, playbackContext));
    CHECK(host.opens_ == 1);
    REQUIRE((*session)->shutdown(operation()));
}

TEST_CASE("a playback reference keeps the playback operation deadline after provider resolution", "[plugin][quickjs]")
{
    using Clock = domain::SteadyTimePoint::clock;
    constexpr auto            kProvider{R"(
        export default {
            initialize() {},
            importLocal() {},
            async resolvePlayback(ctx, { assetRef }) {
                const result = await ctx.localMedia.createPlaybackRef(assetRef);
                if (!result.ok) return result;
                return { ok: true, value: { kind: "local", playbackRef: result.value } };
            }
        };
    )"};
    const fixture::FixtureKey key{1};
    const auto                archive{
        fixture::archive_bytes(fixture::sign_files(key, {{"index.js", kProvider}}
         ))
    };
    const auto session{
        runtime::LocalProviderSession::start(TONE_FERRY_QUICKJS_STARTUP_WORKER, archive, key.publicKey_, operation())};
    REQUIRE(session);
    const auto       now{Clock::now()};
    auto             hostNow{now};
    SessionMediaHost host{[&]() noexcept { return hostNow; }};
    auto             context{operation()};
    context.deadline_           = now + 30s;
    context.provider_           = domain::ProviderId{std::string{fixture::plugin::kOfficialLocalPluginId}};
    context.playbackSessionId_  = domain::PlaybackSessionId{domain::Uuid::random_v4()};
    context.playbackGeneration_ = 1;
    const auto grant{host.authorize({.path_ = "test.flac", .displayName_ = "Local.flac"}, context)};
    REQUIRE(grant);
    const auto playback{(*session)->resolve_playback(host, grant->assetRef_, context)};
    REQUIRE(playback);

    hostNow = now + 20s;
    const auto opened{host.open_stream(*playback, context)};
    REQUIRE_FALSE(opened);
    CHECK(opened.error().code_ == domain::ErrorCode::StreamOpenFailed);
    CHECK(host.opens_ == 1);

    hostNow = context.deadline_;
    auto later{context};
    later.deadline_ += 30s;
    const auto expired{host.open_stream(*playback, later)};
    REQUIRE_FALSE(expired);
    CHECK(expired.error().code_ == domain::ErrorCode::DeadlineExceeded);
    CHECK(expired.error().messageKey_ == "local_media.reference_expired");
    CHECK(host.opens_ == 1);
    REQUIRE((*session)->shutdown(operation()));
}

TEST_CASE("local provider receives the stable code for a file identity failure", "[plugin][quickjs]")
{
    constexpr auto            kProvider{R"(
        export default {
            initialize() {},
            async importLocal(ctx, { assetRef }) {
                const result = await ctx.localMedia.describe(assetRef);
                if (!result.ok) {
                    if (result.error.code !== "integrity_failure") throw Error("unexpected Host error");
                    return result;
                }
                return { ok: true, value: { stableId: result.value.asset, title: result.value.displayName } };
            },
            resolvePlayback() {}
        };
    )"};
    const fixture::FixtureKey key{1};
    const auto                archive{
        fixture::archive_bytes(fixture::sign_files(key, {{"index.js", kProvider}}
         ))
    };
    const auto session{
        runtime::LocalProviderSession::start(TONE_FERRY_QUICKJS_STARTUP_WORKER, archive, key.publicKey_, operation())};
    REQUIRE(session);
    SessionMediaHost host;
    auto             context{operation()};
    context.provider_ = domain::ProviderId{std::string{fixture::plugin::kOfficialLocalPluginId}};
    const auto grant{host.authorize({.path_ = "test.flac", .displayName_ = "Local.flac"}, context)};
    REQUIRE(grant);
    host.identityChanged_ = true;
    const auto changed{(*session)->import_local(host, grant->assetRef_, context)};
    REQUIRE_FALSE(changed);
    CHECK(changed.error().code_ == domain::ErrorCode::IntegrityFailure);
    CHECK(changed.error().messageKey_ == "test.file_identity_changed");

    host.identityChanged_ = false;
    REQUIRE((*session)->import_local(host, grant->assetRef_, context));
    REQUIRE((*session)->shutdown(operation()));
}

void check_controlled_file_stream(const std::filesystem::path& path, std::unique_ptr<audio::IAudioOutput> output,
                                  const std::invocable<audio::IByteStream&, audio::IAudioOutput&, audio::PcmFormat,
                                                       const domain::OperationContext&> auto& useStream,
                                  std::chrono::seconds                                        budget = 10s)
{
    std::ifstream source{TONE_FERRY_LOCAL_FILE_PROVIDER_SOURCE, std::ios::binary};
    REQUIRE(source.is_open());
    const std::string provider{std::istreambuf_iterator<char>{source}, std::istreambuf_iterator<char>{}};
    REQUIRE_FALSE(provider.empty());
    constexpr auto            kEntry{R"(
        import provider from './local_file.js';
        export default {
            initialize(ctx) {
                this.calls = 0;
                return provider.initialize(ctx);
            },
            importLocal(ctx, request) {
                ++this.calls;
                return provider.importLocal(ctx, request);
            },
            resolvePlayback(ctx, request) {
                ++this.calls;
                return provider.resolvePlayback(ctx, request);
            },
            dispose() { if (this.calls !== 2) throw Error("expected both calls on the original instance"); }
        };
    )"};
    const fixture::FixtureKey key{1};
    auto                      archive{
        fixture::archive_bytes(fixture::sign_files(key, {{"index.js", kEntry}, {"local_file.js", provider}}
         ))
    };
    auto  services{std::make_unique<ProviderServices>(std::move(archive), key.publicKey_)};
    auto& owned{*services};
    auto  host{arch::make_local_file_host()};
    std::optional<fixture::plugin::LocalMediaDescription> imported{};
    std::optional<fixture::plugin::PlaybackRef>           playback{};
    std::optional<app::Status>                            completed{};
    std::thread::id                                       calledOn{};
    std::thread::id                                       openedOn{};
    app::CompositionRoot                                  root{std::move(services), std::move(output)};
    const auto                                            started{root.start({.sampleRate_ = 48000})};
    INFO((started ? "root started" : started.error().messageKey_));
    REQUIRE(started);
    auto context{operation(budget)};
    context.provider_           = domain::ProviderId{std::string{fixture::plugin::kOfficialLocalPluginId}};
    context.playbackSessionId_  = domain::PlaybackSessionId{domain::Uuid::random_v4()};
    context.playbackGeneration_ = 1;
    const auto grant{host->authorize({.path_ = path, .displayName_ = "Local.flac"}, context)};
    REQUIRE(grant);
    REQUIRE(root.post(
        app::WorkerDomain::Plugin, context,
        [&, asset = grant->assetRef_](const domain::OperationContext& current, std::stop_token stop) -> app::Status {
            const std::stop_callback cancel{stop, [&current] { current.cancellation_.cancel(); }};
            calledOn = std::this_thread::get_id();
            auto description{owned.session_->import_local(*host, asset, current)};
            if (!description)
            {
                return std::unexpected(std::move(description.error()));
            }
            imported.emplace(std::move(*description));
            auto resolved{owned.session_->resolve_playback(*host, asset, current)};
            if (!resolved)
            {
                return std::unexpected(std::move(resolved.error()));
            }
            playback.emplace(std::move(*resolved));
            return {};
        },
        [&](domain::OperationId, app::Status status) noexcept { completed.emplace(std::move(status)); }));
    REQUIRE(root.deliver_one(true));
    REQUIRE(completed);
    REQUIRE(*completed);
    REQUIRE(imported);
    CHECK(imported->asset_ == grant->asset_);
    CHECK(imported->displayName_ == "Local.flac");
    CHECK(imported->sizeBytes_ == std::filesystem::file_size(path));
    REQUIRE(playback);
    CHECK(calledOn != std::this_thread::get_id());
    CHECK(owned.startedOn_ == calledOn);

    completed.reset();
    auto openAndRead{[&, ref = *playback](audio::IAudioOutput& device, audio::PcmFormat format,
                                          const domain::OperationContext& current,
                                          std::stop_token                 stop) -> app::Status {
        const std::stop_callback cancel{stop, [&current] { current.cancellation_.cancel(); }};
        openedOn = std::this_thread::get_id();
        auto stream{host->open_stream(ref, current)};
        if (!stream)
        {
            return std::unexpected(std::move(stream.error()));
        }
        return useStream(**stream, device, format, current);
    }};
    REQUIRE(root.post_audio(context, std::move(openAndRead), [&](domain::OperationId, app::Status status) noexcept {
        completed.emplace(std::move(status));
    }));
    REQUIRE(root.deliver_one(true));
    REQUIRE(completed);
    INFO((*completed ? "Audio completed" : completed->error().messageKey_));
    REQUIRE(*completed);
    CHECK(openedOn != calledOn);
    CHECK(openedOn != std::this_thread::get_id());

    REQUIRE(root.shutdown());
    REQUIRE(root.shutdown());
    CHECK(owned.stops_ == 1);
    CHECK(owned.stoppedOn_ == calledOn);
}

#if defined(TONE_FERRY_TEST_LOCAL_FLAC)
app::Status start_and_submit(audio::IByteStream& stream, audio::IAudioOutput& device, audio::PcmFormat format,
                             const domain::OperationContext& current)
{
    if (auto started{device.start()}; !started)
    {
        return started;
    }
    return tone_ferry::platform::ffmpeg::submit_local_flac(stream, device, format, current);
}
#endif

TEST_CASE("the composition root reads a signed provider's controlled file stream", "[plugin][quickjs]")
{
    const TemporaryDirectory temp;
    const auto               path{temp.path_ / "private.flac"};
    REQUIRE(std::filesystem::copy_file(TONE_FERRY_LOCAL_MEDIA_SAMPLE, path));
#if defined(TONE_FERRY_TEST_LOCAL_FLAC)
    constexpr std::size_t kExpectedFrames{86'400};
    auto output{std::make_unique<audio::test::MockAudioOutput>(kExpectedFrames, std::vector<std::size_t>{2, 0, 7})};
    const auto& captured{*output};
    std::size_t bytes{};
    bool        nonSilent{};
    check_controlled_file_stream(
        path, std::move(output), [&](auto& stream, auto& device, auto format, const auto& current) {
            auto status{start_and_submit(stream, device, format, current)};
            bytes = captured.captured_bytes().size();
            nonSilent =
                std::ranges::any_of(captured.captured_bytes(), [](std::byte value) { return value != std::byte{}; });
            return status;
        });
    CHECK(bytes == kExpectedFrames * 2 * sizeof(float));
    CHECK(nonSilent);
#else
    std::array<std::byte, 4> bytes{};
    check_controlled_file_stream(path, audio::make_null_audio_output(), [&](auto& stream, auto&, auto, const auto&) {
        return stream.read(bytes).transform([](audio::ReadResult) {});
    });
    constexpr std::array kFlacMagic{std::byte{0x66}, std::byte{0x4c}, std::byte{0x61}, std::byte{0x43}};
    CHECK(bytes == kFlacMagic);
#endif
}

#if defined(TONE_FERRY_TEST_QT_DEVICE)
TEST_CASE("the Qt device consumes the signed provider's local FLAC", "[.][qt-device]")
{
    int                    argc{1};
    char                   name[]{"qt-device"};
    char*                  argv[]{name, nullptr};
    const QCoreApplication app{argc, argv};
    const auto*            selected{std::getenv("TONEFERRY_TEST_LOCAL_FLAC_PATH")};
    std::uint64_t          frames{};
    std::uint64_t          submitted{};
    std::uint32_t          rate{};
    check_controlled_file_stream(
        selected ? selected : TONE_FERRY_LOCAL_MEDIA_SAMPLE, arch::make_qt_audio_output(),
        [&](auto& stream, auto& device, auto format, const auto& current) -> app::Status {
            rate = format.sampleRate_;
            if (auto status{start_and_submit(stream, device, format, current)}; !status)
            {
                return status;
            }
            auto timing{device.query_timing()};
            if (!timing)
            {
                return std::unexpected(std::move(timing.error()));
            }
            submitted = timing->renderedFrames_ + timing->queuedFrames_;

            /* shortcut: a one-second silent tail protects the audible probe, not a hardware-drain acknowledgment. */
            const auto                        stride{format.bytes_per_frame()};
            const std::array<std::byte, 8192> silence{};
            std::size_t                       guardFrames{rate};
            for (;;)
            {
                if (auto active{current.check_active(domain::SteadyTimePoint::clock::now())}; !active)
                {
                    return active;
                }
                if (guardFrames)
                {
                    const auto chunk{std::min(guardFrames, silence.size() / stride)};
                    const auto written{device.submit_pcm({std::span{silence}.first(chunk * stride), chunk})};
                    if (written.status_ != audio::WriteStatus::Ok && written.status_ != audio::WriteStatus::WouldBlock)
                    {
                        return std::unexpected(
                            domain::ServiceError{.code_       = written.status_ == audio::WriteStatus::DeviceUnavailable
                                                                    ? domain::ErrorCode::AudioDeviceUnavailable
                                                                    : domain::ErrorCode::Internal,
                                                 .messageKey_ = "audio.test_tail_write_failed",
                                                 .safeDetails_ = {}});
                    }
                    guardFrames -= written.acceptedFrames_;
                }
                timing = device.query_timing();
                if (!timing)
                {
                    return std::unexpected(std::move(timing.error()));
                }
                if (!guardFrames && !timing->queuedFrames_)
                {
                    frames = timing->renderedFrames_;
                    return {};
                }
                std::this_thread::sleep_for(5ms);
            }
        },
        selected ? 5min : 10s);
    REQUIRE(submitted > 0);
    CHECK(frames == submitted + rate);
    if (!selected)
    {
        CHECK(submitted == audio::complete_pcm_frames(1800, rate));
    }
    std::cout << "Qt device consumed " << submitted << " media frames at " << rate
              << " Hz plus one second of silence\n";
}
#endif

TEST_CASE("the Linux local file host rechecks authorization and the opened file identity", "[plugin][quickjs]")
{
    const TemporaryDirectory temp;
    const auto               folder{temp.path_ / "selected"};
    REQUIRE(std::filesystem::create_directory(folder));
    const auto path{folder / "track.flac"};
    write_file(path, "ABC");
    auto host{arch::make_local_file_host()};
    auto context{operation()};
    context.provider_           = domain::ProviderId{std::string{fixture::plugin::kOfficialLocalPluginId}};
    context.playbackSessionId_  = domain::PlaybackSessionId{domain::Uuid::random_v4()};
    context.playbackGeneration_ = 1;
    const auto grant{host->authorize({.path_ = path, .displayName_ = "Track"}, context)};
    REQUIRE(grant);
    const auto playback{host->create_playback_ref(grant->assetRef_, context)};
    REQUIRE(playback);

    SECTION("seek, EOF and cancellation on an owned file stream")
    {
        const auto stream{host->open_stream(*playback, context)};
        REQUIRE(stream);
        CHECK((*stream)->capabilities().size_ == 3);
        const auto seek{(*stream)->seek({audio::SeekOrigin::End, -1})};
        REQUIRE(seek);
        CHECK(seek->position_ == 2);
        std::array<std::byte, 2> bytes{};
        const auto               tail{(*stream)->read(bytes)};
        REQUIRE(tail);
        CHECK(tail->bytes_ == 1);
        CHECK(bytes.front() == std::byte{0x43});
        const auto ended{(*stream)->read(bytes)};
        REQUIRE(ended);
        CHECK(ended->status_ == audio::ReadStatus::EndOfStream);
        REQUIRE((*stream)->cancel());
        REQUIRE_FALSE(context.cancellation_.is_cancelled());
        const auto stopped{(*stream)->seek({audio::SeekOrigin::Begin, 0})};
        REQUIRE_FALSE(stopped);
        CHECK(stopped.error().code_ == domain::ErrorCode::Cancelled);
        const auto sibling{host->open_stream(*playback, context)};
        REQUIRE(sibling);
        context.cancellation_.cancel();
        const auto cancelled{(*sibling)->read(bytes)};
        REQUIRE_FALSE(cancelled);
        CHECK(cancelled.error().code_ == domain::ErrorCode::Cancelled);
    }
    SECTION("replacement at the same path does not authorize a different inode")
    {
        const auto stream{host->open_stream(*playback, context)};
        REQUIRE(stream);
        std::filesystem::rename(path, folder / "old.flac");
        write_file(path, "XYZ");
        const auto changed{host->open_stream(*playback, context)};
        REQUIRE_FALSE(changed);
        CHECK(changed.error().code_ == domain::ErrorCode::IntegrityFailure);
        REQUIRE_FALSE(host->reissue_asset_ref(grant->asset_, context));
        std::array<std::byte, 1> bytes{};
        REQUIRE((*stream)->read(bytes));
        CHECK(bytes.front() == std::byte{0x41});
    }
    SECTION("metadata changes are checked again for a new operation")
    {
        std::filesystem::last_write_time(path, std::filesystem::last_write_time(path) - 5s);
        const auto changed{host->describe(grant->assetRef_, context)};
        REQUIRE_FALSE(changed);
        CHECK(changed.error().code_ == domain::ErrorCode::IntegrityFailure);
        const auto next{operation()};
        auto       reissued{context};
        reissued.operationId_ = next.operationId_;
        REQUIRE_FALSE(host->reissue_asset_ref(grant->asset_, reissued));
    }
    SECTION("symlinks need a new explicit selection, including in parent directories")
    {
        const auto renamed{temp.path_ / "moved"};
        std::filesystem::rename(folder, renamed);
        std::filesystem::create_directory_symlink(renamed, folder);
        REQUIRE_FALSE(host->open_stream(*playback, context));
        const auto link{temp.path_ / "link.flac"};
        std::filesystem::create_symlink(renamed / "track.flac", link);
        REQUIRE_FALSE(host->authorize({.path_ = link, .displayName_ = "Link"}, context));
    }
    SECTION("a FIFO is rejected and revocation still works after the file is gone")
    {
        const auto fifo{temp.path_ / "fifo"};
        REQUIRE(::mkfifo(fifo.c_str(), S_IRUSR | S_IWUSR) == 0);
        const auto denied{host->authorize({.path_ = fifo, .displayName_ = "FIFO"}, context)};
        REQUIRE_FALSE(denied);
        CHECK(denied.error().code_ == domain::ErrorCode::Unsupported);
        std::filesystem::remove(path);
        auto other{context};
        other.provider_ = domain::ProviderId{"fixture.other"};
        const auto foreign{host->revoke_asset(grant->asset_, other)};
        REQUIRE_FALSE(foreign);
        CHECK(foreign.error().code_ == domain::ErrorCode::Forbidden);
        REQUIRE(host->revoke_asset(grant->asset_, context));
        write_file(path, "ABC");
        REQUIRE_FALSE(host->reissue_asset_ref(grant->asset_, context));
        REQUIRE_FALSE(host->open_stream(*playback, context));
    }
}

TEST_CASE("local version keys identify the same immutable bytes after reopening", "[local-media-version]")
{
    const TemporaryDirectory temp;
    const auto               path{temp.path_ / "track.flac"};
    const auto               copy{temp.path_ / "copy.flac"};
    std::string              bytes(70 * 1024, 'A');
    write_file(path, bytes);
    auto context{operation()};
    context.provider_           = domain::ProviderId{std::string{fixture::plugin::kOfficialLocalPluginId}};
    context.playbackSessionId_  = domain::PlaybackSessionId{domain::Uuid::random_v4()};
    context.playbackGeneration_ = 1;
    const auto open{[&](const std::filesystem::path& selected) {
        const auto host{arch::make_local_file_host()};
        const auto grant{host->authorize({selected, "Selected"}, context)};
        REQUIRE(grant);
        const auto reference{host->create_playback_ref(grant->assetRef_, context)};
        REQUIRE(reference);
        auto stream{host->open_stream(*reference, context)};
        REQUIRE(stream);
        return std::move(*stream);
    }};

    SECTION("content, not path, cursor or metadata determines the key")
    {
        auto input{open(path)};
        REQUIRE(input->seek({audio::SeekOrigin::End, -1}));
        auto first{arch::snapshot_local_media(std::move(input), context)};
        REQUIRE(first);
        CHECK(first->version_.value().to_string() == "a1e4fede-ba46-8148-8e41-e1f01afda9e6");
        write_file(copy, bytes);
        const auto same{arch::snapshot_local_media(open(copy), context)};
        REQUIRE(same);
        CHECK(same->version_ == first->version_);

        const auto savedMtime{std::filesystem::last_write_time(path)};
        bytes.back() = 'B';
        write_file(path, bytes);
        std::filesystem::last_write_time(path, savedMtime);
        const auto changed{arch::snapshot_local_media(open(path), context)};
        REQUIRE(changed);
        CHECK(changed->version_ != first->version_);

        std::array<std::byte, 1> value{};
        const auto               head{first->stream_->read(value)};
        REQUIRE(head);
        CHECK(head->bytes_ == 1);
        CHECK(value.front() == std::byte{0x41});
        REQUIRE(first->stream_->seek({audio::SeekOrigin::End, -1}));
        const auto tail{first->stream_->read(value)};
        REQUIRE(tail);
        CHECK(tail->bytes_ == 1);
        CHECK(value.front() == std::byte{0x41});
    }
    SECTION("truncation cannot produce a key for partial bytes")
    {
        auto input{open(path)};
        std::filesystem::resize_file(path, 1);
        const auto truncated{arch::snapshot_local_media(std::move(input), context)};
        REQUIRE_FALSE(truncated);
        CHECK(truncated.error().code_ == domain::ErrorCode::IntegrityFailure);
    }
    SECTION("the anonymous snapshot has a per-file memory bound")
    {
        std::filesystem::resize_file(path, 64 * 1024 * 1024 + 1);
        const auto oversized{arch::snapshot_local_media(open(path), context)};
        REQUIRE_FALSE(oversized);
        CHECK(oversized.error().code_ == domain::ErrorCode::Unsupported);
    }
    SECTION("cancellation after opening does not yield a snapshot")
    {
        auto input{open(path)};
        context.cancellation_.cancel();
        const auto cancelled{arch::snapshot_local_media(std::move(input), context)};
        REQUIRE_FALSE(cancelled);
        CHECK(cancelled.error().code_ == domain::ErrorCode::Cancelled);
    }
    SECTION("an expired deadline after opening does not yield a snapshot")
    {
        auto input{open(path)};
        context.deadline_ = domain::SteadyTimePoint::min();
        const auto expired{arch::snapshot_local_media(std::move(input), context)};
        REQUIRE_FALSE(expired);
        CHECK(expired.error().code_ == domain::ErrorCode::DeadlineExceeded);
    }
}

TEST_CASE("signed storage reads are scoped to the current media call", "[plugin][quickjs][storage-get]")
{
    const fixture::FixtureKey key{1};
    bool                      grant{true};
    bool                      hostEnabled{true};
    runtime::StorageWriter    writer;
    SECTION("signed read and missing key")
    {
    }
    SECTION("unsigned permission cannot expose the reader")
    {
        grant = false;
    }
    SECTION("no reader cannot expose storage")
    {
        hostEnabled = false;
    }
    SECTION("a writer alone cannot expose storage")
    {
        hostEnabled = false;
        writer      = [](const auto&, auto, const auto&) -> domain::Result<void> {
            FAIL("storage dispatched without a reader");
            return {};
        };
    }
    std::string manifest{fixture::kManifest};
    if (grant)
    {
        manifest.insert(manifest.find("\"localMedia\""), "\"storage\":{\"quotaBytes\":2048,\"maxKeys\":3},");
    }
    const auto canonical{fixture::plugin::canonical_manifest_json(manifest)};
    REQUIRE(canonical);
    std::string entry{R"(export default { initialize() {}, async importLocal(ctx, { assetRef }) {)"};
    entry += grant && hostEnabled ? R"(
        if ('set' in ctx.storage || 'remove' in ctx.storage || 'batch' in ctx.storage) throw Error('read only');
        const first = await ctx.storage.get('settings');
        if (!first.ok || first.value.scale !== 125) throw Error('value');
        const missing = await ctx.storage.get('missing');
        if (!missing.ok || missing.value !== null) throw Error('missing');
        const denied = await ctx.storage.get('denied');
        if (denied.ok || denied.error.code !== 'forbidden') throw Error('denial');
    )"
                                  : R"(if ('storage' in ctx) throw Error('unexpected storage');)";
    entry +=
        R"(const r = await ctx.localMedia.describe(assetRef); return {ok:true, value:{stableId:r.value.asset,title:r.value.displayName}}; }, resolvePlayback() {} };)";
    auto ctx{operation()};
    ctx.provider_ = domain::ProviderId{std::string{fixture::plugin::kOfficialLocalPluginId}};
    unsigned             calls{};
    runtime::StorageHost storage;
    if (hostEnabled)
    {
        storage = [&](const runtime::StorageScope& scope, std::string_view name,
                      const domain::OperationContext& active) -> domain::Result<std::optional<std::vector<std::byte>>> {
            ++calls;
            CHECK(scope.plugin_.value() == fixture::plugin::kOfficialLocalPluginId);
            CHECK(scope.version_ == "1.0.0");
            CHECK(scope.quotaBytes_ == 2048);
            CHECK(scope.maxKeys_ == 3);
            CHECK(active.operationId_ == ctx.operationId_);
            if (name == "denied")
                return std::unexpected{
                    domain::ServiceError{.code_        = domain::ErrorCode::Forbidden,
                                         .messageKey_  = "plugin.storage_not_active",
                                         .safeDetails_ = {}}
                };
            if (name != "settings")
                return std::nullopt;
            const std::string value{R"({"scale":125})"};
            const auto        bytes{std::as_bytes(std::span{value})};
            return std::vector<std::byte>{bytes.begin(), bytes.end()};
        };
    }
    const auto archive{
        fixture::archive_bytes(fixture::sign_files(key, {{"index.js", entry}},
         {manifest, *canonical}
         ))
    };
    auto session{runtime::LocalProviderSession::start(TONE_FERRY_QUICKJS_STARTUP_WORKER, archive, key.publicKey_,
                                                      operation(), {}, std::move(storage), std::move(writer))};
    REQUIRE(session);
    SessionMediaHost host;
    const auto       asset{host.authorize({.path_ = "test.flac", .displayName_ = "Local.flac"}, ctx)};
    REQUIRE(asset);
    REQUIRE((*session)->import_local(host, asset->assetRef_, ctx));
    CHECK(calls == (grant && hostEnabled ? 3 : 0));
    REQUIRE((*session)->shutdown(operation()));
}

TEST_CASE("a signed provider round trips a multi-chunk storage value before its media request",
          "[plugin][quickjs][storage]")
{
    const fixture::FixtureKey key{1};
    std::string               manifest{fixture::kSearchManifest};
    manifest.insert(manifest.find("\"localMedia\""), "\"storage\":{\"quotaBytes\":262144,\"maxKeys\":1},");
    const auto canonical{fixture::plugin::canonical_manifest_json(manifest)};
    REQUIRE(canonical);
    /* en: Cross two 64 KiB boundaries in both directions, then verify the next frame on the same channel.
       zh_CN: 双向传输均跨过两个 64 KiB 边界，再验证同一通道的下一帧。 */
    constexpr auto script{R"(export default { initialize(){}, resolvePlayback(){}, async importLocal(ctx, {assetRef}) {
        const payload = 'ab'.repeat(65536) + 'z';
        const write = await ctx.storage.set('setting', payload);
        if (!write.ok) throw Error('write');
        const read = await ctx.storage.get('setting');
        if (!read.ok || read.value !== payload) throw Error('read');
        const r = await ctx.localMedia.describe(assetRef);
        return {ok:true, value:{stableId:r.value.asset, title:r.value.displayName}};
    },
    async getLyrics(ctx, {assetRef}) {
        if ('storage' in ctx) throw Error('lyrics storage');
        return ctx.localMedia.getLyrics(assetRef);
    },
    async search(ctx, {queryRef}) {
        if ('storage' in ctx) throw Error('search storage');
        return ctx.localMedia.query(queryRef);
    } };)"};
    const auto archive{
        fixture::archive_bytes(fixture::sign_files(key, {{"index.js", script}},
         {manifest, *canonical}
         ))
    };
    std::optional<std::vector<std::byte>> stored;
    unsigned                              writes{};
    unsigned                              reads{};
    runtime::StorageWriter                writer{[&](const auto&, auto changes, const auto&) -> domain::Result<void> {
        ++writes;
        REQUIRE(changes.size() == 1);
        CHECK(changes.front().key_ == "setting");
        stored = std::move(changes.front().value_);
        return {};
    }};
    runtime::StorageHost                  reader{
        [&](const auto&, auto name, const auto&) -> domain::Result<std::optional<std::vector<std::byte>>> {
            ++reads;
            CHECK(name == "setting");
            return stored;
        }};
    auto session{runtime::LocalProviderSession::start(TONE_FERRY_QUICKJS_STARTUP_WORKER, archive, key.publicKey_,
                                                      operation(), {}, std::move(reader), std::move(writer))};
    REQUIRE(session);
    auto ctx{operation()};
    ctx.provider_ = domain::ProviderId{std::string{fixture::plugin::kOfficialLocalPluginId}};
    SessionMediaHost host;
    const auto       asset{host.authorize({.path_ = "test.flac", .displayName_ = "Local.flac"}, ctx)};
    REQUIRE(asset);
    REQUIRE((*session)->import_local(host, asset->assetRef_, ctx));
    /* en: A confirmed write must not grant storage to page requests or mask their cancellation.
       zh_CN: 已确认的写入不能向页面请求授予存储权限，也不能掩盖后续请求的取消。 */
    const auto load{[](const auto&) -> domain::Result<void> { return {}; }};
    REQUIRE((*session)->get_lyrics(ctx, load));
    REQUIRE((*session)->search(ctx, load));
    SECTION("shutdown after a confirmed write")
    {
        CHECK((*session)->channel_open());
    }
    SECTION("cancellation belongs to the next command")
    {
        const auto cancelled{(*session)->search(ctx, [](const auto& operation) -> domain::Result<void> {
            operation.cancellation_.cancel();
            return {};
        })};
        REQUIRE_FALSE(cancelled);
        CHECK(cancelled.error().code_ == domain::ErrorCode::Cancelled);
        CHECK_FALSE((*session)->channel_open());
    }
    CHECK(writes == 1);
    CHECK(reads == 1);
    REQUIRE((*session)->shutdown(operation()));
}

TEST_CASE("losing a storage acknowledgement never retries a dispatched write", "[plugin][quickjs][storage-ack]")
{
    const fixture::FixtureKey key{1};
    std::string               manifest{fixture::kManifest};
    manifest.insert(manifest.find("\"localMedia\""), "\"storage\":{\"quotaBytes\":32,\"maxKeys\":1},");
    const auto canonical{fixture::plugin::canonical_manifest_json(manifest)};
    REQUIRE(canonical);
    constexpr auto script{R"(export default { initialize(){}, resolvePlayback(){}, async importLocal(ctx) {
        await ctx.storage.set('setting', null);
    } };)"};
    const auto     archive{
        fixture::archive_bytes(fixture::sign_files(key, {{"index.js", script}},
         {manifest, *canonical}
         ))
    };
    auto ctx{operation()};
    ctx.provider_ = domain::ProviderId{std::string{fixture::plugin::kOfficialLocalPluginId}};
    unsigned             writes{};
    runtime::StorageHost reader{
        [](const auto&, auto, const auto&) -> domain::Result<std::optional<std::vector<std::byte>>> {
            return std::nullopt;
        }};
    runtime::StorageWriter writer{[&](const auto&, auto changes, const auto&) -> domain::Result<void> {
        ++writes;
        REQUIRE(changes.size() == 1);
        REQUIRE(changes.front().value_);
        const auto& bytes{*changes.front().value_};
        CHECK(std::string_view{reinterpret_cast<const char*>(bytes.data()), bytes.size()} == "null");
        ctx.cancellation_.cancel();
        return {};
    }};
    auto session{runtime::LocalProviderSession::start(TONE_FERRY_QUICKJS_STARTUP_WORKER, archive, key.publicKey_,
                                                      operation(), {}, std::move(reader), std::move(writer))};
    REQUIRE(session);
    SessionMediaHost host;
    const auto       asset{host.authorize({.path_ = "test.flac", .displayName_ = "Local.flac"}, ctx)};
    REQUIRE(asset);
    const auto result{(*session)->import_local(host, asset->assetRef_, ctx)};
    REQUIRE_FALSE(result);
    CHECK(result.error().code_ == domain::ErrorCode::OutcomeUnknown);
    CHECK_FALSE(result.error().retryable_);
    CHECK(writes == 1);
}

TEST_CASE("a possible storage commit stays outcome unknown until the worker completes",
          "[plugin][quickjs][storage-ack]")
{
    const bool cancelled{GENERATE(true, false)};
    const bool writerUncertain{GENERATE(true, false)};
    CAPTURE(cancelled, writerUncertain);
    const BlockingWorkerFixture worker;
    const fixture::FixtureKey   key{1};
    std::string                 manifest{fixture::kManifest};
    manifest.insert(manifest.find("\"localMedia\""), "\"storage\":{\"quotaBytes\":32,\"maxKeys\":1},");
    const auto canonical{fixture::plugin::canonical_manifest_json(manifest)};
    REQUIRE(canonical);
    constexpr auto script{R"(export default { initialize(){}, resolvePlayback(){}, async importLocal(ctx) {
        const result = await ctx.storage.set('setting', null);
        if (!result.ok && (result.error.code !== 'outcome_unknown' || result.error.retryable))
            throw Error('unexpected storage reply');
        blockInNative();
    } };)"};
    const auto     archive{
        fixture::archive_bytes(fixture::sign_files(key, {{"index.js", script}},
         {manifest, *canonical}
         ))
    };
    auto context{operation()};
    context.provider_ = domain::ProviderId{std::string{fixture::plugin::kOfficialLocalPluginId}};
    runtime::StorageHost reader{
        [](const auto&, auto, const auto&) -> domain::Result<std::optional<std::vector<std::byte>>> {
            return std::nullopt;
        }};
    unsigned               writes{};
    runtime::StorageWriter writer{[&](const auto&, auto changes, const auto&) -> domain::Result<void> {
        ++writes;
        CHECK(changes.size() == 1);
        if (writerUncertain)
            return std::unexpected{
                domain::ServiceError{.code_        = domain::ErrorCode::OutcomeUnknown,
                                     .messageKey_  = "plugin.storage_commit_unconfirmed",
                                     .retryable_   = true,
                                     .safeDetails_ = {}}
            };
        return {};
    }};
    auto session{runtime::LocalProviderSession::start(TONE_FERRY_QUICKJS_BLOCKING_WORKER_FIXTURE, archive,
                                                      key.publicKey_, operation(), {}, std::move(reader),
                                                      std::move(writer))};
    REQUIRE(session);
    SessionMediaHost host;
    const auto       asset{host.authorize({.path_ = "test.flac", .displayName_ = "Local.flac"}, context)};
    REQUIRE(asset);
    std::promise<domain::Result<fixture::plugin::LocalMediaDescription>> delivered;
    auto                                                                 result{delivered.get_future()};
    std::jthread caller{[&] { delivered.set_value((*session)->import_local(host, asset->assetRef_, context)); }};
    const auto   pid{worker.await_entry(domain::SteadyTimePoint::clock::now() + 3s)};
    REQUIRE(pid > 0);
    if (cancelled)
        context.cancellation_.cancel();
    else
        REQUIRE(::kill(pid, SIGKILL) == 0);
    REQUIRE(result.wait_for(1s) == std::future_status::ready);
    const auto stopped{result.get()};
    caller.join();
    REQUIRE_FALSE(stopped);
    CHECK(stopped.error().code_ == domain::ErrorCode::OutcomeUnknown);
    CHECK_FALSE(stopped.error().retryable_);
    CHECK(writes == 1);
    CHECK(await_reap(pid));
}

TEST_CASE("local provider logger accepts only the current allowlisted event", "[plugin][quickjs]")
{
    constexpr auto            kProvider{R"(
        let previous;
        function check(value) { if (!value) throw Error("logger contract"); }
        export default {
            async initialize(ctx) {
                check(!Object.isExtensible(ctx.logger) && !ctx.storage);
                previous = ctx.logger.info;
                this.imports = 0;
                await Promise.resolve();
                previous("provider.initialized");
                previous("provider.initialized");
            },
            async importLocal(ctx, { assetRef }) {
                previous("local_media.imported");
                ctx.logger.info("/home/user/private.flac");
                ctx.logger.info("provider.disposed");
                const metadata = { get path() { throw Error("logger inspected an unapproved field"); } };
                ctx.logger.info("local_media.imported", metadata);
                if (++this.imports > 1) ctx.logger.info("local_media.imported");
                const result = await ctx.localMedia.describe(assetRef);
                if (!result.ok) return result;
                return { ok: true, value: { stableId: result.value.asset, title: result.value.displayName } };
            },
            resolvePlayback() {},
            dispose(ctx) { ctx.logger.info("provider.disposed"); }
        };
    )"};
    const fixture::FixtureKey key{1};
    auto                      files{
        fixture::sign_files(key, {{"index.js", kProvider}}
         )
    };
    const auto archive{fixture::archive_bytes(files)};
    const auto started{operation()};
    const auto stopped{operation()};
    auto       first{operation()};
    auto       failed{operation()};
    auto       second{operation()};
    first.provider_  = domain::ProviderId{std::string{fixture::plugin::kOfficialLocalPluginId}};
    failed.provider_ = first.provider_;
    second.provider_ = first.provider_;
    const std::array expectedNames{std::string_view{"provider.initialized"}, std::string_view{"local_media.imported"},
                                   std::string_view{"provider.disposed"}};
    const std::array expectedOperations{started.operationId_, second.operationId_, stopped.operationId_};
    std::size_t      count{};
    bool             unexpected{};
    const auto       session{runtime::LocalProviderSession::start(
        TONE_FERRY_QUICKJS_STARTUP_WORKER, archive, key.publicKey_, started,
        [&](const runtime::ProviderLogEvent& event) noexcept {
            unexpected = unexpected || count >= expectedNames.size() || event.event_ != expectedNames[count] ||
                         event.operation_ != expectedOperations[count] || event.version_ != "1.0.0" ||
                         event.pluginId_ != "toneferry.local-file" || event.providerId_ != "toneferry.local-file";
            ++count;
        })};
    REQUIRE(session);
    SessionMediaHost host;
    const auto       grant{host.authorize({.path_ = "test.flac", .displayName_ = "Local.flac"}, first)};
    REQUIRE(grant);
    REQUIRE((*session)->import_local(host, grant->assetRef_, first));
    CHECK(count == 1);
    const auto invalid{host.reissue_asset_ref(grant->asset_, failed)};
    REQUIRE(invalid);
    host.identityChanged_ = true;
    const auto denied{(*session)->import_local(host, *invalid, failed)};
    REQUIRE_FALSE(denied);
    CHECK(denied.error().code_ == domain::ErrorCode::IntegrityFailure);
    CHECK(count == 1);
    host.identityChanged_ = false;
    const auto fresh{host.reissue_asset_ref(grant->asset_, second)};
    REQUIRE(fresh);
    REQUIRE((*session)->import_local(host, *fresh, second));
    REQUIRE((*session)->shutdown(stopped));
    REQUIRE((*session)->shutdown(operation()));
    CHECK(count == expectedNames.size());
    CHECK_FALSE(unexpected);
}

TEST_CASE("local provider logger drops events after the session quota", "[plugin][quickjs]")
{
    constexpr auto            kProvider{R"(
        export default {
            initialize(ctx) { ctx.logger.info("provider.initialized"); },
            async importLocal(ctx, { assetRef }) {
                const result = await ctx.localMedia.describe(assetRef);
                if (!result.ok) return result;
                ctx.logger.info("local_media.imported");
                return { ok: true, value: { stableId: result.value.asset, title: result.value.displayName } };
            },
            resolvePlayback() {},
            dispose(ctx) { ctx.logger.info("provider.disposed"); }
        };
    )"};
    const fixture::FixtureKey key{1};
    auto                      files{
        fixture::sign_files(key, {{"index.js", kProvider}}
         )
    };
    const auto archive{fixture::archive_bytes(files)};
    unsigned   count{};
    const auto session{
        runtime::LocalProviderSession::start(TONE_FERRY_QUICKJS_STARTUP_WORKER, archive, key.publicKey_, operation(),
                                             [&](const runtime::ProviderLogEvent&) noexcept { ++count; })};
    REQUIRE(session);
    SessionMediaHost host;
    auto             context{operation()};
    context.provider_ = domain::ProviderId{std::string{fixture::plugin::kOfficialLocalPluginId}};
    const auto grant{host.authorize({.path_ = "test.flac", .displayName_ = "Local.flac"}, context)};
    REQUIRE(grant);
    for (unsigned call{}; call < 100; ++call)
    {
        REQUIRE((*session)->import_local(host, grant->assetRef_, context));
    }
    REQUIRE((*session)->shutdown(operation()));
    CHECK(host.descriptions_ == 100);
    CHECK(count == 100);
}

TEST_CASE("local provider session cannot reuse an earlier host callback", "[plugin][quickjs]")
{
    constexpr auto            kProvider{R"(
        let previous;
        export default {
            initialize() {},
            async importLocal(ctx, { assetRef }) {
                if (previous) {
                    let denied = false;
                    try { await previous(assetRef); } catch { denied = true; }
                    if (!denied) throw Error("old callback still active");
                }
                previous = ctx.localMedia.describe;
                const result = await ctx.localMedia.describe(assetRef);
                return { ok: true, value: { stableId: result.value.asset, title: result.value.displayName } };
            },
            resolvePlayback() {}
        };
    )"};
    const fixture::FixtureKey key{1};
    fixture::Files            payload{
        {"index.js", kProvider}
    };
    const auto archive{fixture::archive_bytes(fixture::sign_files(key, std::move(payload)))};
    const auto session{
        runtime::LocalProviderSession::start(TONE_FERRY_QUICKJS_STARTUP_WORKER, archive, key.publicKey_, operation())};
    REQUIRE(session);
    SessionMediaHost host;
    for (const auto index : {1U, 2U})
    {
        auto context{operation()};
        context.provider_ = domain::ProviderId{std::string{fixture::plugin::kOfficialLocalPluginId}};
        const auto grant{host.authorize({.path_ = "test.flac", .displayName_ = "Local.flac"}, context)};
        REQUIRE(grant);
        REQUIRE((*session)->import_local(host, grant->assetRef_, context));
        CHECK(host.descriptions_ == index);
    }
    REQUIRE((*session)->shutdown(operation()));
}

TEST_CASE("local provider session rejects playback aliases not returned by the host", "[plugin][quickjs]")
{
    constexpr auto            kProvider{R"(
        export default {
            initialize() {},
            importLocal() {},
            async resolvePlayback(ctx, { assetRef }) {
                const result = await ctx.localMedia.createPlaybackRef(assetRef);
                if (!result.ok) return result;
                return { ok: true, value: { kind: "local", playbackRef: assetRef } };
            }
        };
    )"};
    const fixture::FixtureKey key{1};
    fixture::Files            payload{
        {"index.js", kProvider}
    };
    const auto archive{fixture::archive_bytes(fixture::sign_files(key, std::move(payload)))};
    const auto session{
        runtime::LocalProviderSession::start(TONE_FERRY_QUICKJS_STARTUP_WORKER, archive, key.publicKey_, operation())};
    REQUIRE(session);
    auto context{operation()};
    context.provider_           = domain::ProviderId{std::string{fixture::plugin::kOfficialLocalPluginId}};
    context.playbackSessionId_  = domain::PlaybackSessionId{domain::Uuid::random_v4()};
    context.playbackGeneration_ = 1;
    SessionMediaHost host;
    const auto       grant{host.authorize({.path_ = "test.flac", .displayName_ = "Local.flac"}, context)};
    REQUIRE(grant);
    const auto result{(*session)->resolve_playback(host, grant->assetRef_, context)};
    REQUIRE_FALSE(result);
    CHECK(result.error().messageKey_ == "plugin.runtime_provider_result_invalid");
    REQUIRE(host.create_playback_ref(grant->assetRef_, context));
    REQUIRE((*session)->shutdown(operation()));
}

TEST_CASE("cancelling a local provider call releases its unpublished playback reference", "[plugin][quickjs]")
{
    using Clock = std::chrono::steady_clock;
    constexpr auto              kProvider{R"(
        export default {
            initialize() {},
            importLocal() {},
            async resolvePlayback(ctx, { assetRef }) {
                const result = await ctx.localMedia.createPlaybackRef(assetRef);
                if (result.ok) blockInNative();
                return { ok: true, value: { kind: "local", playbackRef: result.value } };
            }
        };
    )"};
    const BlockingWorkerFixture worker;
    const fixture::FixtureKey   key{1};
    fixture::Files              payload{
        {"index.js", kProvider}
    };
    const auto archive{fixture::archive_bytes(fixture::sign_files(key, std::move(payload)))};
    auto       context{operation()};
    context.provider_           = domain::ProviderId{std::string{fixture::plugin::kOfficialLocalPluginId}};
    context.playbackSessionId_  = domain::PlaybackSessionId{domain::Uuid::random_v4()};
    context.playbackGeneration_ = 1;
    SessionMediaHost host;
    const auto       grant{host.authorize({.path_ = "test.flac", .displayName_ = "Local.flac"}, context)};
    REQUIRE(grant);
    std::promise<domain::Result<fixture::plugin::PlaybackRef>> delivered;
    auto                                                       result{delivered.get_future()};
    std::jthread                                               caller{[&] {
        const auto session{runtime::LocalProviderSession::start(TONE_FERRY_QUICKJS_BLOCKING_WORKER_FIXTURE, archive,
                                                                key.publicKey_, operation())};
        delivered.set_value(session ? (*session)->resolve_playback(host, grant->assetRef_, context)
                                    : std::unexpected(session.error()));
    }};
    const auto                                                 pid{worker.await_entry(Clock::now() + 3s)};
    REQUIRE(pid > 0);
    context.cancellation_.cancel();
    REQUIRE(result.wait_for(1s) == std::future_status::ready);
    const auto stopped{result.get()};
    caller.join();
    REQUIRE_FALSE(stopped);
    CHECK(stopped.error().code_ == domain::ErrorCode::Cancelled);
    CHECK(stopped.error().operation_ == context.operationId_);
    CHECK(await_reap(pid));

    auto next{operation()};
    next.provider_           = context.provider_;
    next.playbackSessionId_  = context.playbackSessionId_;
    next.playbackGeneration_ = context.playbackGeneration_;
    const auto again{host.reissue_asset_ref(host.asset_, next)};
    REQUIRE(again);
    REQUIRE(host.create_playback_ref(*again, next));
}

TEST_CASE("a local provider session reaps a worker blocked in dispose", "[plugin][quickjs]")
{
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
    if (!cancel)
    {
        context.deadline_ = Clock::now() + 2s;
    }
    std::jthread caller{[&] {
        auto provider{runtime::LocalProviderSession::start(TONE_FERRY_QUICKJS_BLOCKING_WORKER_FIXTURE, archive,
                                                           key.publicKey_, operation())};
        delivered.set_value(provider ? (*provider)->shutdown(context) : std::unexpected(provider.error()));
    }};
    const auto   pid{worker.await_entry(std::min(context.deadline_, Clock::now() + 3s))};
    REQUIRE(pid > 0);
    if (cancel)
    {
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

TEST_CASE("startup stops waiting while initialize is blocked in a native JS call", "[plugin][quickjs]")
{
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
    if (!cancel)
    {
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
    if (rejectSignal)
    {
        rejectSignalFor.store(pid);
    }
    REQUIRE(Clock::now() < context.deadline_);
    auto latestReturn = context.deadline_ + 350ms;
    if (cancel)
    {
        context.cancellation_.cancel();
        latestReturn = Clock::now() + 350ms;
    }
    REQUIRE(result.wait_until(latestReturn) == std::future_status::ready);
    const auto status = result.get();
    caller.join(); /* 调用线程退出后，监督器仍须持有子进程。 */
    REQUIRE_FALSE(status);
    CHECK(status.error().code_ == (cancel ? domain::ErrorCode::Cancelled : domain::ErrorCode::DeadlineExceeded));
    CHECK(status.error().operation_ == context.operationId_);
    if (rejectSignal)
    {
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

TEST_CASE("startup returns before a stalled spawn completes", "[plugin][quickjs]")
{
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
    if (!cancel)
    {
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
    if (cancel)
    {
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

TEST_CASE("abandoned spawns keep their supervision slots until cleanup", "[plugin][quickjs]")
{
    constexpr std::size_t                             kCapacity = 8;
    std::array<std::shared_ptr<SpawnGate>, kCapacity> stalled;
    const fixture::FixtureKey                         key{1};
    const auto                                        archive = fixture::archive_bytes(fixture::signed_files(key));
    for (auto& gate : stalled)
    {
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
    for (const auto& gate : stalled)
    {
        gate->release_.set_value();
    }
    for (const auto& gate : stalled)
    {
        auto spawned = gate->spawned_.get_future();
        REQUIRE(spawned.wait_for(1s) == std::future_status::ready);
        const auto pid = spawned.get();
        REQUIRE(pid > 0);
        CHECK(await_reap(pid));
    }
    REQUIRE_FALSE(overflow);
    CHECK(overflow.error().code_ == domain::ErrorCode::Busy);
}

TEST_CASE("startup transfers multi-chunk signed archives to the worker", "[plugin][quickjs]")
{
    const fixture::FixtureKey key{1};
    constexpr std::size_t     kLargeResourceSize = 1024 * 1024;
    fixture::Files            payload{
        {"index.js", "export default { initialize() {} };"},
        {"resources/large.bin", std::string(kLargeResourceSize, 'x')},
    };
    const auto archive = fixture::archive_bytes(fixture::sign_files(key, std::move(payload)));
    REQUIRE(check_startup(archive, key.publicKey_, operation()));
}

TEST_CASE("startup fails closed without a working trusted executable", "[plugin][quickjs]")
{
    const fixture::FixtureKey key{1};
    const fixture::Files      payload{
        {"index.js", "export default { initialize() {} };"}
    };
    const auto archive = fixture::archive_bytes(fixture::sign_files(key, payload));
    const auto context = operation();
    SECTION("never searches PATH")
    {
        const auto result = runtime::check_official_plugin_startup("toneferry_quickjs_startup_worker", archive,
                                                                   key.publicKey_, context);
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ == domain::ErrorCode::InvalidArgument);
    }
    SECTION("helper exits without sending a reply")
    {
        const auto result = runtime::check_official_plugin_startup("/bin/false", archive, key.publicKey_, context);
        REQUIRE_FALSE(result);
        CHECK(result.error().messageKey_ == "plugin.runtime_worker_failed");
    }
}

TEST_CASE("startup observes preflight cancellation and deadline", "[plugin][quickjs]")
{
    auto context      = operation();
    auto expectedCode = domain::ErrorCode::DeadlineExceeded;
    SECTION("expired")
    {
        context.deadline_ = domain::SteadyTimePoint::min();
    }
    SECTION("cancelled even if also expired")
    {
        context.deadline_ = domain::SteadyTimePoint::min();
        context.cancellation_.cancel();
        expectedCode = domain::ErrorCode::Cancelled;
    }
    const auto result = check_startup({}, std::nullopt, context);
    REQUIRE_FALSE(result);
    CHECK(result.error().code_ == expectedCode);
}

} /* namespace */

TEST_CASE("local provider dispatches lyrics only with the signed capability and an exact receipt",
          "[plugin][quickjs][lyrics]")
{
    std::ifstream source{TONE_FERRY_LOCAL_FILE_PROVIDER_SOURCE, std::ios::binary};
    REQUIRE(source);
    std::string code{std::istreambuf_iterator<char>{source}, {}};
    auto        context{operation()};
    context.provider_ = domain::ProviderId{std::string{fixture::plugin::kOfficialLocalPluginId}};
    const fixture::FixtureKey key{1};
    int                       calls{};
    auto                      loader{[&](const domain::OperationContext& request) -> domain::Result<void> {
        ++calls;
        CHECK(request.operationId_ == context.operationId_);
        CHECK(request.deadline_ <= context.deadline_);
        return {};
    }};

    SECTION("an undeclared capability does not call the loader")
    {
        const auto archive{
            fixture::archive_bytes(fixture::sign_files(key, {{"index.js", code}}
             ))
        };
        const auto session{runtime::LocalProviderSession::start(TONE_FERRY_QUICKJS_STARTUP_WORKER, archive,
                                                                key.publicKey_, operation())};
        REQUIRE(session);
        const auto unsupported{(*session)->get_lyrics(context, loader)};
        REQUIRE_FALSE(unsupported);
        CHECK(unsupported.error().code_ == domain::ErrorCode::Unsupported);
        CHECK(calls == 0);
        REQUIRE((*session)->shutdown(operation()));
    }
    SECTION("signed capability returns a host denial intact and keeps the worker usable")
    {
        const auto archive{
            fixture::archive_bytes(fixture::sign_lyrics_files(key, {{"index.js", code}}
             ))
        };
        const auto session{runtime::LocalProviderSession::start(TONE_FERRY_QUICKJS_STARTUP_WORKER, archive,
                                                                key.publicKey_, operation())};
        REQUIRE(session);
        const auto missing{(*session)->get_lyrics(context, [](const auto&) -> domain::Result<void> {
            return std::unexpected(domain::ServiceError{
                .code_ = domain::ErrorCode::NotFound, .messageKey_ = "lyrics.empty", .safeDetails_ = {}});
        })};
        REQUIRE_FALSE(missing);
        CHECK(missing.error().code_ == domain::ErrorCode::NotFound);
        CHECK((*session)->channel_open());
        auto foreign{context};
        foreign.provider_ = domain::ProviderId{"wrong"};
        const auto denied{(*session)->get_lyrics(foreign, loader)};
        REQUIRE_FALSE(denied);
        CHECK(denied.error().code_ == domain::ErrorCode::Forbidden);
        REQUIRE((*session)->get_lyrics(context, loader));
        CHECK(calls == 1);
        REQUIRE((*session)->shutdown(operation()));
    }
    SECTION("a stale receipt cannot approve a later call")
    {
        code = R"(let first;
            export default {
                initialize() {}, importLocal() {}, resolvePlayback() {},
                async getLyrics(ctx, {assetRef}) {
                    const reply = await ctx.localMedia.getLyrics(assetRef);
                    if (typeof reply.value !== 'string' || reply.value.length !== 36 || 'storage' in ctx) throw Error();
                    first ??= reply;
                    return first;
                }
            };)";
        const auto archive{
            fixture::archive_bytes(fixture::sign_lyrics_files(key, {{"index.js", code}}
             ))
        };
        const auto session{runtime::LocalProviderSession::start(TONE_FERRY_QUICKJS_STARTUP_WORKER, archive,
                                                                key.publicKey_, operation())};
        INFO((session ? "worker started" : session.error().messageKey_));
        REQUIRE(session);
        REQUIRE((*session)->get_lyrics(context, loader));
        const auto stale{(*session)->get_lyrics(context, loader)};
        REQUIRE_FALSE(stale);
        CHECK(stale.error().code_ == domain::ErrorCode::PluginFailure);
        CHECK_FALSE((*session)->channel_open());
        CHECK(calls == 2);
    }
}

TEST_CASE("B3 official search dispatch requires a signed capability and an exact per-page receipt",
          "[plugin][quickjs][local-search]")
{
    const fixture::FixtureKey key{1};
    std::ifstream             input{TONE_FERRY_LOCAL_FILE_PROVIDER_SOURCE, std::ios::binary};
    REQUIRE(input);
    std::string code{std::istreambuf_iterator<char>{input}, {}};
    auto        context{operation()};
    context.provider_ = domain::ProviderId{std::string{fixture::plugin::kOfficialLocalPluginId}};
    int        calls{};
    const auto loader{[&](const domain::OperationContext& current) -> domain::Result<void> {
        CHECK(current.operationId_ == context.operationId_);
        CHECK(current.deadline_ <= context.deadline_);
        ++calls;
        return {};
    }};
    const auto start{[&](bool legacy) {
        fixture::Files payload{
            {"index.js", code}
        };
        auto files{legacy ? fixture::sign_lyrics_files(key, std::move(payload))
                          : fixture::sign_search_files(key, std::move(payload))};
        return runtime::LocalProviderSession::start(TONE_FERRY_QUICKJS_STARTUP_WORKER, fixture::archive_bytes(files),
                                                    key.publicKey_, operation());
    }};
    SECTION("only the signed API profile admits search through the registry")
    {
        const bool legacy{GENERATE(true, false)};
        auto       session{start(legacy)};
        REQUIRE(session);
        fixture::plugin::ProviderRegistry<runtime::LocalProviderSession> registry;
        REQUIRE(registry.activate(std::move(*session)));
        const auto selected{registry.select(context, fixture::plugin::ProviderCapability::Search)};
        if (legacy)
        {
            REQUIRE_FALSE(selected);
            CHECK(selected.error().code_ == domain::ErrorCode::Unsupported);
            CHECK(calls == 0);
        }
        else
        {
            REQUIRE(selected);
            REQUIRE((*selected)->search(context, loader));
            CHECK(calls == 1);
        }
        REQUIRE(registry.select(context, fixture::plugin::ProviderCapability::Playback));
        auto removed{registry.remove(*context.provider_)};
        REQUIRE(removed);
        REQUIRE(removed->shutdown(operation()));
    }
    SECTION("legacy package keeps its session but cannot query")
    {
        auto session{start(true)};
        REQUIRE(session);
        const auto status{(*session)->search(context, loader)};
        REQUIRE_FALSE(status);
        CHECK(status.error().code_ == domain::ErrorCode::Unsupported);
        CHECK(calls == 0);
        REQUIRE((*session)->shutdown(operation()));
    }
    SECTION("missing declared method never reports ready")
    {
        code.replace(code.find("async search"), 12, "async absent");
        auto session{start(false)};
        REQUIRE_FALSE(session);
        CHECK(session.error().messageKey_ == "plugin.runtime_provider_capability_missing");
    }
    SECTION("a forged page cannot replace the receipt")
    {
        code = R"(export default {initialize(){}, importLocal(){}, resolvePlayback(){}, getLyrics(){},
            async search(ctx, request) {
                const r = await ctx.localMedia.query(request.queryRef);
                return {ok:true, value:{kind:'local',playbackRef:r.value}};
            }};)";
        auto session{start(false)};
        REQUIRE(session);
        const auto status{(*session)->search(context, loader)};
        REQUIRE_FALSE(status);
        CHECK(status.error().messageKey_ == "plugin.runtime_provider_result_invalid");
        CHECK(calls == 1);
    }
    SECTION("nested calls and shutdown leave the active search intact")
    {
        auto session{start(false)};
        REQUIRE(session);
        const auto outer{(*session)->search(context, [&](const auto&) -> domain::Result<void> {
            const auto nested{(*session)->get_lyrics(context, loader)};
            REQUIRE_FALSE(nested);
            CHECK(nested.error().code_ == domain::ErrorCode::Busy);
            const auto shutdown{(*session)->shutdown(operation())};
            REQUIRE_FALSE(shutdown);
            CHECK(shutdown.error().code_ == domain::ErrorCode::Busy);
            return {};
        })};
        REQUIRE(outer);
        CHECK(calls == 0);
        REQUIRE((*session)->search(context, loader));
        CHECK(calls == 1);
        REQUIRE((*session)->shutdown(operation()));
        CHECK_FALSE((*session)->channel_open());
    }
    SECTION("a throwing loader closes the channel before the exception escapes")
    {
        auto session{start(false)};
        REQUIRE(session);
        const auto fail{[](const auto&) -> domain::Result<void> { throw std::runtime_error{"loader failed"}; }};
        REQUIRE_THROWS_AS((*session)->search(context, fail), std::runtime_error);
        CHECK_FALSE((*session)->channel_open());
        const auto retry{(*session)->search(context, loader)};
        REQUIRE_FALSE(retry);
        CHECK(retry.error().code_ == domain::ErrorCode::InvalidState);
        CHECK(calls == 0);
        REQUIRE((*session)->shutdown(operation()));
        REQUIRE((*session)->shutdown(operation()));
    }
    SECTION("only a completed authorized page is publishable")
    {
        auto session{start(false)};
        REQUIRE(session);
        auto privateScope{context};
        privateScope.account_ = domain::AccountId{domain::Uuid::random_v4()};
        const auto denied{(*session)->search(privateScope, loader)};
        REQUIRE_FALSE(denied);
        CHECK(denied.error().code_ == domain::ErrorCode::Forbidden);
        CHECK(calls == 0);
        REQUIRE((*session)->search(context, loader));
        CHECK(calls == 1);
        const auto cancelled{(*session)->search(context, [&](const auto& current) -> domain::Result<void> {
            current.cancellation_.cancel();
            return {};
        })};
        REQUIRE_FALSE(cancelled);
        CHECK(cancelled.error().code_ == domain::ErrorCode::Cancelled);
    }
}
