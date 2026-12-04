#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

import std;
import toneferry.core.application;
import toneferry.core.audio;
import toneferry.core.domain;
import toneferry.test.player_clock_sample;
import toneferry.test.virtual_clock;

namespace {
namespace app    = toneferry::core::application;
namespace audio  = toneferry::core::audio;
namespace domain = toneferry::core::domain;
using toneferry::test::checkpointAt;
using toneferry::test::clockAt;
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
    app::PlaybackEventContext load(std::optional<std::uint32_t> duration = 1000, bool seekable = true) {
        const app::PlaybackItem item{
            domain::QueueItemId{domain::Uuid::randomV4()},
            domain::TrackId{domain::Uuid::randomV4()},
            duration,
            app::PlaybackSource{domain::SourceId{domain::Uuid::randomV4()}, seekable}
        };
        REQUIRE(player.handle(app::LoadCommand{item, true}));
        return player.eventContext();
    }
    app::PlaybackStarted start(const app::PlaybackEventContext& context, std::uint32_t startPositionMs) {
        REQUIRE(player.handle(app::BufferingStarted{context}));
        const app::PlaybackStarted started{context, time.now(), startPositionMs};
        REQUIRE(apply(started).state == app::PlaybackState::Playing);
        return started;
    }
    app::PlaybackStarted seekStart(const app::PlaybackEventContext& context, const app::PlaybackSnapshot& request,
                                   std::uint32_t actualMs) {
        REQUIRE(request.source);
        return {
            context, time.now(), actualMs, app::PlaybackSource{*request.source, true},
            app::SeekLanding{request.positionMs}
        };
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
    start(context, 0);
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

    /* Even an unchanged position consumes its timestamp, but does not publish a revision. */
    const auto late = tick(context, 70);
    expectIgnored(tick(context, 50));
    expectIgnored(late);
    expectIgnored(tick(context, 45));
    const auto atEnd = player.handle(tick(context, 1050));
    REQUIRE(atEnd);
    CHECK(atEnd->positionMs == 1050);
    CHECK_FALSE(atEnd->durationMs);                     /* Catalog duration, not a measured EOF. */
    CHECK(atEnd->state == app::PlaybackState::Playing); /* A clock sample is not EOF. */
    CHECK(apply(tick(context, 1200)).positionMs == 1200);
}

TEST_CASE_METHOD(PlayerClockFixture, "reopening a nonseekable track adopts the new clock's media anchor",
                 "[application][clock]") {
    const auto old         = load(std::nullopt, false);
    const auto actualStart = start(old, 0);
    REQUIRE(apply(tick(old, 30'000)).positionMs == 30'000);
    const auto paused = apply(app::PlaybackPaused{
        old,
        std::nullopt,
        {app::ReleasedOutput{checkpointAt(actualStart, time.now(), 30000)},
                   app::DeviceInterruption{1, player.snapshot().resumeEpoch}}
    });
    REQUIRE_FALSE(paused.pipelineRetained);
    REQUIRE_FALSE(paused.canSeek);

    const auto resolving = apply(app::ResumeCommand{});
    const auto current   = player.eventContext();
    REQUIRE(current.generation != old.generation);
    REQUIRE(current.session != old.session);
    REQUIRE(resolving.positionMs ==
            30'000); /* Preserve the resume request until the new pipeline confirms its start. */
    const auto buffering = apply(app::BufferingStarted{current});
    /* A late start from the released session must not re-anchor the new one. */
    const auto stale = apply(app::PlaybackStarted{old, time.now(), 5'000});
    CHECK(stale.revision == buffering.revision);
    CHECK(stale.positionMs == 30'000);

    audio::AudioClock          clock{current.session, current.generation, 1000, 0, time.now()};
    const app::PlaybackStarted ready{current, time.now(), clock.snapshot().positionMs};
    SECTION("start arrives while buffering") { apply(ready); }
    SECTION("retained pause is acknowledged before the start arrives") {
        apply(app::OutputControlReady{current});
        const auto pause = apply(app::PauseCommand{});
        REQUIRE(pause.pendingPauseRequest);
        const auto held = apply(app::PlaybackPaused{current, *pause.pendingPauseRequest, {app::RetainedOutput{}}});
        REQUIRE(held.state == app::PlaybackState::Paused);
        REQUIRE(held.pipelineRetained);
        CHECK(held.positionMs == 30'000);
        const auto whilePaused = tick(current, 500);
        expectIgnored(whilePaused);
        time.advanceBy(1ms);

        SECTION("late anchor is accepted while paused, then resume uses it") {
            const auto confirmed = apply(ready);
            CHECK(confirmed.state == app::PlaybackState::Paused);
            CHECK(confirmed.intent == app::PlaybackIntent::Pause);
            CHECK(confirmed.positionMs == 0);
            CHECK(confirmed.revision == held.revision + 1);
            apply(app::ResumeCommand{});
        }
        SECTION("a resume request waits for the late anchor") {
            const auto waiting = apply(app::ResumeCommand{});
            REQUIRE(waiting.state == app::PlaybackState::Buffering);
            CHECK(waiting.intent == app::PlaybackIntent::Play);
            CHECK(waiting.positionMs == 30'000);
            expectIgnored(tick(current, 800));
            /* A new pause/play while waiting establishes a later fence without starting the clock. */
            const auto secondPause = apply(app::PauseCommand{});
            REQUIRE(secondPause.pendingPauseRequest);
            const auto duringSecondPause = tick(current, 750);
            time.advanceBy(1ms);
            REQUIRE(apply(app::PlayCommand{}).state == app::PlaybackState::Buffering);
            REQUIRE(apply(ready).state == app::PlaybackState::Buffering);
            REQUIRE(
                apply(app::PlaybackPaused{current, *secondPause.pendingPauseRequest, {app::RetainedOutput{}}}).state ==
                app::PlaybackState::Playing);
            expectIgnored(duringSecondPause);
        }
        expectIgnored(whilePaused); /* The queued start cannot move the sample fence behind resume. */
    }
    const auto started = player.snapshot();
    REQUIRE(started.state == app::PlaybackState::Playing);
    CHECK(started.generation == current.generation);
    CHECK(started.positionMs == 0);
    REQUIRE(clock.setRunning(true, time.now()));
    time.advanceBy(100ms);
    const audio::OutputTiming timing{.renderedFrames = 100, .precise = true};
    REQUIRE(clock.observe({current.session, current.generation, 100, timing, time.now()}));
    const auto updated = apply(app::PlaybackClockUpdated{current, clock.snapshot()});
    CHECK(updated.positionMs == 100);
    CHECK(updated.revision == started.revision + 1);
    expectIgnored(tick(old, 30'100));
    expectIgnored(tick(current, 90)); /* No backwards movement within the new generation. */
}

TEST_CASE_METHOD(PlayerClockFixture, "a pending media anchor cannot revive a superseded pipeline",
                 "[application][clock]") {
    const auto first = load();
    start(first, 0);
    REQUIRE(apply(tick(first, 600)).positionMs == 600);
    const auto seek    = apply(app::SeekCommand{300});
    const auto pending = player.eventContext();
    const auto ready   = seekStart(pending, seek, 305);
    const auto held    = apply(app::PlaybackPaused{
        pending, std::nullopt, {app::RetainedOutput{}, app::DeviceInterruption{1, player.snapshot().resumeEpoch}}
    });
    REQUIRE(held.state == app::PlaybackState::Paused);
    CHECK(apply(app::BufferingStarted{pending}).revision == held.revision);
    CHECK(apply(app::PlaybackPaused{
                    pending,
                    std::nullopt,
                    {app::RetainedOutput{}, app::DeviceInterruption{1, player.snapshot().resumeEpoch}}
    })
              .revision == held.revision);
    const auto future = player.handle(app::PlaybackStarted{pending, time.now() + 1ms, 0});
    REQUIRE_FALSE(future);
    CHECK(future.error().error.code == domain::ErrorCode::InvalidArgument);
    REQUIRE(player.snapshot().revision == held.revision);

    SECTION("pipeline is released while paused") {
        const auto released = apply(app::PlaybackPaused{
            pending, std::nullopt, {app::ReleasedOutput{}, app::DeviceInterruption{2, player.snapshot().resumeEpoch}}
        });
        REQUIRE_FALSE(released.session);
        REQUIRE_FALSE(released.pipelineRetained);
    }
    SECTION("another seek creates a new generation under the same session") {
        const auto seeking = apply(app::SeekCommand{400});
        REQUIRE(seeking.generation != pending.generation);
        REQUIRE(seeking.session == pending.session);
    }
    SECTION("preparation fails while the anchor is pending") {
        const auto failed = apply(app::PlaybackFailed{pending,
                                                      {.error = {.code        = domain::ErrorCode::DecodeFailed,
                                                                 .messageKey  = "test.decode_failed",
                                                                 .safeDetails = {}}}});
        REQUIRE(failed.state == app::PlaybackState::Failed);
    }
    const auto before = player.snapshot();
    const auto after  = apply(ready);
    CHECK(after.revision == before.revision);
    CHECK(after.positionMs == before.positionMs);
    CHECK(after.state == before.state);
}

TEST_CASE_METHOD(PlayerClockFixture, "a paused seek adopts its confirmed media anchor and retains it on resume",
                 "[application][clock]") {
    const auto old = load(1000);
    start(old, 0);
    REQUIRE(apply(tick(old, 700)).positionMs == 700);
    REQUIRE(apply(app::PauseCommand{}).state == app::PlaybackState::Paused);
    const auto seek = apply(app::SeekCommand{200});
    REQUIRE(seek.positionMs == 200);
    const auto current = player.eventContext();
    REQUIRE(apply(app::BufferingStarted{current}).state == app::PlaybackState::Buffering);
    std::uint32_t reported = 205, expected = 205;
    SECTION("first playable position after the seek target") {}
    SECTION("the first playable frame can disprove the catalog duration") {
        reported = 1005;
        expected = 1005;
    }
    const auto ready = apply(seekStart(current, seek, reported));
    CHECK(ready.state == app::PlaybackState::Paused);
    CHECK(ready.positionMs == expected);
    REQUIRE(ready.pendingPauseRequest);
    apply(app::PlaybackPaused{current, *ready.pendingPauseRequest, {app::RetainedOutput{}}});
    const auto resumed = apply(app::ResumeCommand{});
    CHECK(resumed.state == app::PlaybackState::Playing);
    CHECK(resumed.generation == current.generation);
    CHECK(resumed.positionMs == expected);
    expectIgnored(tick(current, 100));
}

TEST_CASE_METHOD(PlayerClockFixture, "queued playback start uses the audio start time rather than delivery time",
                 "[application][clock]") {
    const auto context = load();
    REQUIRE(player.handle(app::BufferingStarted{context}));
    const app::PlaybackStarted started{context, time.now(), 0};
    /* This sample was produced 50 ms after start. Both notifications arrive together at 100 ms. */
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
    const auto rejected  = player.handle(app::PlaybackStarted{context, time.now() + 1ms, 400});
    REQUIRE_FALSE(rejected);
    CHECK(rejected.error().error.code == domain::ErrorCode::InvalidArgument);
    CHECK(player.snapshot().revision == buffering.revision);
    CHECK(player.snapshot().positionMs == buffering.positionMs);
    CHECK(player.snapshot().state == app::PlaybackState::Buffering);
    REQUIRE(apply(app::PlaybackStarted{context, time.now(), 0}).state == app::PlaybackState::Playing);
}

TEST_CASE_METHOD(PlayerClockFixture, "clock failure leaves retained play and resume commands uncommitted",
                 "[application][clock]") {
    const auto context = load();
    start(context, 0);
    REQUIRE(apply(tick(context, 100)).positionMs == 100);
    const auto paused = apply(app::PauseCommand{});
    REQUIRE(paused.pendingPauseRequest);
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
    CHECK(unchanged.pendingPauseRequest == paused.pendingPauseRequest);
    CHECK(unchanged.pipelineRetained);

    failClockRead      = false;
    const auto delayed = tick(context, 150);
    time.advanceBy(1ms);
    const auto resumed = apply(command);
    CHECK(resumed.state == app::PlaybackState::Buffering);
    CHECK(resumed.revision == paused.revision + 1);
    const auto beforeAck = tick(context, 175);
    REQUIRE(apply(app::PlaybackPaused{context, *paused.pendingPauseRequest, {app::RetainedOutput{}}}).state ==
            app::PlaybackState::Playing);
    expectIgnored(beforeAck);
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
    REQUIRE(player.handle(app::PlaybackStarted{context, time.now(), 0}));
    expectIgnored(buffered);
    REQUIRE(apply(tick(context, 1500)).positionMs == 1500); /* Unknown duration has no inferred upper bound. */
    const auto late   = tick(context, 1600);
    const auto paused = apply(app::PauseCommand{});
    REQUIRE(paused.pendingPauseRequest);
    apply(app::PlaybackPaused{context, *paused.pendingPauseRequest, {app::RetainedOutput{}}});
    expectIgnored(late);
    time.advanceBy(1ms);
    SECTION("retained pause and resume command") { apply(app::ResumeCommand{}); }
    SECTION("retained pause and play command") { apply(app::PlayCommand{}); }
    CHECK(player.snapshot().positionMs == 1500);
    CHECK(player.snapshot().generation == context.generation);
    expectIgnored(late);
    REQUIRE(apply(tick(context, 1700)).positionMs == 1700);
}

TEST_CASE_METHOD(PlayerClockFixture, "only the outstanding pause request can acknowledge or release a pipeline",
                 "[application][clock]") {
    const auto context     = load();
    const auto actualStart = start(context, 0);
    const auto first       = apply(app::PauseCommand{});
    REQUIRE(first.pendingPauseRequest);
    const app::PlaybackPaused ack{context, *first.pendingPauseRequest, {app::RetainedOutput{}}};
    const app::PlaybackPaused release{
        context, *first.pendingPauseRequest, {app::ReleasedOutput{checkpointAt(actualStart, time.now(), 0)}}};
    CHECK(apply(app::PauseCommand{}).revision == first.revision);

    SECTION("redelivery of an acknowledged pause cannot undo play") {
        const auto held = apply(ack);
        CHECK_FALSE(held.pendingPauseRequest);
        CHECK(apply(ack).revision == held.revision);
        const auto playing = apply(app::PlayCommand{});
        REQUIRE(playing.state == app::PlaybackState::Playing);
        CHECK(apply(ack).revision == playing.revision);
        const auto interrupted = apply(app::PlaybackPaused{
            context,
            std::nullopt,
            {app::ReleasedOutput{checkpointAt(actualStart, time.now(), 0)},
                       app::DeviceInterruption{1, player.snapshot().resumeEpoch}}
        });
        CHECK(interrupted.state == app::PlaybackState::Paused);
        CHECK_FALSE(interrupted.session);
    }
    SECTION("a consumed release cannot affect a new pause after actually resuming") {
        apply(ack);
        const auto resumed = apply(app::ResumeCommand{});
        REQUIRE_FALSE(resumed.pendingPauseRequest);
        const auto second = apply(app::PauseCommand{});
        REQUIRE(second.pendingPauseRequest);
        CHECK(second.pendingPauseRequest != first.pendingPauseRequest);
        const auto ignored = apply(release);
        CHECK(ignored.revision == second.revision);
        CHECK(ignored.pendingPauseRequest == second.pendingPauseRequest);
        CHECK(ignored.pipelineRetained);
        const auto released = apply(app::PlaybackPaused{
            context, *second.pendingPauseRequest, {app::ReleasedOutput{checkpointAt(actualStart, time.now(), 0)}}});
        CHECK_FALSE(released.session);
        CHECK_FALSE(released.pendingPauseRequest);
    }
    SECTION("pause-resume-pause while waiting coalesces onto the one physical pause") {
        const auto waiting = apply(app::ResumeCommand{});
        CHECK(waiting.pendingPauseRequest == first.pendingPauseRequest);
        CHECK(apply(app::ResumeCommand{}).revision == waiting.revision);
        const auto second = apply(app::PauseCommand{});
        CHECK(second.pendingPauseRequest == first.pendingPauseRequest);
        const auto released = apply(release);
        CHECK(released.state == app::PlaybackState::Paused);
        CHECK_FALSE(released.session);
    }
    SECTION("an unsolicited retained interruption changes intent but does not complete a physical pause") {
        apply(app::ResumeCommand{});
        const auto interrupted = apply(app::PlaybackPaused{
            context, std::nullopt, {app::RetainedOutput{}, app::DeviceInterruption{1, player.snapshot().resumeEpoch}}
        });
        CHECK(interrupted.intent == app::PlaybackIntent::Pause);
        CHECK(interrupted.pendingPauseRequest == first.pendingPauseRequest);
        const auto released = apply(release);
        CHECK(released.state == app::PlaybackState::Paused);
        CHECK_FALSE(released.session);
    }
}

TEST_CASE_METHOD(PlayerClockFixture, "buffering and start do not change the outstanding pause request",
                 "[application][clock]") {
    const auto context = load();
    CHECK_FALSE(apply(app::PauseCommand{}).pendingPauseRequest);
    const auto pause = apply(app::OutputControlReady{context});
    REQUIRE(pause.pendingPauseRequest);
    CHECK(apply(app::OutputControlReady{context}).revision == pause.revision);
    const app::PlaybackStarted started{context, time.now(), 75};
    apply(app::BufferingStarted{context});
    const auto ready = apply(started);
    CHECK(ready.revision > pause.revision);
    CHECK(ready.pendingPauseRequest == pause.pendingPauseRequest);
    const auto released = apply(app::PlaybackPaused{
        context, *pause.pendingPauseRequest, {app::ReleasedOutput{checkpointAt(started, time.now(), 0)}}});
    CHECK(released.positionMs == 75);
    CHECK_FALSE(released.session);
    CHECK_FALSE(released.pendingPauseRequest);
}

TEST_CASE_METHOD(PlayerClockFixture, "resume waits for the fate of the physical output", "[application][clock]") {
    const auto old         = load();
    const auto actualStart = start(old, 0);
    auto       output      = audio::makeNullAudioOutput();
    REQUIRE(output->open({}, {.sampleRate = 48000}));
    REQUIRE(output->start());
    REQUIRE(apply(tick(old, 400)).positionMs == 400);
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest);
    const auto lastQueued = tick(old, 450);
    REQUIRE(output->pause());
    output->close();
    const app::PlaybackPaused released{
        old, *pause.pendingPauseRequest, {app::ReleasedOutput{checkpointAt(actualStart, time.now(), 400)}}};
    const auto waiting = apply(app::ResumeCommand{});
    REQUIRE(waiting.state == app::PlaybackState::Buffering);
    CHECK(waiting.intent == app::PlaybackIntent::Play);
    CHECK(waiting.pendingPauseRequest == pause.pendingPauseRequest);
    expectIgnored(lastQueued);
    CHECK_FALSE(output->start()); /* Cannot resume a closed device in place. */
    const auto reopen = apply(released);
    REQUIRE(reopen.state == app::PlaybackState::Resolving);
    CHECK(reopen.intent == app::PlaybackIntent::Play);
    CHECK(reopen.positionMs == 400);
    CHECK(reopen.session != old.session);
    CHECK(reopen.generation > old.generation);
    CHECK(old.cancellation.isCancelled());
    CHECK_FALSE(reopen.pendingPauseRequest);
    CHECK(apply(released).revision == reopen.revision);
    REQUIRE(output->open({}, {.sampleRate = 48000}));
    REQUIRE(output->start());
    start(player.eventContext(), 400);
}

TEST_CASE_METHOD(PlayerClockFixture, "a terminal output result survives a racing pause after the anchor",
                 "[application][clock]") {
    const auto context     = load(90000);
    const auto actualStart = start(context, 89995);
    const auto held        = apply(app::PauseCommand{});
    REQUIRE(held.pendingPauseRequest);
    if (GENERATE(false, true)) {
        apply(app::PlaybackPaused{context, *held.pendingPauseRequest, {app::RetainedOutput{}}});
    }
    SECTION("drained") {
        const auto ended =
            apply(app::PlaybackEnded{context, app::DrainedOutput{clockAt(context, time.now(), 89995, 0)}});
        CHECK(ended.state == app::PlaybackState::Paused);
        CHECK(ended.positionMs == 89995); /* No measured end; use the last confirmed position, not the hint. */
        CHECK_FALSE(ended.durationMeasured);
        CHECK_FALSE(ended.session);
        CHECK(ended.atConfirmedEnd);
        CHECK(apply(app::ResumeCommand{}).state == app::PlaybackState::Stopped);
    }
    SECTION("failed") {
        const auto failed = apply(app::PlaybackFailed{
            context,
            {.error          = {.code        = domain::ErrorCode::DecodeFailed,
                                .messageKey  = "test.decode_failed",
                                .source      = held.source,
                                .safeDetails = {}},
              .sourceSeekable = false,
              .checkpoint     = checkpointAt(actualStart, time.now(), 0)}
        });
        CHECK(failed.state == app::PlaybackState::Failed);
        CHECK(failed.intent == app::PlaybackIntent::Pause);
        REQUIRE(failed.error);
        CHECK(failed.error->code == domain::ErrorCode::DecodeFailed);
        CHECK(failed.positionMs == 89995);
        CHECK(apply(app::PlayCommand{}).state == app::PlaybackState::Resolving);
        CHECK_FALSE(apply(app::BufferingStarted{player.eventContext()}).canSeek);
    }
    CHECK(context.cancellation.isCancelled());
    CHECK_FALSE(player.snapshot().pipelineRetained);
    const auto revision = player.snapshot().revision;
    CHECK(apply(app::PlaybackPaused{context, *held.pendingPauseRequest, {app::RetainedOutput{}}}).revision == revision);
}

TEST_CASE_METHOD(PlayerClockFixture, "a measured output drain wins over pending control acknowledgements",
                 "[application][clock]") {
    const auto context = load(std::nullopt);
    start(context, 89995);
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest);
    const bool resume = GENERATE(false, true);
    if (resume) {
        REQUIRE(apply(app::PlayCommand{}).state == app::PlaybackState::Buffering);
    }
    const auto end = apply(app::PlaybackEnded{
        context, app::DrainedOutput{clockAt(context, time.now(), 89995, 0), 90000}
    });
    CHECK(end.state == (resume ? app::PlaybackState::Stopped : app::PlaybackState::Paused));
    CHECK(end.positionMs == (resume ? 0U : 90000U));
    CHECK(end.durationMs == 90000);
    CHECK_FALSE(end.session);
    CHECK(apply(app::PlaybackPaused{context, *pause.pendingPauseRequest, {app::ReleasedOutput{}}}).revision ==
          end.revision);
}

TEST_CASE_METHOD(PlayerClockFixture, "release and failure settle the same output regardless of delivery order",
                 "[application][clock]") {
    const auto context     = load(90000);
    const auto actualStart = start(context, 30000);
    const auto pause       = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest);
    if (GENERATE(false, true)) {
        apply(app::ResumeCommand{});
    }
    const auto                before = player.snapshot();
    const app::PlaybackFailed fatal{
        context,
        {.error          = {.code        = domain::ErrorCode::DecodeFailed,
                            .messageKey  = "test.decode_failed",
                            .source      = before.source,
                            .operation   = context.operation,
                            .safeDetails = {}},
          .sourceSeekable = false,
          .checkpoint     = checkpointAt(actualStart, time.now(), 0)}
    };
    const app::PlaybackPaused receipt{context, *pause.pendingPauseRequest, {fatal.failure}};
    CHECK(apply(app::PlaybackPaused{context, app::PauseRequestId{0}, {fatal.failure}}).revision == before.revision);
    CHECK(player.snapshot().pendingPauseRequest == pause.pendingPauseRequest);
    if (GENERATE(false, true)) {
        apply(receipt);
        apply(fatal);
    } else {
        apply(fatal);
        apply(receipt);
    }
    const auto settled = player.snapshot();
    REQUIRE(settled.state == app::PlaybackState::Failed);
    CHECK(settled.revision == before.revision + 1);
    CHECK(settled.intent == before.intent);
    CHECK(settled.positionMs == 30000);
    REQUIRE(settled.error);
    CHECK(settled.error->messageKey == "test.decode_failed");
    CHECK(settled.error->operation == context.operation);
    CHECK_FALSE(settled.pendingPauseRequest);
    CHECK(context.cancellation.isCancelled());
    apply(app::PlayCommand{});
    const auto retry = apply(app::BufferingStarted{player.eventContext()});
    CHECK_FALSE(retry.canSeek);
    CHECK(apply(receipt).revision == retry.revision);
    CHECK(apply(fatal).revision == retry.revision);
}

TEST_CASE_METHOD(PlayerClockFixture, "a drain delivered before the start waits for its anchor",
                 "[application][clock]") {
    const auto ctx = load(std::nullopt);
    apply(app::BufferingStarted{ctx});
    apply(app::OutputControlReady{ctx});
    const app::PlaybackStarted started{ctx, time.now(), 0};
    time.advanceBy(100ms);
    app::DrainedOutput output{clockAt(ctx, time.now(), 0, 100), 100};
    if (GENERATE(false, true)) {
        output.start = started.reference();
    }
    const app::PlaybackEnded eof{ctx, output};
    const auto               pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest);
    const app::PlaybackPaused receipt{ctx, *pause.pendingPauseRequest, {eof.drain}};
    if (GENERATE(false, true)) {
        apply(receipt);
        apply(eof);
    } else {
        apply(eof);
        apply(receipt);
    }
    CHECK(player.snapshot().revision == pause.revision);
    CHECK(player.snapshot().pendingPauseRequest == pause.pendingPauseRequest);
    CHECK_FALSE(player.snapshot().atConfirmedEnd);
    const bool resume  = GENERATE(false, true); /* Use the intent at settlement, not when the drain was queued. */
    const auto before  = resume ? apply(app::ResumeCommand{}) : pause;
    const auto settled = apply(started);
    CHECK(settled.revision == before.revision + 1);
    CHECK(settled.state == (resume ? app::PlaybackState::Stopped : app::PlaybackState::Paused));
    CHECK(settled.atConfirmedEnd == !resume);
    CHECK(settled.durationMs == 100);
    CHECK_FALSE(settled.pendingPauseRequest);
    CHECK_FALSE(settled.session);
    CHECK(apply(receipt).revision == settled.revision);
}

TEST_CASE_METHOD(PlayerClockFixture, "a deferred output drain cannot end a replacement pipeline",
                 "[application][clock]") {
    const auto               old      = load(std::nullopt);
    const auto               buffered = apply(app::BufferingStarted{old});
    const app::PlaybackEnded eof{
        old, app::DrainedOutput{clockAt(old, time.now(), 0, 100), 100}
    };
    REQUIRE(apply(eof).revision == buffered.revision);
    SECTION("stop and replay") {
        apply(app::StopCommand{});
        apply(app::PlayCommand{});
    }
    SECTION("load a different item") { load(std::nullopt); }
    SECTION("failure and retry") {
        apply(app::PlaybackFailed{old,
                                  {.error = {.code        = domain::ErrorCode::DecodeFailed,
                                             .messageKey  = "test.decode_failed",
                                             .safeDetails = {}}}});
        apply(app::PlayCommand{});
    }
    SECTION("a seek supersedes this output under the same session") {
        const auto seek = apply(app::SeekCommand{50});
        const auto next = player.eventContext();
        apply(app::BufferingStarted{next});
        REQUIRE(apply(seekStart(next, seek, 50)).state == app::PlaybackState::Playing);
        CHECK(apply(eof).state == app::PlaybackState::Playing);
        return;
    }
    const auto next = player.eventContext();
    REQUIRE(next.generation != old.generation);
    start(next, 0);
    const auto playing = player.snapshot();
    CHECK_FALSE(playing.durationMeasured);
    CHECK(apply(eof).revision == playing.revision);
}

TEST_CASE_METHOD(PlayerClockFixture, "an interruption first delivered after a newer resume does not pause output",
                 "[application][clock]") {
    const auto ctx         = load();
    const auto actualStart = start(ctx, 0);
    const auto pause       = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest);
    const auto held = apply(app::PlaybackPaused{ctx, *pause.pendingPauseRequest, {app::RetainedOutput{}}});
    const app::PlaybackPaused interrupt{
        ctx, std::nullopt, {app::RetainedOutput{}, app::DeviceInterruption{1, held.resumeEpoch}}
    };
    const bool delayed = GENERATE(false, true);
    if (!delayed) {
        CHECK(apply(interrupt).revision == held.revision);
    }
    const auto resumed = apply(app::ResumeCommand{});
    REQUIRE(resumed.state == app::PlaybackState::Playing);
    CHECK(resumed.resumeEpoch != held.resumeEpoch); /* All of these controls may share the same monotonic tick. */
    CHECK(apply(interrupt).revision == resumed.revision);
    CHECK(player.snapshot().state == app::PlaybackState::Playing);
    SECTION("only an issued resume epoch can consume an interruption sequence") {
        const app::DeviceInterruption unissued{2, app::ResumeEpoch{resumed.resumeEpoch.value() + 1}};
        REQUIRE_FALSE(player.handle(app::PlaybackPaused{
            ctx, std::nullopt, {app::ReleasedOutput{checkpointAt(actualStart, time.now(), 0)}, unissued}
        }));
        CHECK(player.snapshot().revision == resumed.revision);
        const app::DeviceInterruption current{2, resumed.resumeEpoch};
        const auto                    fresh = apply(app::PlaybackPaused{
            ctx, std::nullopt, {app::RetainedOutput{}, current}
        });
        CHECK(fresh.state == app::PlaybackState::Paused);
        CHECK(fresh.intent == app::PlaybackIntent::Pause);
    }
    SECTION("a superseded release still invalidates the old device, without undoing resume") {
        const app::DeviceInterruption previous{2, held.resumeEpoch};
        const auto                    retry = apply(app::PlaybackPaused{
            ctx, std::nullopt, {app::ReleasedOutput{checkpointAt(actualStart, time.now(), 0)}, previous}
        });
        CHECK(retry.state == app::PlaybackState::Resolving);
        CHECK(retry.intent == app::PlaybackIntent::Play);
        CHECK(retry.generation != ctx.generation);
        CHECK(retry.resumeEpoch == app::ResumeEpoch{0});
        CHECK(ctx.cancellation.isCancelled());
        CHECK(apply(interrupt).revision == retry.revision);
    }
    SECTION("terminal evidence still settles against the newer intent") {
        const app::DeviceInterruption previous{2, held.resumeEpoch};
        const auto                    end = apply(app::PlaybackPaused{
            ctx,
            std::nullopt,
            {app::PlaybackDrain{app::DrainedOutput{clockAt(ctx, time.now(), 0, 100), 100}}, previous}
        });
        CHECK(end.state == app::PlaybackState::Stopped);
        CHECK(end.durationMeasured);
        CHECK(end.durationMs == 100);
    }
}

TEST_CASE_METHOD(PlayerClockFixture, "a positive relative seek at EOF is a no-op even without an end position",
                 "[application][clock]") {
    const auto ctx = load(std::nullopt);
    start(ctx, 0);
    apply(tick(ctx, 88000));
    apply(app::PauseCommand{});
    const auto ended = apply(app::PlaybackEnded{ctx, app::DrainedOutput{clockAt(ctx, time.now(), 0, 88000)}});
    REQUIRE(ended.atConfirmedEnd);
    REQUIRE_FALSE(ended.durationMs);
    const auto forward = apply(app::SeekByCommand{10000});
    CHECK(forward.revision == ended.revision);
    CHECK(forward.positionMs == 88000);
    CHECK(forward.atConfirmedEnd);
    SECTION("direct resume completes natural end") {
        CHECK(apply(app::ResumeCommand{}).state == app::PlaybackState::Stopped);
    }
    SECTION("stepping back explicitly selects a new position") {
        const auto back = apply(app::SeekByCommand{-10000});
        CHECK(back.positionMs == 78000);
        CHECK_FALSE(back.atConfirmedEnd);
        CHECK(apply(app::ResumeCommand{}).state == app::PlaybackState::Resolving);
        start(player.eventContext(), 78000);
    }
}

TEST_CASE_METHOD(PlayerClockFixture, "one device release racing a pause receipt obeys the observed resume",
                 "[application][clock]") {
    const auto ctx         = load();
    const auto actualStart = start(ctx, 0);
    const auto pause       = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest);
    const auto                    resume      = apply(app::ResumeCommand{});
    const bool                    afterResume = GENERATE(false, true);
    const app::DeviceInterruption loss{1, afterResume ? resume.resumeEpoch : pause.resumeEpoch};
    const app::OutputPauseResult  facts{app::ReleasedOutput{checkpointAt(actualStart, time.now(), 0)},
                                        loss}; /* One physical loss; two delivery paths. */
    const app::PlaybackPaused     notice{ctx, std::nullopt, facts};
    const app::PlaybackPaused     receipt{ctx, *pause.pendingPauseRequest, facts};
    const bool                    receiptFirst = GENERATE(false, true);
    const auto                    settled      = apply(receiptFirst ? receipt : notice);
    CHECK(apply(receiptFirst ? notice : receipt).revision == settled.revision);
    CHECK(settled.revision == resume.revision + 1);
    CHECK(settled.state == (afterResume ? app::PlaybackState::Paused : app::PlaybackState::Resolving));
    CHECK(settled.intent == (afterResume ? app::PlaybackIntent::Pause : app::PlaybackIntent::Play));
    CHECK(settled.session.has_value() == !afterResume);
    CHECK_FALSE(settled.pendingPauseRequest);
    CHECK(ctx.cancellation.isCancelled());
}

TEST_CASE_METHOD(PlayerClockFixture, "a retained interruption and its receipt settle distinct control facts",
                 "[application][clock]") {
    const auto ctx = load();
    start(ctx, 0);
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest);
    const auto                   resume  = apply(app::ResumeCommand{});
    const bool                   current = GENERATE(false, true);
    const app::OutputPauseResult facts{
        app::RetainedOutput{},
        app::DeviceInterruption{1, current ? resume.resumeEpoch : pause.resumeEpoch}
    };
    const app::PlaybackPaused notice{ctx, std::nullopt, facts};
    const app::PlaybackPaused receipt{ctx, *pause.pendingPauseRequest, facts};
    REQUIRE_FALSE(player.handle(app::PlaybackPaused{ctx, std::nullopt, {app::RetainedOutput{}}}));
    CHECK(apply(app::PlaybackPaused{ctx, app::PauseRequestId{0}, facts}).revision == resume.revision);
    if (GENERATE(false, true)) {
        CHECK(apply(notice).pendingPauseRequest == pause.pendingPauseRequest);
    }
    const auto settled = apply(receipt);
    CHECK_FALSE(settled.pendingPauseRequest);
    CHECK(settled.intent == (current ? app::PlaybackIntent::Pause : app::PlaybackIntent::Play));
    CHECK(settled.state == (current ? app::PlaybackState::Paused : app::PlaybackState::Playing));
    CHECK(apply(notice).revision == settled.revision);
    CHECK(apply(receipt).revision == settled.revision);
}

TEST_CASE_METHOD(PlayerClockFixture, "stepping back from unmeasured EOF can select zero before the first clock tick",
                 "[application][clock]") {
    const auto ctx = load(std::nullopt);
    start(ctx, 0);
    apply(app::PauseCommand{});
    const auto end = apply(app::PlaybackEnded{ctx, app::DrainedOutput{clockAt(ctx, time.now(), 0, 0)}});
    REQUIRE(end.atConfirmedEnd);
    REQUIRE(end.positionMs == 0);
    REQUIRE_FALSE(end.durationMs);
    CHECK(apply(app::SeekByCommand{0}).revision == end.revision);
    CHECK(apply(app::SeekByCommand{10000}).revision == end.revision);
    const auto back = apply(app::SeekByCommand{-10000});
    CHECK_FALSE(back.atConfirmedEnd);
    CHECK(back.revision == end.revision + 1);
    REQUIRE(apply(app::ResumeCommand{}).state == app::PlaybackState::Resolving);
    start(player.eventContext(), 0);
}

TEST_CASE_METHOD(PlayerClockFixture, "exact consumption below a held estimate still constrains the drain",
                 "[application][clock]") {
    const auto ctx = load(std::nullopt);
    start(ctx, 89995);
    audio::AudioClock clock{ctx.session, ctx.generation, 1000, 89995, time.now()};
    REQUIRE(clock.setRunning(true, time.now()));
    time.advanceBy(10ms);
    REQUIRE(clock.observe({ctx.session, ctx.generation, 11, {.precise = false}, time.now()}));
    const auto est = apply(app::PlaybackClockUpdated{ctx, clock.snapshot()});
    REQUIRE(est.positionMs == 90006);
    time.advanceBy(10ms);
    REQUIRE(clock.observe({
        ctx.session, ctx.generation, 11, {.renderedFrames = 9, .queuedFrames = 2, .precise = true},
           time.now()
    }));
    CHECK_FALSE(clock.snapshot().precise); /* The display is held at the previous estimate, not 90004. */
    CHECK(clock.snapshot().confirmedPositionMs == 90004);
    const app::PlaybackClockUpdated exact{ctx, clock.snapshot()};
    time.advanceBy(1ms);
    const bool viaReceipt = GENERATE(false, true);
    if (GENERATE(false, true)) {
        CHECK(apply(exact).revision == est.revision);
    }
    const auto paused = apply(app::PauseCommand{});
    CHECK(paused.positionMs == est.positionMs);
    const app::PlaybackEnded eof{
        ctx, app::DrainedOutput{clock.snapshot(), 90000}
    };
    const auto before = player.snapshot();
    REQUIRE(before.pendingPauseRequest);
    const auto end =
        viaReceipt ? apply(app::PlaybackPaused{ctx, *before.pendingPauseRequest, {eof.drain}}) : apply(eof);
    REQUIRE(end.atConfirmedEnd);
    CHECK(end.revision == before.revision + 1);
    CHECK_FALSE(end.durationMeasured);
    CHECK_FALSE(end.durationMs);
    CHECK(end.positionMs == est.positionMs);
    CHECK(apply(exact).revision == end.revision);
}

TEST_CASE_METHOD(PlayerClockFixture, "drain saves the confirmed floor even when the display froze behind it",
                 "[application][clock]") {
    const auto ctx = load(1500);
    start(ctx, 1000);
    audio::AudioClock clock{ctx.session, ctx.generation, 1000, 1000, time.now()};
    REQUIRE(clock.setRunning(true, time.now()));
    time.advanceBy(1100ms);
    REQUIRE(clock.observe({
        ctx.session, ctx.generation, 1100, {.renderedFrames = 1100, .precise = true},
           time.now()
    }));
    const app::PlaybackClockUpdated exact{ctx, clock.snapshot()};
    REQUIRE(exact.clock.confirmedPositionMs == 2100);
    const auto pause = apply(app::PauseCommand{});
    CHECK(apply(exact).revision == pause.revision + 1); /* Revokes the 1500 ms hint without moving the display. */
    CHECK(player.snapshot().positionMs == 1000);
    const auto measured = GENERATE(std::optional<std::uint32_t>{}, std::optional{1800U});
    const auto end      = apply(app::PlaybackEnded{
        ctx, app::DrainedOutput{clock.snapshot(), measured}
    });
    CHECK(end.positionMs == 2100);
    CHECK(end.atConfirmedEnd);
    CHECK_FALSE(end.durationMeasured);
    CHECK_FALSE(end.durationMs);
    REQUIRE(end.currentItem);
    const auto next = apply(app::SwitchSourceCommand{*end.currentItem, domain::SourceId{domain::Uuid::randomV4()},
                                                     app::SwitchStartMode::FromCurrentPosition});
    REQUIRE(next.pendingSourceSwitch);
    CHECK(next.pendingSourceSwitch->targetPositionMs == 2100);
}

TEST_CASE_METHOD(PlayerClockFixture, "exact frame fixture counts only frames since the media anchor",
                 "[application][clock]") {
    const auto ctx     = load();
    const auto initial = clockAt(ctx, time.now(), 89995, 0);
    CHECK(initial.renderedFrames == 0);
    CHECK(initial.positionMs == 89995);
    const auto next = clockAt(ctx, time.now() + 5ms, 89995, 5);
    CHECK(next.renderedFrames == 5);
    CHECK(next.confirmedPositionMs == 90000);
}

TEST_CASE_METHOD(PlayerClockFixture, "only a fresh clock of the paused output can constrain its end",
                 "[application][clock]") {
    const auto ctx = load(std::nullopt);
    start(ctx, 0);
    const auto estimate = tick(ctx, 200);
    apply(estimate);
    auto exact                      = tick(ctx, 190);
    exact.clock.confirmedPositionMs = 190;
    const auto pause                = apply(app::PauseCommand{});
    SECTION("another generation") { ++exact.clock.generation; }
    SECTION("sampled in the future") { exact.clock.sampledAt += 1ms; }
    SECTION("not newer than the accepted observation") { exact.clock.sampledAt -= 50ms; }
    SECTION("contradictory confirmed position") { exact.clock.positionMs = 180; }
    CHECK(apply(exact).revision == pause.revision);
    CHECK(player.snapshot().positionMs == estimate.clock.positionMs);
    const auto end = apply(app::PlaybackEnded{
        ctx, app::DrainedOutput{estimate.clock, 185}
    });
    CHECK(end.durationMeasured);
    CHECK(end.durationMs == 185);
}

TEST_CASE_METHOD(PlayerClockFixture,
                 "a late confirmed checkpoint drives navigation without advancing the frozen display",
                 "[application][clock]") {
    const auto        ctx         = load(1500);
    const auto        actualStart = start(ctx, 1000);
    audio::AudioClock clock{ctx.session, ctx.generation, 1000, 1000, time.now()};
    REQUIRE(clock.setRunning(true, time.now()));
    time.advanceBy(1100ms);
    REQUIRE(clock.observe({
        ctx.session, ctx.generation, 1100, {.renderedFrames = 1100, .precise = true},
           time.now()
    }));
    const app::PlaybackClockUpdated exact{ctx, clock.snapshot()};
    time.advanceBy(1ms);
    const bool sampleFirst = GENERATE(false, true);
    if (sampleFirst) {
        REQUIRE(apply(exact).positionMs == 2100);
    }
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest);
    const auto held = apply(exact);
    CHECK(held.state == app::PlaybackState::Paused);
    CHECK(held.positionMs == pause.positionMs);
    CHECK(held.positionMs == (sampleFirst ? 2100U : 1000U));
    CHECK_FALSE(held.durationMs);
    CHECK_FALSE(held.durationMeasured);
    CHECK(held.revision == pause.revision + (sampleFirst ? 0 : 1)); /* Publish a revocation, not frozen progress. */
    CHECK(apply(exact).revision == held.revision);
    SECTION("release, then resume at the audible checkpoint") {
        const auto released = apply(app::PlaybackPaused{
            ctx, *pause.pendingPauseRequest, {app::ReleasedOutput{app::OutputCheckpoint{actualStart, exact.clock}}}});
        CHECK(released.positionMs == 2100);
        CHECK(apply(app::ResumeCommand{}).positionMs == 2100);
    }
    SECTION("failure and retry") {
        const app::PlaybackFailure failure{
            .error      = {.code = domain::ErrorCode::DecodeFailed, .messageKey = "test.failed", .safeDetails = {}},
            .checkpoint = app::OutputCheckpoint{actualStart, exact.clock}
        };
        CHECK(apply(app::PlaybackFailed{ctx, failure}).positionMs == 2100);
        CHECK(apply(app::PlayCommand{}).positionMs == 2100);
    }
    SECTION("same-position switch") {
        const auto candidate = apply(app::SwitchSourceCommand{
            *held.currentItem, domain::SourceId{domain::Uuid::randomV4()}, app::SwitchStartMode::FromCurrentPosition});
        REQUIRE(candidate.pendingSourceSwitch);
        CHECK(candidate.pendingSourceSwitch->targetPositionMs == 2100);
    }
    SECTION("absolute seek is not clipped to a disproven hint") {
        CHECK(apply(app::SeekCommand{2200}).positionMs == 2200);
    }
    SECTION("relative seek uses the audible checkpoint, not an older display") {
        CHECK(apply(app::SeekByCommand{100}).positionMs == 2200);
    }
}

TEST_CASE_METHOD(PlayerClockFixture, "delivery expiry cannot strand the matching physical pause receipt",
                 "[application][clock]") {
    const auto ctx = load();
    start(ctx, 0);
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest);
    const auto resume       = apply(app::ResumeCommand{});
    auto       receiptCtx   = ctx;
    const auto producer     = ctx.cancellation.child();
    receiptCtx.cancellation = producer.observe();
    receiptCtx.deadline     = time.now() + 10ms;
    const app::PlaybackStarted committed{receiptCtx, time.now(), 0};
    const bool                 late      = GENERATE(false, true);
    const bool                 cancelled = GENERATE(false, true);
    app::OutputPauseResult     result{app::ReleasedOutput{checkpointAt(committed, time.now(), 0)}};
    auto                       expected = app::PlaybackState::Resolving;
    SECTION("release and rebuild from the user's later resume") {}
    SECTION("retained pause acknowledges once and permits the later resume") {
        result.output = app::RetainedOutput{};
        expected      = app::PlaybackState::Playing;
    }
    SECTION("drain instead of pause") {
        result.output = app::PlaybackDrain{
            app::DrainedOutput{clockAt(ctx, time.now(), 0, 0), 0}
        };
        expected = app::PlaybackState::Stopped;
    }
    SECTION("failure instead of pause") {
        result.output = app::PlaybackFailure{
            .error      = {.code = domain::ErrorCode::DecodeFailed, .messageKey = "test.failed", .safeDetails = {}},
            .checkpoint = checkpointAt(committed, time.now(), 0)
        };
        expected = app::PlaybackState::Failed;
    }
    const app::PlaybackPaused receipt{receiptCtx, *pause.pendingPauseRequest, result};
    if (cancelled) {
        producer.cancel(); /* Cancels the producer's work, not the already performed pause or later user resume. */
    }
    time.advanceBy(late ? 11ms : 9ms);
    auto invalid    = receipt;
    invalid.request = app::PauseRequestId{0};
    CHECK(apply(invalid).revision == resume.revision);
    invalid = receipt;
    ++invalid.context.generation;
    CHECK(apply(invalid).revision == resume.revision);
    invalid = receipt;
    invalid.context.operation.reset();
    CHECK(apply(invalid).revision == resume.revision);
    const auto settled = apply(receipt);
    CHECK_FALSE(settled.pendingPauseRequest);
    CHECK(settled.state == expected);
    CHECK(settled.revision == resume.revision + 1);
    CHECK(ctx.cancellation.isCancelled() == (expected != app::PlaybackState::Playing));
    if (expected == app::PlaybackState::Resolving) {
        CHECK(settled.session != ctx.session);
        CHECK(settled.generation != ctx.generation);
    }
    CHECK(apply(receipt).revision == settled.revision);
}

TEST_CASE_METHOD(PlayerClockFixture, "a verified early start can acknowledge an existing pause before buffering",
                 "[application][clock]") {
    const auto ctx = load();
    CHECK_FALSE(apply(app::PauseCommand{}).pendingPauseRequest);
    const auto early = apply(app::PlaybackStarted{ctx, time.now(), 100});
    REQUIRE(early.pendingPauseRequest);
    CHECK(early.state == app::PlaybackState::Resolving);
    CHECK(early.positionMs == 0);
    const auto held = apply(app::PlaybackPaused{ctx, *early.pendingPauseRequest, {app::RetainedOutput{}}});
    CHECK_FALSE(held.pendingPauseRequest);
    const auto ready = apply(app::BufferingStarted{ctx});
    CHECK(ready.state == app::PlaybackState::Paused);
    CHECK(ready.positionMs == 100);
    CHECK_FALSE(ready.pendingPauseRequest);
    CHECK(apply(app::ResumeCommand{}).state == app::PlaybackState::Playing);
}

TEST_CASE_METHOD(PlayerClockFixture, "staged start admission depends on its delivery not the later buffering phase",
                 "[application][clock]") {
    const auto ctx = load();
    apply(app::OutputControlReady{ctx});
    auto       producer   = ctx;
    const auto work       = ctx.cancellation.child();
    producer.cancellation = work.observe();
    const bool cancel     = GENERATE(false, true);
    if (!cancel) {
        producer.deadline = time.now() + 10ms;
    }
    time.advanceBy(9ms);
    const app::PlaybackStarted started{producer, time.now(), 100};
    const bool                 onTime = GENERATE(false, true);
    if (onTime) {
        apply(started);
    }
    time.advanceBy(2ms);
    if (cancel) {
        work.cancel();
    }
    if (!onTime) {
        apply(started);
    }
    /* Redelivery under a live budget must not upgrade a late first delivery. */
    auto duplicate     = started;
    duplicate.context  = ctx;
    const auto waiting = player.snapshot();
    CHECK(apply(duplicate).revision == waiting.revision);
    CHECK(apply(app::BufferingStarted{producer}).revision == waiting.revision);
    const bool sampled = GENERATE(false, true);
    if (sampled) {
        audio::AudioClock clock{ctx.session, ctx.generation, 1000, 100, started.startedAt};
        REQUIRE(clock.setRunning(true, started.startedAt));
        REQUIRE(clock.observe({ctx.session, ctx.generation, 2, {}, time.now()}));
        CHECK(apply(app::PlaybackClockUpdated{ctx, clock.snapshot()}).revision == waiting.revision);
    }
    const auto ready = apply(app::BufferingStarted{ctx});
    CHECK(ready.state == (onTime ? app::PlaybackState::Playing : app::PlaybackState::Buffering));
    CHECK(ready.positionMs == (onTime ? (sampled ? 102 : 100) : 0));
    CHECK(ready.intent == app::PlaybackIntent::Play);
    CHECK_FALSE(ready.pendingPauseRequest);
    CHECK(apply(app::BufferingStarted{ctx}).revision == ready.revision);
}

TEST_CASE_METHOD(PlayerClockFixture, "a late physical start must issue the user's pause in either order",
                 "[application][clock]") {
    const auto ctx            = load();
    const bool bufferingFirst = GENERATE(false, true);
    if (bufferingFirst) {
        apply(app::BufferingStarted{ctx});
    }
    auto       producer   = ctx;
    const auto work       = ctx.cancellation.child();
    producer.cancellation = work.observe();
    producer.deadline     = time.now() + 10ms;
    const app::PlaybackStarted started{producer, time.now(), 100};
    if (GENERATE(false, true)) {
        work.cancel();
    } else {
        time.advanceBy(11ms);
    }
    if (GENERATE(false, true)) {
        CHECK_FALSE(apply(app::PauseCommand{}).pendingPauseRequest);
        auto stale = started;
        ++stale.context.generation;
        CHECK_FALSE(apply(stale).pendingPauseRequest);
        apply(started);
    } else {
        const auto observed = apply(started);
        REQUIRE(observed.state != app::PlaybackState::Playing);
        apply(app::PauseCommand{});
    }
    const auto paused = player.snapshot();
    CHECK(paused.intent == app::PlaybackIntent::Pause);
    CHECK(paused.state != app::PlaybackState::Playing);
    CHECK(paused.pipelineRetained);
    REQUIRE(paused.pendingPauseRequest);
    CHECK(apply(started).revision == paused.revision);
    CHECK(apply(app::PauseCommand{}).pendingPauseRequest == paused.pendingPauseRequest);
    const auto held = apply(app::PlaybackPaused{producer, paused.pendingPauseRequest, {app::RetainedOutput{}}});
    CHECK_FALSE(held.pendingPauseRequest);
    CHECK(held.state == app::PlaybackState::Paused);
    const auto resumed = apply(app::ResumeCommand{});
    CHECK(resumed.state == (bufferingFirst ? app::PlaybackState::Playing : app::PlaybackState::Buffering));
    if (!bufferingFirst) {
        CHECK(apply(app::BufferingStarted{ctx}).state == app::PlaybackState::Playing);
    }
}

TEST_CASE_METHOD(PlayerClockFixture, "a retained resume authorizes an earlier physical start regardless of delivery",
                 "[application][clock]") {
    const auto ctx      = load();
    const bool buffered = GENERATE(false, true);
    if (buffered) {
        apply(app::BufferingStarted{ctx});
    }
    apply(app::OutputControlReady{ctx});
    auto       producer   = ctx;
    const auto work       = ctx.cancellation.child();
    producer.cancellation = work.observe();
    producer.deadline     = time.now() + 10ms;
    time.advanceBy(1ms);
    const app::PlaybackStarted start{producer, time.now(), 100};
    const auto                 request = apply(app::PauseCommand{}).pendingPauseRequest;
    REQUIRE(request);
    if (GENERATE(false, true)) {
        work.cancel();
    } else {
        time.advanceBy(10ms);
    }
    enum class Delivery { Start, Resume, Ack };
    using enum Delivery;
    using Order      = std::array<Delivery, 3>;
    const auto order = GENERATE(Order{Start, Resume, Ack}, Order{Start, Ack, Resume}, Order{Resume, Start, Ack},
                                Order{Resume, Ack, Start}, Order{Ack, Start, Resume}, Order{Ack, Resume, Start});
    for (std::size_t i = 0; i < order.size(); ++i) {
        time.advanceBy(1ms);
        switch (order[i]) {
        case Start:
            apply(start);
            break;
        case Resume:
            apply(app::ResumeCommand{});
            break;
        case Ack:
            apply(app::PlaybackPaused{producer, request, {app::RetainedOutput{}}});
            break;
        }
        CHECK((player.snapshot().state == app::PlaybackState::Playing) == (buffered && i + 1 == order.size()));
    }
    const auto ready = apply(app::BufferingStarted{ctx});
    CHECK(ready.state == app::PlaybackState::Playing);
    CHECK(ready.intent == app::PlaybackIntent::Play);
    CHECK(ready.positionMs == 100);
    CHECK(ready.generation == ctx.generation);
    CHECK_FALSE(ready.pendingPauseRequest);
    CHECK(apply(start).revision == ready.revision);
}

TEST_CASE_METHOD(PlayerClockFixture, "an earlier resume is not authorization for a later expired start",
                 "[application][clock]") {
    const auto ctx = load();
    apply(app::BufferingStarted{ctx});
    apply(app::OutputControlReady{ctx});
    const auto request = apply(app::PauseCommand{}).pendingPauseRequest;
    REQUIRE(request);
    apply(app::ResumeCommand{});
    time.advanceBy(1ms);
    auto producer     = ctx;
    producer.deadline = time.now() + 1ms;
    const app::PlaybackStarted start{producer, time.now(), 100};
    time.advanceBy(2ms);
    const app::PlaybackPaused receipt{ctx, request, {app::RetainedOutput{}}};
    if (GENERATE(false, true)) {
        apply(receipt);
        apply(start);
    } else {
        apply(start);
        apply(receipt);
    }
    CHECK(player.snapshot().state == app::PlaybackState::Buffering);
    CHECK(player.snapshot().positionMs == 0);
}

TEST_CASE_METHOD(PlayerClockFixture, "a same-tick start carries the resume epoch actually seen by the audio owner",
                 "[application][clock]") {
    const auto ctx = load();
    apply(app::BufferingStarted{ctx});
    apply(app::OutputControlReady{ctx});
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest);
    apply(app::PlaybackPaused{ctx, pause.pendingPauseRequest, {app::RetainedOutput{}}});
    const auto resume                       = apply(app::ResumeCommand{});
    auto       producer                     = ctx;
    producer.deadline                       = time.now() + 1ms;
    const bool                 beforeResume = GENERATE(false, true);
    const app::PlaybackStarted start{producer,     time.now(), 100,
                                     std::nullopt, {},         beforeResume ? pause.resumeEpoch : resume.resumeEpoch};
    time.advanceBy(2ms);
    auto invalid           = start;
    invalid.observedResume = app::ResumeEpoch{resume.resumeEpoch.value() + 1};
    CHECK_FALSE(player.handle(invalid));
    CHECK_FALSE(player.handle(app::PlaybackEnded{
        ctx, app::DrainedOutput{clockAt(ctx, time.now(), 100, 0), std::nullopt, invalid.reference()}
    }));
    CHECK(player.snapshot().revision == resume.revision);
    const auto result = apply(start);
    CHECK(result.state == (beforeResume ? app::PlaybackState::Playing : app::PlaybackState::Buffering));
    CHECK(result.positionMs == (beforeResume ? 100 : 0));
}

TEST_CASE_METHOD(PlayerClockFixture, "output closed before its first device sample can settle from its start anchor",
                 "[application][clock]") {
    const auto        ctx = load();
    audio::AudioClock clock{ctx.session, ctx.generation, 1000, 100, time.now()};
    const auto        preroll = clock.snapshot();
    time.advanceBy(1ms);
    const auto started = start(ctx, 100);
    REQUIRE(clock.setRunning(true, started.startedAt));
    time.advanceBy(1ms);
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest);
    REQUIRE(clock.setRunning(false, time.now()));
    REQUIRE_FALSE(player.handle(app::PlaybackPaused{
        ctx, pause.pendingPauseRequest, {app::ReleasedOutput{app::OutputCheckpoint{started, preroll}}}}));
    CHECK(player.snapshot().revision == pause.revision);
    const app::OutputCheckpoint checkpoint{started, clock.snapshot()};
    SECTION("released") {
        apply(app::PlaybackPaused{ctx, pause.pendingPauseRequest, {app::ReleasedOutput{checkpoint}}});
        CHECK(player.snapshot().state == app::PlaybackState::Paused);
        CHECK_FALSE(player.snapshot().atConfirmedEnd);
    }
    SECTION("failed") {
        apply(app::PlaybackFailed{
            ctx,
            {.error      = {.code        = domain::ErrorCode::AudioDeviceUnavailable,
                            .messageKey  = "test.device_lost",
                            .safeDetails = {}},
              .checkpoint = checkpoint}
        });
        CHECK(player.snapshot().state == app::PlaybackState::Failed);
        REQUIRE(player.snapshot().error);
        CHECK(player.snapshot().error->code == domain::ErrorCode::AudioDeviceUnavailable);
    }
    SECTION("drained") {
        apply(app::PlaybackEnded{ctx, app::DrainedOutput{clock.snapshot()}});
        CHECK(player.snapshot().atConfirmedEnd);
        CHECK_FALSE(player.snapshot().durationMeasured);
    }
    CHECK(player.snapshot().positionMs == 100);
    CHECK_FALSE(player.snapshot().pendingPauseRequest);
    CHECK_FALSE(player.snapshot().pipelineRetained);
}

