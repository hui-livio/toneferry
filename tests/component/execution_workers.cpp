#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;

namespace
{
namespace app    = tone_ferry::core::application;
namespace audio  = tone_ferry::core::audio;
namespace domain = tone_ferry::core::domain;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

domain::OperationContext request()
{
    return {.operationId_  = domain::OperationId{domain::Uuid::random_v4()},
            .deadline_     = Clock::time_point::max(),
            .cancellation_ = {},
            .retryBudget_  = {}};
}

struct Services final : app::ICompositionServices
{
    std::size_t     completions_{};
    std::size_t     atSave_{};
    std::thread::id openThread_{}, captureThread_{}, saveThread_{}, checkpointThread_{}, closeThread_{};
    bool            failOpen_{}, failCapture_{};

    app::Status open_storage() override
    {
        openThread_ = std::this_thread::get_id();
        if (failOpen_)
        {
            return std::unexpected(domain::ServiceError{
                .code_ = domain::ErrorCode::StorageFailure, .messageKey_ = "test.open", .safeDetails_ = {}});
        }
        return {};
    }

    app::Status start_plugin_worker() override
    {
        return {};
    }

    void notify_closing() noexcept override
    {
    }

    app::Status quiesce_work(Clock::time_point) noexcept override
    {
        return {};
    }

    domain::Result<app::PlaybackCheckpoint> capture_playback_state(const domain::Result<audio::OutputTiming>&,
                                                                   Clock::time_point) override
    {
        captureThread_ = std::this_thread::get_id();
        if (failCapture_)
        {
            return std::unexpected(domain::ServiceError{
                .code_ = domain::ErrorCode::AudioDeviceUnavailable, .messageKey_ = "test.capture", .safeDetails_ = {}});
        }
        return app::PlaybackCheckpoint{};
    }

    app::Status save_playback_state(app::PlaybackCheckpoint, Clock::time_point) override
    {
        saveThread_ = std::this_thread::get_id();
        atSave_     = completions_;
        return {};
    }

    app::Status checkpoint_storage(Clock::time_point) override
    {
        checkpointThread_ = std::this_thread::get_id();
        return {};
    }

    void close_storage() noexcept override
    {
        closeThread_ = std::this_thread::get_id();
    }

