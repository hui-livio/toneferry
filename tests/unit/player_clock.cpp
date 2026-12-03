#include "toneferry/core/application/player_contract.hpp"
#include "virtual_clock.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <stdexcept>

namespace {
namespace app    = toneferry::core::application;
namespace audio  = toneferry::core::audio;
namespace domain = toneferry::core::domain;
using namespace std::chrono_literals;

struct PlayerClockFixture {
    toneferry::test::VirtualClock time;
    bool                          failClockRead = false;
    app::PlayerService            player{[this] {
        if (failClockRead) {
            throw std::runtime_error("injected clock failure");
        }
        return time.now();
    }};

    app::PlaybackSnapshot apply(const auto& input) {
        const auto result = player.handle(input);
        REQUIRE(result);
        return *result;
    }
    app::PlaybackEventContext load(std::optional<std::uint32_t> duration = 1000) {
        const app::PlaybackItem item{domain::QueueItemId{domain::Uuid::randomV4()},
                                     domain::TrackId{domain::Uuid::randomV4()}, duration};
        REQUIRE(player.handle(app::LoadCommand{item, true}));
        return player.eventContext();
    }
    void start(const app::PlaybackEventContext& context) {
        REQUIRE(player.handle(app::BufferingStarted{context}));
        REQUIRE(apply(app::PlaybackStarted{context, time.now()}).state == app::PlaybackState::Playing);
    }
    app::PlaybackClockUpdated tick(const app::PlaybackEventContext& context, std::uint32_t position) {
        time.advanceBy(50ms);
        return {
            context,
            {.session    = context.session,
              .generation = context.generation,
              .sampleRate = 1000,
              .positionMs = position,
              .sampledAt  = time.now()}
        };
    }
    void expectIgnored(const app::PlaybackClockUpdated& event) {
        const auto before = player.snapshot();
        const auto result = player.handle(event);
        REQUIRE(result);
        CHECK(result->revision == before.revision);
        CHECK(result->positionMs == before.positionMs);
        CHECK(result->state == before.state);
    }
};

TEST_CASE_METHOD(PlayerClockFixture, "player projects the audio clock position, not queued frames",
                 "[application][clock]") {
    const auto context = load();
    start(context);
    audio::AudioClock clock{context.session, context.generation, 48000, 0, time.now()};
    REQUIRE(clock.setRunning(true, time.now()));
    time.advanceBy(50ms);
    const audio::OutputTiming timing{.renderedFrames = 2400, .queuedFrames = 4800, .latencyMs = 100, .precise = true};
    REQUIRE(clock.observe({context.session, context.generation, 7200, timing, time.now()}));
    const auto                      before = player.snapshot();
    const app::PlaybackClockUpdated event{context, clock.snapshot()};
    const auto                      updated = player.handle(event);
    REQUIRE(updated);
    CHECK(updated->positionMs == 50);
    CHECK(updated->revision == before.revision + 1);
    CHECK(updated->bufferedMs == before.bufferedMs);
    expectIgnored(event);

    // Even an unchanged position consumes its timestamp, but does not publish a revision.
    const auto late = tick(context, 70);
    expectIgnored(tick(context, 50));
    expectIgnored(late);
    expectIgnored(tick(context, 45));
    const auto atEnd = player.handle(tick(context, 1050));
    REQUIRE(atEnd);
    CHECK(atEnd->positionMs == 1000);
    CHECK(atEnd->state == app::PlaybackState::Playing);  // A clock sample is not EOF.
    expectIgnored(tick(context, 1200));
}

TEST_CASE_METHOD(PlayerClockFixture, "queued playback start uses the audio start time rather than delivery time",
                 "[application][clock]") {
    const auto context = load();
    REQUIRE(player.handle(app::BufferingStarted{context}));
    const app::PlaybackStarted started{context, time.now()};
    // This sample was produced 50 ms after start. Both notifications arrive together at 100 ms.
    const auto afterStart   = tick(context, 50);
    auto       atStart      = afterStart;
    atStart.clock.sampledAt = started.startedAt;
    time.advanceBy(50ms);
    const auto playing = apply(started);
    expectIgnored(atStart);
    const auto projected = apply(afterStart);
    CHECK(projected.revision == playing.revision + 1);
    CHECK(projected.positionMs == 50);
    CHECK(apply(app::PauseCommand{}).positionMs == 50);
}

TEST_CASE_METHOD(PlayerClockFixture, "future-dated playback start does not change buffering state",
                 "[application][clock]") {
    const auto context   = load();
    const auto buffering = apply(app::BufferingStarted{context});
    const auto rejected  = player.handle(app::PlaybackStarted{context, time.now() + 1ms});
    REQUIRE_FALSE(rejected);
    CHECK(rejected.error().error.code == domain::ErrorCode::InvalidArgument);
    CHECK(player.snapshot().revision == buffering.revision);
    CHECK(player.snapshot().state == app::PlaybackState::Buffering);
    REQUIRE(apply(app::PlaybackStarted{context, time.now()}).state == app::PlaybackState::Playing);
}

TEST_CASE_METHOD(PlayerClockFixture, "clock failure leaves retained play and resume commands uncommitted",
                 "[application][clock]") {
    const auto context = load();
    start(context);
    REQUIRE(apply(tick(context, 100)).positionMs == 100);
    const auto         paused  = apply(app::PauseCommand{});
    app::PlayerCommand command = app::ResumeCommand{};
    SECTION("resume") {}
    SECTION("play") { command = app::PlayCommand{}; }
    failClockRead = true;
    REQUIRE_THROWS_AS(player.handle(command), std::runtime_error);
    const auto unchanged = player.snapshot();
    CHECK(unchanged.intent == paused.intent);
    CHECK(unchanged.state == paused.state);
    CHECK(unchanged.userInitiated == paused.userInitiated);
    CHECK(unchanged.positionMs == paused.positionMs);
    CHECK(unchanged.revision == paused.revision);
    CHECK(unchanged.session == paused.session);
    CHECK(unchanged.generation == paused.generation);
    CHECK(unchanged.operation == paused.operation);
    CHECK(unchanged.pipelineRetained);

    failClockRead      = false;
    const auto delayed = tick(context, 150);
    time.advanceBy(1ms);
    const auto resumed = apply(command);
    CHECK(resumed.state == app::PlaybackState::Playing);
    CHECK(resumed.revision == paused.revision + 1);
    expectIgnored(delayed);
    REQUIRE(apply(tick(context, 200)).positionMs == 200);
}

TEST_CASE_METHOD(PlayerClockFixture, "player drops clock events from inactive playback intervals",
                 "[application][clock]") {
    const auto context = load(std::nullopt);
    expectIgnored(tick(context, 10));
    REQUIRE(player.handle(app::BufferingStarted{context}));
    const auto buffered = tick(context, 20);
    expectIgnored(buffered);
    time.advanceBy(1ms);
    REQUIRE(player.handle(app::PlaybackStarted{context, time.now()}));
    expectIgnored(buffered);
    REQUIRE(apply(tick(context, 1500)).positionMs == 1500);  // Unknown duration has no inferred upper bound.
    const auto late = tick(context, 1600);
    SECTION("retained pause and resume command") {
        REQUIRE(player.handle(app::PauseCommand{}));
        expectIgnored(late);
        time.advanceBy(1ms);
        REQUIRE(player.handle(app::ResumeCommand{}));
    }
    SECTION("retained pause and play command") {
        REQUIRE(player.handle(app::PauseCommand{}));
        expectIgnored(late);
        time.advanceBy(1ms);
        REQUIRE(player.handle(app::PlayCommand{}));
    }
    expectIgnored(late);
    REQUIRE(apply(tick(context, 1700)).positionMs == 1700);
}

TEST_CASE_METHOD(PlayerClockFixture, "player validates clock event identity and freshness before advancing",
                 "[application][clock]") {
    const auto old = load();
    start(old);
    REQUIRE(apply(tick(old, 600)).positionMs == 600);
    const auto late = tick(old, 650);
    REQUIRE(apply(app::SeekCommand{150}).state == app::PlaybackState::Seeking);
    const auto current = player.eventContext();
    expectIgnored(tick(current, 200));
    start(current);
    expectIgnored(late);
    auto invalid = tick(current, 650);
    SECTION("old clock delivered with current context") { invalid.clock.generation = old.generation; }
    SECTION("wrong session inside payload") {
        invalid.clock.session = domain::PlaybackSessionId{domain::Uuid::randomV4()};
    }
    SECTION("wrong operation") { invalid.context.operation = old.operation; }
    SECTION("expired context") { invalid.context.deadline = time.now(); }
    SECTION("cancelled context") {
        domain::CancellationToken cancelled;
        cancelled.cancel();
        invalid.context.cancellation = cancelled.observe();
    }
    SECTION("future sample cannot poison subsequent updates") { invalid.clock.sampledAt += 10s; }
    expectIgnored(invalid);
    CHECK(player.snapshot().positionMs == 150);
    REQUIRE(apply(tick(current, 200)).positionMs == 200);
    const auto previousTrack = tick(current, 250);
    const auto next          = load();
    start(next);
    expectIgnored(previousTrack);
    REQUIRE(apply(tick(next, 10)).positionMs == 10);
    REQUIRE(player.handle(app::StopCommand{}));
    expectIgnored(tick(next, 30));
}
}  // namespace