TEST_CASE_METHOD(PlayerClockFixture, "release carries the audible checkpoint even if the periodic tick never arrived",
                 "[application][clock]") {
    const auto ctx = load(GENERATE(1500U, 2150U));
    apply(app::BufferingStarted{ctx});
    apply(app::OutputControlReady{ctx});
    const app::PlaybackStarted started{ctx, time.now(), 1000};
    audio::AudioClock          clock{ctx.session, ctx.generation, 1000, 1000, time.now()};
    REQUIRE(clock.setRunning(true, time.now()));
    time.advanceBy(1100ms);
    REQUIRE(clock.observe({ctx.session, ctx.generation, 1200, {}, time.now()}));
    time.advanceBy(1ms);
    REQUIRE(clock.observe({
        ctx.session,
        ctx.generation,
        1200,
        {.renderedFrames = 1100, .queuedFrames = 100, .precise = true},
        time.now()
    }));
    REQUIRE(clock.setRunning(false, time.now()));
    REQUIRE(clock.snapshot().positionMs == 2200);
    REQUIRE(clock.snapshot().confirmedPositionMs == 2100);
    const app::PlaybackClockUpdated tick{ctx, clock.snapshot()};
    enum class Control { UserPause, UserResume, DeviceLoss };
    const auto                         control = GENERATE(Control::UserPause, Control::UserResume, Control::DeviceLoss);
    std::optional<app::PauseRequestId> request;
    if (control != Control::DeviceLoss) {
        request = apply(app::PauseCommand{}).pendingPauseRequest;
        REQUIRE(request);
    }
    const bool resume = control == Control::UserResume;
    if (resume) {
        apply(app::ResumeCommand{});
    }
    const app::OutputCheckpoint checkpoint{started, clock.snapshot()};
    const bool                  failed = GENERATE(false, true);
    app::OutputPauseResult      result{app::ReleasedOutput{checkpoint}};
    if (control == Control::DeviceLoss) {
        result.interruption = app::DeviceInterruption{1, player.snapshot().resumeEpoch};
    }
    if (failed) {
        result.output = app::PlaybackFailure{
            .error      = {.code = domain::ErrorCode::DecodeFailed, .messageKey = "test.failed", .safeDetails = {}},
            .checkpoint = checkpoint
        };
    }
    const app::PlaybackPaused receipt{ctx, request, result};

    enum class Delivery { Start, Clock, Release };
    using enum Delivery;
    using Order = std::array<Delivery, 3>;
    const auto order =
        GENERATE(Order{Start, Clock, Release}, Order{Start, Release, Clock}, Order{Clock, Start, Release},
                 Order{Clock, Release, Start}, Order{Release, Start, Clock}, Order{Release, Clock, Start});
    for (const auto delivery : order) {
        switch (delivery) {
        case Start:
            apply(started);
            break;
        case Clock:
            apply(tick);
            break;
        case Release:
            apply(receipt);
            break;
        }
    }
    const auto saved = player.snapshot();
    CHECK(saved.positionMs == 2100);
    CHECK_FALSE(saved.durationMs);
    CHECK_FALSE(saved.durationMeasured);
    CHECK_FALSE(saved.atConfirmedEnd);
    CHECK_FALSE(saved.pendingPauseRequest);
    CHECK(saved.state == (failed   ? app::PlaybackState::Failed
                          : resume ? app::PlaybackState::Resolving
                                   : app::PlaybackState::Paused));
    CHECK(apply(receipt).revision == saved.revision);
    if (failed) {
        CHECK(apply(app::PlayCommand{}).positionMs == 2100);
    } else if (!resume) {
        CHECK(apply(app::ResumeCommand{}).positionMs == 2100);
    }
    CHECK(apply(tick).positionMs == 2100);
    REQUIRE(apply(app::BufferingStarted{player.eventContext()}).canSeek);
    CHECK(apply(app::SeekCommand{3000}).positionMs == 3000);
}

