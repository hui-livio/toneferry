#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

import std;
import toneferry.core.application;
import toneferry.core.audio;
import toneferry.core.domain;

namespace {
namespace app    = toneferry::core::application;
namespace audio  = toneferry::core::audio;
namespace domain = toneferry::core::domain;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

domain::OperationContext request() {
    return {.operationId  = domain::OperationId{domain::Uuid::randomV4()},
            .deadline     = Clock::time_point::max(),
            .cancellation = {},
            .retryBudget  = {}};
}

struct Services final : app::ICompositionServices {
    std::size_t     completions{};
    std::size_t     atSave{};
    std::thread::id openThread{}, captureThread{}, saveThread{}, checkpointThread{}, closeThread{};
    bool            failOpen{}, failCapture{};
    app::Status openStorage() override {
        openThread = std::this_thread::get_id();
        if (failOpen) {
            return std::unexpected(domain::ServiceError{
                .code = domain::ErrorCode::StorageFailure, .messageKey = "test.open", .safeDetails = {}});
        }
        return {};
    }
    app::Status startPluginWorker() override { return {}; }
    void notifyClosing() noexcept override {}
    app::Status quiesceWork(Clock::time_point) noexcept override { return {}; }
    domain::Result<app::PlaybackCheckpoint> capturePlaybackState(const audio::IAudioOutput&,
                                                                 Clock::time_point) override {
        captureThread = std::this_thread::get_id();
        if (failCapture) {
            return std::unexpected(domain::ServiceError{
                .code = domain::ErrorCode::AudioDeviceUnavailable, .messageKey = "test.capture", .safeDetails = {}});
        }
        return app::PlaybackCheckpoint{};
    }
    app::Status savePlaybackState(app::PlaybackCheckpoint, Clock::time_point) override {
        saveThread = std::this_thread::get_id();
        atSave     = completions;
        return {};
    }
    app::Status checkpointStorage(Clock::time_point) override {
        checkpointThread = std::this_thread::get_id();
        return {};
    }
    void closeStorage() noexcept override { closeThread = std::this_thread::get_id(); }
    void releasePlatform() noexcept override {}
};

struct Fixture {
    std::unique_ptr<Services> services = std::make_unique<Services>();
    Services&                 observed = *services;
    app::CompositionRoot      root{std::move(services), audio::makeNullAudioOutput()};
};

TEST_CASE("work captures are destroyed on the worker before completion delivery", "[execution]") {
    std::thread::id worker{}, destroyed{};
    struct Resource {
        std::thread::id& observed;
        ~Resource() { observed = std::this_thread::get_id(); }
    };
    const bool failWork{GENERATE(false, true)};
    bool       destroyedBeforeDelivery{};
    Fixture    host;
    REQUIRE(host.root.start({.sampleRate = 48000}));
    REQUIRE(host.root.post(
        app::WorkerDomain::Plugin, request(),
        [&, resource = std::unique_ptr<Resource>{}](const auto&, std::stop_token) mutable -> app::Status {
            worker   = std::this_thread::get_id();
            resource = std::make_unique<Resource>(destroyed);
            if (failWork) {
                throw std::runtime_error("test.work");
            }
            return {};
        },
        [&](auto, app::Status result) noexcept {
            destroyedBeforeDelivery =
                destroyed == worker &&
                (failWork ? !result && result.error().code == domain::ErrorCode::Internal : result.has_value());
        }));
    REQUIRE(host.root.deliverOne(true));
    CHECK(worker != std::this_thread::get_id());
    CHECK(destroyedBeforeDelivery);
    CHECK(destroyed == worker);
    REQUIRE(host.root.shutdown());
}

TEST_CASE("storage lifecycle uses the same database thread as ordinary work", "[execution]") {
    std::thread::id database{};
    Fixture         host;
    REQUIRE(host.root.start({.sampleRate = 48000}));
    REQUIRE(host.root.post(
        app::WorkerDomain::Database, request(),
        [&](const auto&, std::stop_token) -> app::Status {
            database = std::this_thread::get_id();
            return {};
        },
        [](auto, app::Status) noexcept {}));
    REQUIRE(host.root.deliverOne(true));
    REQUIRE(host.root.shutdown());
    CHECK(database != std::this_thread::get_id());
    CHECK(host.observed.captureThread == std::this_thread::get_id());
    CHECK(host.observed.openThread == database);
    CHECK(host.observed.saveThread == database);
    CHECK(host.observed.checkpointThread == database);
    CHECK(host.observed.closeThread == database);
}

TEST_CASE("storage failures preserve database thread cleanup", "[execution]") {
    Fixture host;
    SECTION("partially opened storage is closed on its opening thread") {
        host.observed.failOpen = true;
        const auto result{host.root.start({.sampleRate = 48000})};
        REQUIRE_FALSE(result);
        CHECK(result.error().code == domain::ErrorCode::StorageFailure);
        CHECK(host.observed.captureThread == std::thread::id{});
        CHECK(host.observed.checkpointThread == std::thread::id{});
    }
    SECTION("failed capture skips the write and still checkpoints") {
        host.observed.failCapture = true;
        REQUIRE(host.root.start({.sampleRate = 48000}));
        const auto result{host.root.shutdown()};
        REQUIRE_FALSE(result);
        CHECK(result.error().code == domain::ErrorCode::AudioDeviceUnavailable);
        CHECK(host.observed.checkpointThread == host.observed.openThread);
    }
    CHECK(host.observed.saveThread == std::thread::id{});
    CHECK(host.observed.openThread != std::this_thread::get_id());
    CHECK(host.observed.closeThread == host.observed.openThread);
}

TEST_CASE("all four domains execute FIFO on distinct workers and deliver on the owner", "[execution]") {
    constexpr std::array targets{app::WorkerDomain::Music, app::WorkerDomain::Audio, app::WorkerDomain::Database,
                                 app::WorkerDomain::Plugin};
    std::array<std::thread::id, 4> owners;
    std::array<int, 4>             executed{};
    std::array<int, 4>             delivered{};
    const auto                     owner      = std::this_thread::get_id();
    bool                           consistent = true;
    Fixture                        host;
    REQUIRE(host.root.start({.sampleRate = 48000}));
    for (std::size_t i = 0; i < targets.size(); ++i) {
        for (int seq = 0; seq < 2; ++seq) {
            auto ctx = request();
            REQUIRE(host.root.post(
                targets[i], ctx,
                [&, i, seq](const auto&, std::stop_token) -> app::Status {
                    if (seq == 0)
                        owners[i] = std::this_thread::get_id();
                    if (owners[i] != std::this_thread::get_id() || executed[i]++ != seq) {
                        throw std::logic_error("wrong worker or order");
                    }
                    return {};
                },
                [&, i, seq, wanted = ctx.operationId](auto id, app::Status result) noexcept {
                    consistent &= result.has_value() && id == wanted && std::this_thread::get_id() == owner &&
                                  delivered[i] == seq;
                    ++delivered[i];
                }));
        }
    }
    while (host.root.deliverOne(true)) {
    }
    CHECK(consistent);
    CHECK(std::ranges::all_of(delivered, [](int count) { return count == 2; }));
    CHECK(std::set<std::thread::id>(owners.begin(), owners.end()).size() == targets.size());
    CHECK(std::ranges::find(owners, owner) == owners.end());
    REQUIRE(host.root.shutdown());
}

TEST_CASE("shutdown wakes running work and drains a full queue before final save", "[execution]") {
    constexpr auto                     capacity = app::pluginDomain.queueCapacity;
    std::binary_semaphore              entered{0};
    std::mutex                         mutex;
    std::condition_variable_any        wake;
    std::array<unsigned, capacity + 1> deliveries{};
    std::atomic<unsigned>              queuedRuns{};
    bool                               facts = true;
    Fixture                            host;
    REQUIRE(host.root.start({.sampleRate = 48000}));
    auto receive = [&](std::size_t index, domain::OperationId expected) {
        return [&, index, expected](domain::OperationId id, app::Status result) noexcept {
            facts &= id == expected;
            if (index == 0) {
                facts &= result.has_value();
            } else {
                facts &=
                    !result && result.error().code == domain::ErrorCode::Cancelled && result.error().operation == id;
            }
            ++deliveries[index];
            ++host.observed.completions;
        };
    };
    auto first = request();
    REQUIRE(host.root.post(
        app::WorkerDomain::Plugin, first,
        [&](const auto&, std::stop_token stop) -> app::Status {
            std::unique_lock lock{mutex};
            entered.release();
            wake.wait_for(lock, stop, 5s, [] { return false; });
            if (!stop.stop_requested())
                throw std::runtime_error("work was not woken by shutdown");
            return {}; /* A completed external effect retains its successful result. */
        },
        receive(0, first.operationId)));
    REQUIRE(entered.try_acquire_for(3s));
    const auto queued = [&](const auto&, std::stop_token) -> app::Status {
        ++queuedRuns;
        return {};
    };
    for (std::size_t i = 1; i <= capacity; ++i) {
        auto ctx = request();
        REQUIRE(host.root.post(app::WorkerDomain::Plugin, ctx, queued, receive(i, ctx.operationId)));
    }
    auto       rejected = request();
    const auto extra    = host.root.post(app::WorkerDomain::Plugin, rejected, queued, receive(0, rejected.operationId));
    REQUIRE_FALSE(extra);
    CHECK(extra.error().code == domain::ErrorCode::Busy);
    CHECK(extra.error().messageKey == "execution.queue_full");
    CHECK(extra.error().operation == rejected.operationId);
    REQUIRE(host.root.shutdown());
    CHECK(facts);
    CHECK(queuedRuns == 0);
    CHECK(std::ranges::all_of(deliveries, [](auto n) { return n == 1; }));
    CHECK(host.observed.atSave == capacity + 1);
    REQUIRE(host.root.shutdown());
    CHECK(host.observed.completions == capacity + 1);
    const auto closed = host.root.post(app::WorkerDomain::Plugin, rejected, queued, receive(0, rejected.operationId));
    REQUIRE_FALSE(closed);
    CHECK(closed.error().code == domain::ErrorCode::InvalidState);
}

TEST_CASE("undelivered results bound admission even after the ordinary queue empties", "[execution]") {
    std::binary_semaphore ran{0};
    std::size_t           delivered{};
    Fixture               host;
    REQUIRE(host.root.start({.sampleRate = 48000}));
    auto submit = [&] {
        return host.root.post(
            app::WorkerDomain::Plugin, request(),
            [&](const auto&, std::stop_token) -> app::Status {
                ran.release();
                return {};
            },
            [&](auto, app::Status) noexcept { ++delivered; });
    };
    for (std::size_t i = 0; i <= app::pluginDomain.queueCapacity; ++i) {
        REQUIRE(submit());
        REQUIRE(ran.try_acquire_for(3s));
    }
    const auto saturated = submit();
    REQUIRE_FALSE(saturated);
    CHECK(saturated.error().messageKey == "execution.completion_full");
    CHECK(saturated.error().safeDetails.at("queueDepth") == "0");
    REQUIRE(host.root.deliverOne(true));
    REQUIRE(submit());
    while (host.root.deliverOne(true)) {
    }
    CHECK(delivered == app::pluginDomain.queueCapacity + 2);
    REQUIRE(host.root.shutdown());
}

TEST_CASE("queued cancellation expiry and worker exceptions reach the owner once", "[execution]") {
    std::binary_semaphore                           entered{0}, release{0};
    std::array<std::optional<domain::ErrorCode>, 4> errors{};
    unsigned                                        invoked{};
    Fixture                                         host;
    REQUIRE(host.root.start({.sampleRate = 48000}));
    auto receive = [&](std::size_t i) {
        return [&, i](auto, app::Status result) noexcept {
            if (!result)
                errors[i] = result.error().code;
            ++host.observed.completions;
        };
    };
    REQUIRE(host.root.post(
        app::WorkerDomain::Music, request(),
        [&](const auto&, std::stop_token) -> app::Status {
            entered.release();
            if (!release.try_acquire_for(5s))
                throw std::runtime_error("gate timeout");
            return {};
        },
        receive(0)));
    REQUIRE(entered.try_acquire_for(3s));
    const auto body = [&](const auto&, std::stop_token) -> app::Status {
        ++invoked;
        return {};
    };
    auto cancelled = request();
    REQUIRE(host.root.post(app::WorkerDomain::Music, cancelled, body, receive(1)));
    cancelled.cancellation.cancel();
    auto expired     = request();
    expired.deadline = Clock::now() + 100ms;
    REQUIRE(host.root.post(app::WorkerDomain::Music, expired, body, receive(2)));
    REQUIRE(host.root.post(
        app::WorkerDomain::Music, request(),
        [](const auto&, std::stop_token) -> app::Status { throw std::runtime_error("private data"); }, receive(3)));
    std::this_thread::sleep_until(expired.deadline);
    release.release();
    while (host.root.deliverOne(true)) {
    }
    CHECK(invoked == 0);
    CHECK_FALSE(errors[0]);
    CHECK(errors[1] == domain::ErrorCode::Cancelled);
    CHECK(errors[2] == domain::ErrorCode::DeadlineExceeded);
    CHECK(errors[3] == domain::ErrorCode::Internal);
    CHECK(host.observed.completions == 4);
    REQUIRE(host.root.shutdown());
}
TEST_CASE("owner completion can dispatch and post without recursively closing or pumping", "[execution]") {
    bool    dispatched{}, reentrantBusy{}, nestedPump{}, secondDelivered{};
    Fixture host;
    REQUIRE(host.root.start({.sampleRate = 48000}));
    const auto ok = [](const auto&, std::stop_token) -> app::Status { return {}; };
    REQUIRE(host.root.post(app::WorkerDomain::Music, request(), ok, [&](auto, app::Status) noexcept {
        dispatched        = host.root.dispatch([] { return app::Status{}; }).has_value();
        const auto nested = host.root.shutdown();
        reentrantBusy     = !nested && nested.error().code == domain::ErrorCode::Busy;
        nestedPump        = host.root.deliverOne(true);
        static_cast<void>(
            host.root.post(app::WorkerDomain::Database, request(), ok,
                           [&](auto, app::Status result) noexcept { secondDelivered = result.has_value(); }));
    }));
    REQUIRE(host.root.deliverOne(true));
    CHECK(dispatched);
    CHECK(reentrantBusy);
    CHECK_FALSE(nestedPump);
    REQUIRE(host.root.deliverOne(true));
    CHECK(secondDelivered);
    CHECK_FALSE(host.root.deliverOne(true));
    REQUIRE(host.root.shutdown());
}

} /* namespace */