    void release_platform() noexcept override
    {
    }
};

struct Fixture
{
    std::unique_ptr<Services> services_ = std::make_unique<Services>();
    Services&                 observed_ = *services_;
    app::CompositionRoot      root_{std::move(services_), audio::make_null_audio_output()};
};

TEST_CASE("work captures are destroyed on the worker before completion delivery", "[execution]")
{
    std::thread::id worker{}, destroyed{};

    struct Resource
    {
        std::thread::id& observed_;

        ~Resource()
        {
            observed_ = std::this_thread::get_id();
        }
    };

    const bool failWork{GENERATE(false, true)};
    bool       destroyedBeforeDelivery{};
    Fixture    host;
    REQUIRE(host.root_.start({.sampleRate_ = 48000}));
    REQUIRE(host.root_.post(
        app::WorkerDomain::Plugin, request(),
        [&, resource = std::unique_ptr<Resource>{}](const auto&, std::stop_token) mutable -> app::Status {
            worker   = std::this_thread::get_id();
            resource = std::make_unique<Resource>(destroyed);
            if (failWork)
            {
                throw std::runtime_error("test.work");
            }
            return {};
        },
        [&](auto, app::Status result) noexcept {
            destroyedBeforeDelivery =
                destroyed == worker &&
                (failWork ? !result && result.error().code_ == domain::ErrorCode::Internal : result.has_value());
        }));
    REQUIRE(host.root_.deliver_one(true));
    CHECK(worker != std::this_thread::get_id());
    CHECK(destroyedBeforeDelivery);
    CHECK(destroyed == worker);
    REQUIRE(host.root_.shutdown());
}

TEST_CASE("storage lifecycle uses the same database thread as ordinary work", "[execution]")
{
    std::thread::id database{};
    Fixture         host;
    REQUIRE(host.root_.start({.sampleRate_ = 48000}));
    REQUIRE(host.root_.post(
        app::WorkerDomain::Database, request(),
        [&](const auto&, std::stop_token) -> app::Status {
            database = std::this_thread::get_id();
            return {};
        },
        [](auto, app::Status) noexcept {}));
    REQUIRE(host.root_.deliver_one(true));
    REQUIRE(host.root_.shutdown());
    CHECK(database != std::this_thread::get_id());
    CHECK(host.observed_.captureThread_ == std::this_thread::get_id());
    CHECK(host.observed_.openThread_ == database);
    CHECK(host.observed_.saveThread_ == database);
    CHECK(host.observed_.checkpointThread_ == database);
    CHECK(host.observed_.closeThread_ == database);
}

TEST_CASE("storage failures preserve database thread cleanup", "[execution]")
{
    Fixture host;
    SECTION("partially opened storage is closed on its opening thread")
    {
        host.observed_.failOpen_ = true;
        const auto result{host.root_.start({.sampleRate_ = 48000})};
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ == domain::ErrorCode::StorageFailure);
        CHECK(host.observed_.captureThread_ == std::thread::id{});
        CHECK(host.observed_.checkpointThread_ == std::thread::id{});
    }
    SECTION("failed capture skips the write and still checkpoints")
    {
        host.observed_.failCapture_ = true;
        REQUIRE(host.root_.start({.sampleRate_ = 48000}));
        const auto result{host.root_.shutdown()};
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ == domain::ErrorCode::AudioDeviceUnavailable);
        CHECK(host.observed_.checkpointThread_ == host.observed_.openThread_);
    }
    CHECK(host.observed_.saveThread_ == std::thread::id{});
    CHECK(host.observed_.openThread_ != std::this_thread::get_id());
    CHECK(host.observed_.closeThread_ == host.observed_.openThread_);
}

TEST_CASE("all four domains execute FIFO on distinct workers and deliver on the owner", "[execution]")
{
    constexpr std::array kTargets{app::WorkerDomain::Music, app::WorkerDomain::Audio, app::WorkerDomain::Database,
                                  app::WorkerDomain::Plugin};
    std::array<std::thread::id, 4> owners;
    std::array<int, 4>             executed{};
    std::array<int, 4>             delivered{};
    const auto                     owner      = std::this_thread::get_id();
    bool                           consistent = true;
    Fixture                        host;
    REQUIRE(host.root_.start({.sampleRate_ = 48000}));
    for (std::size_t i = 0; i < kTargets.size(); ++i)
    {
        for (int seq = 0; seq < 2; ++seq)
        {
            auto ctx = request();
            REQUIRE(host.root_.post(
                kTargets[i], ctx,
                [&, i, seq](const auto&, std::stop_token) -> app::Status {
                    if (seq == 0)
                        owners[i] = std::this_thread::get_id();
                    if (owners[i] != std::this_thread::get_id() || executed[i]++ != seq)
                    {
                        throw std::logic_error("wrong worker or order");
                    }
                    return {};
                },
                [&, i, seq, wanted = ctx.operationId_](auto id, app::Status result) noexcept {
                    consistent &= result.has_value() && id == wanted && std::this_thread::get_id() == owner &&
                                  delivered[i] == seq;
                    ++delivered[i];
                }));
        }
    }
    while (host.root_.deliver_one(true))
    {
    }
    CHECK(consistent);
    CHECK(std::ranges::all_of(delivered, [](int count) { return count == 2; }));
    CHECK(std::set<std::thread::id>(owners.begin(), owners.end()).size() == kTargets.size());
    CHECK(std::ranges::find(owners, owner) == owners.end());
    REQUIRE(host.root_.shutdown());
}