TEST_CASE_METHOD(PlayerClockFixture, "reopening uses the last consumption sample rather than the peak display",
                 "[application][clock]") {
    const auto        ctx     = load();
    const auto        started = start(ctx, 0);
    audio::AudioClock clock{ctx.session, ctx.generation, 1000, 0, started.startedAt};
    REQUIRE(clock.setRunning(true, started.startedAt));
    time.advanceBy(1s);
    REQUIRE(clock.observe({ctx.session, ctx.generation, 1000, {}, time.now()}));
    REQUIRE(apply(app::PlaybackClockUpdated{ctx, clock.snapshot()}).positionMs == 1000);
    time.advanceBy(1ms);
    REQUIRE(clock.observe({
        ctx.session, ctx.generation, 1000, {.renderedFrames = 100, .queuedFrames = 900, .precise = true},
           time.now()
    }));
    const auto queued = GENERATE(900U, 800U);
    time.advanceBy(1ms);
    REQUIRE(clock.observe({ctx.session, ctx.generation, 1000, {.queuedFrames = queued}, time.now()}));
    REQUIRE(clock.setRunning(false, time.now()));
    const auto final = clock.snapshot();
    REQUIRE_FALSE(final.exactFrameCount);
    CHECK(final.confirmedPositionMs == 100);
    const app::PlaybackClockUpdated tick{ctx, final};
    if (GENERATE(false, true)) {
        CHECK(apply(tick).positionMs == 1000);
    }
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest);
    const app::OutputCheckpoint checkpoint{started, final};
    const bool                  failed = GENERATE(false, true);
    if (failed) {
        apply(app::PlaybackFailed{
            ctx,
            {.error      = {.code = domain::ErrorCode::DecodeFailed, .messageKey = "test.failed", .safeDetails = {}},
              .checkpoint = checkpoint}
        });
    } else {
        apply(app::PlaybackPaused{ctx, pause.pendingPauseRequest, {app::ReleasedOutput{checkpoint}}});
    }
    const auto saved = player.snapshot();
    CHECK(saved.state == (failed ? app::PlaybackState::Failed : app::PlaybackState::Paused));
    CHECK(saved.positionMs == 1000 - queued);
    CHECK(apply(tick).revision == saved.revision);
    const auto retry = failed ? apply(app::PlayCommand{}) : apply(app::ResumeCommand{});
    CHECK(retry.positionMs == 1000 - queued);
}

TEST_CASE_METHOD(PlayerClockFixture, "a bad teardown checkpoint cannot consume a pause or overwrite the source",
                 "[application][clock]") {
    const auto ctx     = load(1500);
    const auto started = start(ctx, 1000);
    time.advanceBy(100ms);
    REQUIRE(apply(app::PlaybackClockUpdated{ctx, clockAt(ctx, time.now(), 1000, 100)}).positionMs == 1100);
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest);
    time.advanceBy(1s);
    const auto    good = checkpointAt(started, time.now(), 1100);
    std::optional bad{good};
    SECTION("started output requires a clock") { bad.reset(); }
    SECTION("another session's clock") {
        bad->finalClock.session = domain::PlaybackSessionId{domain::Uuid::randomV4()};
    }
    SECTION("another generation's clock") { ++bad->finalClock.generation; }
    SECTION("wrong start operation") { bad->start.context.operation.reset(); }
    SECTION("wrong start position") { ++bad->start.startPositionMs; }
    SECTION("future sample") { bad->finalClock.sampledAt += 1ms; }
    SECTION("sample predates the latest accepted observation") { bad->finalClock.sampledAt = started.startedAt; }
    SECTION("confirmed frames regressed") { bad->finalClock.confirmedPositionMs = 1099; }
    SECTION("estimate below confirmation") { bad->finalClock.positionMs = 2099; }
    SECTION("the last estimate cannot fall below confirmed consumption") {
        bad->finalClock.precise         = false;
        bad->finalClock.exactFrameCount = false;
        --bad->finalClock.sampledPositionMs;
    }
    SECTION("the last estimate cannot exceed the monotonic display") {
        bad->finalClock.precise         = false;
        bad->finalClock.exactFrameCount = false;
        ++bad->finalClock.sampledPositionMs;
    }
    SECTION("an exact count fixes the sampled position even when the display is held") {
        bad->finalClock.precise     = false;
        bad->finalClock.positionMs += 2;
        ++bad->finalClock.sampledPositionMs;
    }
    SECTION("the display claims precision without an exact frame count") { bad->finalClock.exactFrameCount = false; }
    SECTION("the held estimate cannot be marked precise") { ++bad->finalClock.positionMs; }
    REQUIRE_FALSE(player.handle(app::PlaybackPaused{ctx, pause.pendingPauseRequest, {app::ReleasedOutput{bad}}}));
    REQUIRE_FALSE(player.handle(app::PlaybackFailed{
        ctx,
        {.error      = {.code = domain::ErrorCode::DecodeFailed, .messageKey = "test.failed", .safeDetails = {}},
          .checkpoint = bad}
    }));
    CHECK(player.snapshot().revision == pause.revision);
    CHECK(player.snapshot().durationMs == 1500);
    CHECK(player.snapshot().pendingPauseRequest == pause.pendingPauseRequest);
    const auto released = apply(app::PlaybackPaused{ctx, pause.pendingPauseRequest, {app::ReleasedOutput{good}}});
    CHECK(released.positionMs == 2100);
    CHECK_FALSE(released.durationMs);
    CHECK_FALSE(released.session);
}