TEST_CASE("shutdown wakes running work and drains a full queue before final save", "[execution]")
{
    constexpr auto                      kCapacity = app::kPluginDomain.queueCapacity_;
    std::binary_semaphore               entered{0};
    std::mutex                          mutex;
    std::condition_variable_any         wake;
    std::array<unsigned, kCapacity + 1> deliveries{};
    std::atomic<unsigned>               queuedRuns{};
    bool                                facts = true;
    Fixture                             host;
    REQUIRE(host.root_.start({.sampleRate_ = 48000}));
    auto receive = [&](std::size_t index, domain::OperationId expected) {
        return [&, index, expected](domain::OperationId id, app::Status result) noexcept {
            facts &= id == expected;
            if (index == 0)
            {
                facts &= result.has_value();
            }
            else
            {
                facts &=
                    !result && result.error().code_ == domain::ErrorCode::Cancelled && result.error().operation_ == id;
            }
            ++deliveries[index];
            ++host.observed_.completions_;
        };
    };
    auto first = request();
    REQUIRE(host.root_.post(
        app::WorkerDomain::Plugin, first,
        [&](const auto&, std::stop_token stop) -> app::Status {
            std::unique_lock lock{mutex};
            entered.release();
            wake.wait_for(lock, stop, 5s, [] { return false; });
            if (!stop.stop_requested())
                throw std::runtime_error("work was not woken by shutdown");
            return {}; /* A completed external effect retains its successful result. */
        },
        receive(0, first.operationId_)));
    REQUIRE(entered.try_acquire_for(3s));
    const auto queued = [&](const auto&, std::stop_token) -> app::Status {
        ++queuedRuns;
        return {};
    };
    for (std::size_t i = 1; i <= kCapacity; ++i)
    {
        auto ctx = request();
        REQUIRE(host.root_.post(app::WorkerDomain::Plugin, ctx, queued, receive(i, ctx.operationId_)));
    }
    auto       rejected = request();
    const auto extra = host.root_.post(app::WorkerDomain::Plugin, rejected, queued, receive(0, rejected.operationId_));
    REQUIRE_FALSE(extra);
    CHECK(extra.error().code_ == domain::ErrorCode::Busy);
    CHECK(extra.error().messageKey_ == "execution.queue_full");
    CHECK(extra.error().operation_ == rejected.operationId_);
    REQUIRE(host.root_.shutdown());
    CHECK(facts);
    CHECK(queuedRuns == 0);
    CHECK(std::ranges::all_of(deliveries, [](auto n) { return n == 1; }));
    CHECK(host.observed_.atSave_ == kCapacity + 1);
    REQUIRE(host.root_.shutdown());
    CHECK(host.observed_.completions_ == kCapacity + 1);
    const auto closed = host.root_.post(app::WorkerDomain::Plugin, rejected, queued, receive(0, rejected.operationId_));
    REQUIRE_FALSE(closed);
    CHECK(closed.error().code_ == domain::ErrorCode::InvalidState);
}

TEST_CASE("undelivered results bound admission even after the ordinary queue empties", "[execution]")
{
    std::binary_semaphore ran{0};
    std::size_t           delivered{};
    Fixture               host;
    REQUIRE(host.root_.start({.sampleRate_ = 48000}));
    auto submit = [&] {
        return host.root_.post(
            app::WorkerDomain::Plugin, request(),
            [&](const auto&, std::stop_token) -> app::Status {
                ran.release();
                return {};
            },
            [&](auto, app::Status) noexcept { ++delivered; });
    };
    for (std::size_t i = 0; i <= app::kPluginDomain.queueCapacity_; ++i)
    {
        REQUIRE(submit());
        REQUIRE(ran.try_acquire_for(3s));
    }
    const auto saturated = submit();
    REQUIRE_FALSE(saturated);
    CHECK(saturated.error().messageKey_ == "execution.completion_full");
    CHECK(saturated.error().safeDetails_.at("queueDepth") == "0");
    REQUIRE(host.root_.deliver_one(true));
    REQUIRE(submit());
    while (host.root_.deliver_one(true))
    {
    }
    CHECK(delivered == app::kPluginDomain.queueCapacity_ + 2);
    REQUIRE(host.root_.shutdown());
}