TEST_CASE_METHOD(PlayerClockFixture, "an invalid final clock cannot release or measure another output",
                 "[application][clock]") {
    const auto ctx = load(std::nullopt);
    start(ctx, 1000);
    time.advanceBy(50ms);
    const auto sample = clockAt(ctx, time.now(), 1000, 100);
    REQUIRE(apply(app::PlaybackClockUpdated{ctx, sample}).positionMs == 1100);
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest);
    auto invalid = sample;
    SECTION("a different clock generation") { ++invalid.generation; }
    SECTION("another session") { invalid.session = domain::PlaybackSessionId{domain::Uuid::randomV4()}; }
    SECTION("a future observation") { invalid.sampledAt += 1ms; }
    SECTION("older than the last accepted observation") { invalid.sampledAt -= 1ms; }
    SECTION("confirmed frames cannot regress") { --invalid.confirmedPositionMs; }
    SECTION("the estimate cannot be below the confirmed floor") { --invalid.positionMs; }
    SECTION("there is no negotiated sample rate") { invalid.sampleRate = 0; }
    const app::PlaybackEnded bad{
        ctx, app::DrainedOutput{invalid, 1200}
    };
    REQUIRE_FALSE(player.handle(bad));
    REQUIRE_FALSE(player.handle(app::PlaybackPaused{ctx, *pause.pendingPauseRequest, {bad.drain}}));
    CHECK(player.snapshot().revision == pause.revision);
    CHECK(player.snapshot().pendingPauseRequest == pause.pendingPauseRequest);
    const auto end = apply(app::PlaybackEnded{
        ctx, app::DrainedOutput{sample, 1200}
    });
    CHECK(end.atConfirmedEnd);
    CHECK(end.durationMs == 1200);
}