TEST_CASE("queued cancellation expiry and worker exceptions reach the owner once", "[execution]")
{
    std::binary_semaphore                           entered{0}, release{0};
    std::array<std::optional<domain::ErrorCode>, 4> errors{};
    unsigned                                        invoked{};
    Fixture                                         host;
    REQUIRE(host.root_.start({.sampleRate_ = 48000}));
    auto receive = [&](std::size_t i) {
        return [&, i](auto, app::Status result) noexcept {
            if (!result)
                errors[i] = result.error().code_;
            ++host.observed_.completions_;
        };
    };
    REQUIRE(host.root_.post(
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
    REQUIRE(host.root_.post(app::WorkerDomain::Music, cancelled, body, receive(1)));
    cancelled.cancellation_.cancel();
    auto expired      = request();
    expired.deadline_ = Clock::now() + 100ms;
    REQUIRE(host.root_.post(app::WorkerDomain::Music, expired, body, receive(2)));
    REQUIRE(host.root_.post(
        app::WorkerDomain::Music, request(),
        [](const auto&, std::stop_token) -> app::Status { throw std::runtime_error("private data"); }, receive(3)));
    std::this_thread::sleep_until(expired.deadline_);
    release.release();
    while (host.root_.deliver_one(true))
    {
    }
    CHECK(invoked == 0);
    CHECK_FALSE(errors[0]);
    CHECK(errors[1] == domain::ErrorCode::Cancelled);
    CHECK(errors[2] == domain::ErrorCode::DeadlineExceeded);
    CHECK(errors[3] == domain::ErrorCode::Internal);
    CHECK(host.observed_.completions_ == 4);
    REQUIRE(host.root_.shutdown());
}

TEST_CASE("owner completion can dispatch and post without recursively closing or pumping", "[execution]")
{
    bool    dispatched{}, reentrantBusy{}, nestedPump{}, secondDelivered{};
    Fixture host;
    REQUIRE(host.root_.start({.sampleRate_ = 48000}));
    const auto ok = [](const auto&, std::stop_token) -> app::Status { return {}; };
    REQUIRE(host.root_.post(app::WorkerDomain::Music, request(), ok, [&](auto, app::Status) noexcept {
        dispatched        = host.root_.dispatch([] { return app::Status{}; }).has_value();
        const auto nested = host.root_.shutdown();
        reentrantBusy     = !nested && nested.error().code_ == domain::ErrorCode::Busy;
        nestedPump        = host.root_.deliver_one(true);
        static_cast<void>(
            host.root_.post(app::WorkerDomain::Database, request(), ok,
                            [&](auto, app::Status result) noexcept { secondDelivered = result.has_value(); }));
    }));
    REQUIRE(host.root_.deliver_one(true));
    CHECK(dispatched);
    CHECK(reentrantBusy);
    CHECK_FALSE(nestedPump);
    REQUIRE(host.root_.deliver_one(true));
    CHECK(secondDelivered);
    CHECK_FALSE(host.root_.deliver_one(true));
    REQUIRE(host.root_.shutdown());
}

} /* namespace */

TEST_CASE("synchronous database replies release capacity without owner polling", "[execution][database]")
{
    Fixture host;
    REQUIRE(host.root_.start({.sampleRate_ = 48000}));
    const auto database{host.observed_.openThread_};
    for (std::size_t i{}; i < app::kDatabaseDomain.queueCapacity_ * 2; ++i)
    {
        auto       reply{std::make_shared<std::promise<bool>>()};
        auto       ready{reply->get_future()};
        const auto context{request()};
        const bool fail{i % 3 == 0};
        REQUIRE(host.root_.post_database_reply(
            context,
            [fail](const auto&, std::stop_token) -> app::Status {
                if (fail)
                    throw std::runtime_error("database action");
                return {};
            },
            [reply, database, id = context.operationId_, fail](auto completed, app::Status status) noexcept {
                reply->set_value(
                    std::this_thread::get_id() == database && id == completed &&
                    (fail ? !status && status.error().code_ == domain::ErrorCode::Internal : status.has_value()));
            }));
        REQUIRE(ready.wait_for(3s) == std::future_status::ready);
        CHECK(ready.get());
    }
    CHECK_FALSE(host.root_.deliver_one(true));
    REQUIRE(host.root_.shutdown());
}