TEST_CASE_METHOD(PlayerClockFixture, "a pending drain validates its final clock against the actual start",
                 "[application][clock]") {
    const auto ctx = load(std::nullopt);
    apply(app::BufferingStarted{ctx});
    time.advanceBy(1ms);
    const app::PlaybackStarted start{ctx, time.now(), 1000};
    apply(app::PauseCommand{});
    time.advanceBy(10ms);
    auto clock   = clockAt(ctx, time.now(), 1000, 10);
    bool matches = true;
    SECTION("the retained final floor is used even before periodic samples arrive") {}
    SECTION("the output clock predates the eventual start") {
        clock.sampledAt = start.startedAt - 1ms;
        matches         = false;
    }
    SECTION("the final clock is behind the start's actual media position") {
        clock   = clockAt(ctx, time.now(), 900, 0);
        matches = false;
    }
    const auto               before = player.snapshot();
    const app::PlaybackEnded drain{
        ctx, app::DrainedOutput{clock, 1005}
    };
    REQUIRE(apply(drain).revision == before.revision); /* Cannot finish without the actual start. */
    const auto anchored = apply(start);
    CHECK(anchored.revision == before.revision + 1);
    CHECK_FALSE(anchored.durationMeasured);
    CHECK(anchored.atConfirmedEnd == matches);
    CHECK(anchored.positionMs == (matches ? 1010U : 1000U));
    if (!matches) {
        REQUIRE_FALSE(player.handle(drain));
        CHECK(apply(app::PlaybackEnded{
                        ctx, app::DrainedOutput{clockAt(ctx, time.now(), 1000, 10), 1015}
        })
                  .positionMs == 1015);
    }
}

TEST_CASE_METHOD(PlayerClockFixture, "a measured drain corrects the clock's final estimate", "[application][clock]") {
    const auto context = load(std::nullopt);
    start(context, 0);
    auto earlier  = tick(context, 89995);
    earlier.clock = clockAt(context, earlier.clock.sampledAt, 0, 89995);
    apply(earlier);
    auto estimate                      = tick(context, 90002);
    estimate.clock.confirmedPositionMs = earlier.clock.confirmedPositionMs;
    REQUIRE_FALSE(estimate.clock.precise);
    REQUIRE(apply(estimate).positionMs == 90002);
    SECTION("terminal evidence wins over an estimate") {
        const auto pause = apply(app::PauseCommand{});
        REQUIRE(pause.pendingPauseRequest);
        const app::PlaybackEnded eof{
            context, app::DrainedOutput{estimate.clock, 90000}
        };
        const auto end = GENERATE(false, true)
                             ? apply(eof)
                             : apply(app::PlaybackPaused{context, *pause.pendingPauseRequest, {eof.drain}});
        CHECK(end.atConfirmedEnd);
        REQUIRE(end.durationMeasured);
        CHECK(end.durationMs == 90000);
        CHECK(end.positionMs == 90000);
        CHECK(apply(app::SeekCommand{90000}).revision == end.revision);
        CHECK(apply(app::ResumeCommand{}).state == app::PlaybackState::Stopped);
    }
    SECTION("a precise sample can corroborate the estimate without a snapshot change") {
        const auto revision  = player.snapshot().revision;
        auto       confirmed = tick(context, 90002);
        confirmed.clock      = clockAt(context, confirmed.clock.sampledAt, 0, 90002);
        REQUIRE(apply(confirmed).revision == revision);
        apply(app::PauseCommand{});
        const auto end = apply(app::PlaybackEnded{
            context, app::DrainedOutput{confirmed.clock, 90000}
        });
        CHECK(end.atConfirmedEnd);
        CHECK_FALSE(end.durationMeasured); /* The terminal position contradicts an actual frame, not an estimate. */
        CHECK(end.positionMs == 90002);
    }
}

TEST_CASE_METHOD(PlayerClockFixture, "unbound drain does not publish a contradicted catalog hint",
                 "[application][clock]") {
    const auto hint = GENERATE(std::optional<std::uint32_t>{}, std::optional<std::uint32_t>{90000},
                               std::optional<std::uint32_t>{90500}, std::optional<std::uint32_t>{91000});
    apply(app::LoadCommand{
        {domain::QueueItemId{domain::Uuid::randomV4()}, domain::TrackId{domain::Uuid::randomV4()}, hint},
        true
    });
    const auto context = player.eventContext();
    start(context, 89990);
    apply(app::PauseCommand{});
    const auto end = apply(app::PlaybackEnded{
        context, app::DrainedOutput{clockAt(context, time.now(), 89990, 0), 90500}
    });
    REQUIRE(end.atConfirmedEnd);
    CHECK_FALSE(end.source);
    CHECK(end.positionMs == 90500);
    CHECK(end.durationMs == (hint == 90500 ? hint : std::nullopt));
    CHECK_FALSE(end.durationMeasured);
    CHECK(apply(app::ResumeCommand{}).state == app::PlaybackState::Stopped);
}

TEST_CASE_METHOD(PlayerClockFixture, "release and EOF settle the same output regardless of delivery order",
                 "[application][clock]") {
    const auto context = load(std::nullopt, false);
    start(context, 0);
    const auto last = tick(context, 89995);
    apply(last);
    const bool               measured = GENERATE(false, true);
    const app::PlaybackEnded eof{
        context, app::DrainedOutput{last.clock, measured ? std::optional{90000U} : std::nullopt}
    };
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest);
    const bool resume = GENERATE(false, true);
    if (resume) {
        REQUIRE(apply(app::ResumeCommand{}).state == app::PlaybackState::Buffering);
    }
    const auto                before = player.snapshot();
    const app::PlaybackPaused release{context, *pause.pendingPauseRequest, {eof.drain}};
    if (GENERATE(false, true)) {
        apply(release);
        apply(eof);
    } else {
        apply(eof);
        apply(release);
    }
    const auto settled = player.snapshot();
    CHECK(settled.revision == before.revision + 1);
    CHECK_FALSE(settled.session);
    CHECK_FALSE(settled.pendingPauseRequest);
    CHECK(settled.durationMeasured == measured);
    CHECK(settled.durationMs == (measured ? std::optional{90000U} : std::nullopt));
    REQUIRE(settled.state == (resume ? app::PlaybackState::Stopped : app::PlaybackState::Paused));
    CHECK(settled.atConfirmedEnd == !resume);
    if (!resume) {
        CHECK(settled.positionMs == (measured ? 90000U : 89995U));
        CHECK(apply(app::ResumeCommand{}).state == app::PlaybackState::Stopped);
    }
    /* A delayed duplicate after explicit replay must never end the new output. */
    apply(app::PlayCommand{});
    const auto replay = player.eventContext();
    start(replay, 0);
    const auto revision = player.snapshot().revision;
    CHECK(apply(eof).revision == revision);
    CHECK(apply(release).revision == revision);
    CHECK(player.snapshot().state == app::PlaybackState::Playing);
}

TEST_CASE_METHOD(PlayerClockFixture, "a drained estimate selects the same back step without a final periodic tick",
                 "[application][clock]") {
    const auto ctx = load(10000);
    start(ctx, 0);
    audio::AudioClock clock{ctx.session, ctx.generation, 1000, 0, time.now()};
    REQUIRE(clock.setRunning(true, time.now()));
    time.advanceBy(9900ms);
    REQUIRE(clock.observe({ctx.session, ctx.generation, 9900, {}, time.now()}));
    REQUIRE(apply(app::PlaybackClockUpdated{ctx, clock.snapshot()}).positionMs == 9900);
    time.advanceBy(200ms);
    REQUIRE(clock.observe({ctx.session, ctx.generation, 10100, {}, time.now()}));
    const app::PlaybackClockUpdated tick{ctx, clock.snapshot()};
    const bool                      tickFirst = GENERATE(false, true);
    if (tickFirst) {
        apply(tick);
    }
    const auto request = apply(app::PauseCommand{}).pendingPauseRequest;
    REQUIRE(request);
    REQUIRE(clock.setRunning(false, time.now()));
    auto regressed       = clock.snapshot();
    regressed.positionMs = 9800; /* Still above the confirmed floor, but below an accepted display observation. */
    CHECK_FALSE(player.handle(app::PlaybackEnded{ctx, app::DrainedOutput{regressed}}));
    CHECK(player.snapshot().pendingPauseRequest == request);
    const auto               measured = GENERATE(std::optional<std::uint32_t>{}, std::optional{10000U});
    const app::PlaybackEnded eof{
        ctx, app::DrainedOutput{clock.snapshot(), measured}
    };
    const auto ended = GENERATE(false, true) ? apply(eof) : apply(app::PlaybackPaused{ctx, request, {eof.drain}});
    CHECK(ended.atConfirmedEnd);
    CHECK(ended.durationMs == measured);
    CHECK(ended.durationMeasured == measured.has_value());
    CHECK(ended.positionMs == measured.value_or(10100));
    CHECK(apply(tick).revision == ended.revision);
    CHECK(apply(app::SeekByCommand{-10000}).positionMs == (measured ? 0 : 100));
}

TEST_CASE_METHOD(PlayerClockFixture, "explicitly seeking to the last sample of an unmeasured EOF reopens the source",
                 "[application][clock]") {
    const auto hint    = GENERATE(std::optional<std::uint32_t>{}, std::optional<std::uint32_t>{88000});
    const auto context = load(hint);
    start(context, 0);
    const auto last = tick(context, 88000);
    apply(last);
    apply(app::PauseCommand{});
    const auto ended = apply(app::PlaybackEnded{context, app::DrainedOutput{last.clock}});
    REQUIRE(ended.atConfirmedEnd);
    REQUIRE(ended.positionMs == 88000);
    CHECK_FALSE(ended.durationMeasured);
    CHECK(ended.durationMs == hint);
    const auto seek = apply(app::SeekCommand{88000});
    CHECK_FALSE(seek.atConfirmedEnd);
    CHECK(seek.revision == ended.revision + 1);
    REQUIRE(apply(app::ResumeCommand{}).state == app::PlaybackState::Resolving);
    const auto next = player.eventContext();
    start(next, 88000);
    CHECK(apply(tick(next, 88500)).positionMs == 88500);
}

TEST_CASE_METHOD(PlayerClockFixture, "only a live pause receipt can settle a drain, and never a newer navigation",
                 "[application][clock]") {
    const auto old         = load(std::nullopt);
    const auto actualStart = start(old, 0);
    apply(tick(old, 100));
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest);
    const app::PlaybackEnded end{
        old, app::DrainedOutput{clockAt(old, time.now(), 0, 100), 200}
    };
    auto receipt = app::PlaybackPaused{old, app::PauseRequestId{0}, {end.drain}};
    CHECK(apply(receipt).revision == pause.revision);
    CHECK(player.snapshot().pendingPauseRequest == pause.pendingPauseRequest);
    receipt.request = *pause.pendingPauseRequest;
    /* A nonterminal release was already completed, then the user explicitly chose a different position. */
    apply(app::PlaybackPaused{
        old, *pause.pendingPauseRequest, {app::ReleasedOutput{checkpointAt(actualStart, time.now(), 100)}}});
    const auto saved = apply(app::SeekCommand{50});
    CHECK(apply(receipt).revision == saved.revision);
    CHECK(apply(end).revision == saved.revision);
    CHECK_FALSE(player.snapshot().atConfirmedEnd);
    CHECK(apply(app::ResumeCommand{}).positionMs == 50);
    const auto next = player.eventContext();
    start(next, 50);
    CHECK(apply(tick(next, 80)).positionMs == 80);
}

TEST_CASE_METHOD(PlayerClockFixture, "pausing before output exists does not require a physical acknowledgement",
                 "[application][clock]") {
    const auto context = load();
    if (GENERATE(false, true)) {
        apply(app::BufferingStarted{context});
    }
    const auto paused = apply(app::PauseCommand{});
    CHECK_FALSE(paused.pendingPauseRequest);
    const auto resumed = apply(app::ResumeCommand{});
    CHECK(resumed.generation == context.generation);
    CHECK_FALSE(resumed.pendingPauseRequest);
    CHECK(apply(app::PlaybackPaused{context, app::PauseRequestId{paused.revision}, {app::ReleasedOutput{}}}).revision ==
          resumed.revision);
    CHECK_FALSE(context.cancellation.isCancelled());
    start(context, 0);
    CHECK(apply(tick(context, 200)).positionMs == 200);
}

TEST_CASE_METHOD(PlayerClockFixture, "resuming a confirmed drained sequential source does not replay it",
                 "[application][clock]") {
    const auto context = load(std::nullopt, false);
    start(context, 0);
    const auto last = tick(context, 88000);
    apply(last);
    apply(app::PauseCommand{});
    const bool measured = GENERATE(false, true);
    const auto end      = apply(app::PlaybackEnded{
        context, app::DrainedOutput{last.clock, measured ? std::optional{90000U} : std::nullopt}
    });
    REQUIRE(end.state == app::PlaybackState::Paused);
    CHECK_FALSE(end.session);
    CHECK(end.positionMs == (measured ? 90000U : 88000U));
    REQUIRE(end.atConfirmedEnd);
    const auto resumed = GENERATE(false, true) ? apply(app::PlayCommand{}) : apply(app::ResumeCommand{});
    REQUIRE(resumed.state == app::PlaybackState::Stopped);
    CHECK_FALSE(resumed.session);
    CHECK_FALSE(resumed.atConfirmedEnd);
    CHECK(resumed.positionMs == 0);
    CHECK(apply(app::PlayCommand{}).state == app::PlaybackState::Resolving); /* A separate play is a replay. */
}

TEST_CASE_METHOD(PlayerClockFixture, "a device interruption is consumed once across a retained resume",
                 "[application][clock]") {
    const auto                context     = load();
    const auto                actualStart = start(context, 0);
    const app::PlaybackPaused interrupted{
        context, std::nullopt, {app::RetainedOutput{}, app::DeviceInterruption{10, player.snapshot().resumeEpoch}}
    };
    const app::PlaybackPaused alsoInterrupted{
        context, std::nullopt, {app::RetainedOutput{}, app::DeviceInterruption{11, player.snapshot().resumeEpoch}}
    };
    const auto held = apply(interrupted);
    REQUIRE(held.state == app::PlaybackState::Paused);
    CHECK(apply(alsoInterrupted).revision == held.revision); /* Consumed even with no snapshot change. */
    const auto resumed = apply(app::ResumeCommand{});
    REQUIRE(resumed.state == app::PlaybackState::Playing);
    CHECK(apply(interrupted).revision == resumed.revision);
    CHECK(apply(alsoInterrupted).revision == resumed.revision);
    CHECK(apply(app::PlaybackPaused{
                    context,
                    std::nullopt,
                    {app::ReleasedOutput{checkpointAt(actualStart, time.now(), 0)},
                               app::DeviceInterruption{9, player.snapshot().resumeEpoch}}
    })
              .revision == resumed.revision);
    CHECK(player.snapshot().state == app::PlaybackState::Playing);
    const auto request = apply(app::PauseCommand{});
    REQUIRE(request.pendingPauseRequest);
    CHECK(apply(interrupted).pendingPauseRequest == request.pendingPauseRequest);
    apply(app::ResumeCommand{});
    const auto fresh = apply(app::PlaybackPaused{
        context,
        std::nullopt,
        {app::ReleasedOutput{checkpointAt(actualStart, time.now(), 0)},
                   app::DeviceInterruption{12, player.snapshot().resumeEpoch}}
    });
    CHECK(fresh.state == app::PlaybackState::Paused);
    CHECK_FALSE(fresh.session);
}

TEST_CASE_METHOD(PlayerClockFixture, "interruption sequences may restart with a new output generation",
                 "[application][clock]") {
    const auto old = load();
    start(old, 0);
    apply(app::PlaybackPaused{
        old, std::nullopt, {app::RetainedOutput{}, app::DeviceInterruption{100, player.snapshot().resumeEpoch}}
    });
    apply(app::ResumeCommand{});
    const auto next    = apply(app::SeekCommand{200});
    const auto context = player.eventContext();
    CHECK(context.session == old.session);
    CHECK(apply(app::PlaybackPaused{
                    old,
                    std::nullopt,
                    {app::ReleasedOutput{}, app::DeviceInterruption{101, player.snapshot().resumeEpoch}}
    })
              .revision == next.revision);
    const auto held = apply(app::PlaybackPaused{
        context, std::nullopt, {app::RetainedOutput{}, app::DeviceInterruption{0, player.snapshot().resumeEpoch}}
    });
    CHECK(held.state == app::PlaybackState::Paused);
    CHECK(held.session == context.session);
}

TEST_CASE_METHOD(PlayerClockFixture, "player validates clock event identity and freshness before advancing",
                 "[application][clock]") {
    const auto old = load();
    start(old, 0);
    REQUIRE(apply(tick(old, 600)).positionMs == 600);
    const auto late    = tick(old, 650);
    const auto request = apply(app::SeekCommand{150});
    REQUIRE(request.state == app::PlaybackState::Seeking);
    const auto current = player.eventContext();
    expectIgnored(tick(current, 200));
    apply(app::BufferingStarted{current});
    REQUIRE(apply(seekStart(current, request, 150)).state == app::PlaybackState::Playing);
    expectIgnored(late);
    const auto valid         = tick(current, 200);
    auto       invalid       = valid;
    invalid.clock.positionMs = 650;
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
    SECTION("confirmed consumption cannot be ahead of the display") { invalid.clock.confirmedPositionMs = 651; }
    expectIgnored(invalid);
    CHECK(player.snapshot().positionMs == 150);
    REQUIRE(apply(valid).positionMs == 200); /* A rejected observation does not consume this timestamp. */
    const auto previousTrack = tick(current, 250);
    const auto next          = load();
    start(next, 0);
    expectIgnored(previousTrack);
    REQUIRE(apply(tick(next, 10)).positionMs == 10);
    REQUIRE(player.handle(app::StopCommand{}));
    expectIgnored(tick(next, 30));
}
} /* namespace */
