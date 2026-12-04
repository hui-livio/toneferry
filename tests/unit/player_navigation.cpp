#include "mock_audio_output.hpp"
#include "player_clock_sample.hpp"
#include "toneferry/core/application/player_contract.hpp"
#include "toneferry/core/audio/output_pump.hpp"
#include "virtual_clock.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <chrono>
#include <limits>

namespace {
namespace app    = toneferry::core::application;
namespace audio  = toneferry::core::audio;
namespace domain = toneferry::core::domain;
using toneferry::test::checkpointAt;
using toneferry::test::clockAt;
using namespace std::chrono_literals;

struct NavigationFixture {
    toneferry::test::VirtualClock time;
    app::PlayerService            player{[this] { return time.now(); }};
    const domain::QueueItemId     item{domain::Uuid::randomV4()};
    const domain::TrackId         track{domain::Uuid::randomV4()};
    const domain::SourceId        a{domain::Uuid::randomV4()}, b{domain::Uuid::randomV4()}, c{domain::Uuid::randomV4()};

    app::PlaybackSnapshot apply(const auto& input) {
        const auto result = player.handle(input);
        REQUIRE(result);
        return *result;
    }
    app::PlaybackStarted atPreviewFrame(const app::PlaybackEventContext& ctx, const app::PlaybackSource& source,
                                        std::uint64_t firstFrame = 0, std::uint32_t rate = 1000,
                                        app::PlaybackStartEvidence evidence = {}) {
        REQUIRE(source.edition.previewEndMs);
        const auto window = audio::PreviewFrameWindow::fromOutput(*source.edition.previewEndMs, rate, firstFrame);
        REQUIRE(window);
        app::PlaybackStarted start{ctx, time.now(), window->startPositionMs(), source, evidence};
        start.previewWindow = window;
        return start;
    }
    app::PlaybackEventContext open(std::optional<std::uint32_t> duration = 90000, bool seekable = true) {
        apply(app::LoadCommand{
            {item, track, duration, app::PlaybackSource{a, seekable}},
            true
        });
        const auto context = player.eventContext();
        apply(app::BufferingStarted{context});
        REQUIRE(apply(app::PlaybackStarted{context, time.now(), 0}).state == app::PlaybackState::Playing);
        return context;
    }
    app::PlaybackSnapshot progress(const app::PlaybackEventContext& context, std::uint32_t ms) {
        time.advanceBy(50ms);
        return apply(app::PlaybackClockUpdated{
            context,
            {.session    = context.session,
              .generation = context.generation,
              .sampleRate = 1000,
              .positionMs = ms,
              .sampledAt  = time.now()}
        });
    }
    app::SourceSwitchPrepared prepared(const app::PlaybackEventContext& context, domain::SourceId id,
                                       std::uint32_t ms) {
        /* This fixture supplies verified full single assets unless the test specifies a structured edition. */
        return {
            .context                   = context,
            .track                     = track,
            .source                    = {id, true},
            .startPositionMs           = ms,
            .timelineAligned           = true,
            .legacyWholeAssetsVerified = true
        };
    }
    static app::SourceSwitchPermit permit(const app::PlaybackSnapshot& snapshot) {
        REQUIRE(snapshot.pendingSourceSwitch);
        REQUIRE(snapshot.pendingSourceSwitch->verified);
        return snapshot.pendingSourceSwitch->verified->permit;
    }
    void releaseBeforeStart(const app::PlaybackEventContext& ctx) {
        apply(app::OutputControlReady{ctx});
        const auto pause = apply(app::PauseCommand{});
        REQUIRE(pause.pendingPauseRequest);
        const auto released = apply(app::PlaybackPaused{ctx, pause.pendingPauseRequest, {app::ReleasedOutput{}}});
        REQUIRE(released.state == app::PlaybackState::Paused);
        REQUIRE_FALSE(released.session);
    }
    app::PlaybackEventContext saveBeforeFirstFrame(std::optional<app::PlaybackSource> hint,
                                                   std::optional<app::PlaybackSource> resolved) {
        apply(app::LoadCommand{
            {item, track, 180000, hint},
            true
        });
        const auto ctx = player.eventContext();
        if (resolved)
            apply(app::SourceResolved{ctx, *resolved});
        REQUIRE(apply(app::BufferingStarted{ctx}).canSeek);
        apply(app::SeekCommand{5000, item});
        releaseBeforeStart(player.eventContext());
        REQUIRE(apply(app::SeekCommand{8000, item}).positionMs == 8000);
        apply(app::ResumeCommand{});
        return player.eventContext();
    }
    app::PlaybackSnapshot pauseAtEnd(std::uint32_t endMs) {
        apply(app::PauseCommand{});
        apply(app::SeekCommand{endMs, item});
        return apply(app::PlaybackEnded{
            player.eventContext(), app::DrainedSeekEnd{a, endMs, endMs}
        });
    }
};

TEST_CASE_METHOD(NavigationFixture, "slider and signed steps supersede seeks in player order",
                 "[application][navigation]") {
    const auto initial = open();
    REQUIRE(progress(initial, 8000).positionMs == 8000);
    const auto staleDrag = apply(app::SeekCommand{20000, domain::QueueItemId{domain::Uuid::randomV4()}});
    CHECK(staleDrag.positionMs == 8000);
    CHECK(staleDrag.generation == initial.generation);
    const auto drag = apply(app::SeekCommand{60000, item});
    REQUIRE(drag.state == app::PlaybackState::Seeking);
    const auto oldSeek = player.eventContext();
    const auto forward = apply(app::SeekByCommand{10000});
    CHECK(forward.positionMs == 70000);
    CHECK(oldSeek.cancellation.isCancelled());
    const auto back = apply(app::SeekByCommand{-10000});
    CHECK(back.positionMs == 60000);
    CHECK(back.generation == drag.generation + 2);
    CHECK(back.session == initial.session);
    CHECK(progress(oldSeek, 75000).revision == back.revision);
    const auto end = apply(app::SeekByCommand{std::numeric_limits<std::int64_t>::max()});
    CHECK(end.positionMs == 90000);
    CHECK(end.currentItem == item);
    CHECK(apply(app::SeekByCommand{10000}).revision == end.revision);
    const auto begin = apply(app::SeekByCommand{std::numeric_limits<std::int64_t>::min()});
    CHECK(begin.positionMs == 0);
    CHECK(apply(app::SeekByCommand{0}).generation == begin.generation);
}

TEST_CASE_METHOD(NavigationFixture, "seek permission comes from the source, not track duration",
                 "[application][navigation]") {
    SECTION("known duration but non-seekable") {
        open(90000, false);
        const auto before = player.snapshot();
        REQUIRE_FALSE(before.canSeek);
        REQUIRE_FALSE(player.handle(app::SeekCommand{300, item}));
        REQUIRE_FALSE(player.handle(app::SeekByCommand{10000}));
        CHECK(player.snapshot().revision == before.revision);
    }
    SECTION("unknown duration and seekable, including a released pipeline") {
        const auto                 old = open(std::nullopt, true);
        const app::PlaybackStarted started{old, time.now(), 0};
        REQUIRE(player.snapshot().canSeek);
        apply(app::PlaybackPaused{
            old,
            std::nullopt,
            {app::ReleasedOutput{checkpointAt(started, time.now(), 0)},
                       app::DeviceInterruption{1, player.snapshot().resumeEpoch}}
        });
        const auto saved = apply(app::SeekCommand{3000, item});
        const auto step  = apply(app::SeekByCommand{10000});
        CHECK(step.positionMs == 13000);
        CHECK(step.generation == saved.generation);
        CHECK_FALSE(step.session);
        CHECK(apply(app::SeekByCommand{std::numeric_limits<std::int64_t>::max()}).positionMs ==
              std::numeric_limits<std::uint32_t>::max());
    }
}

TEST_CASE_METHOD(NavigationFixture, "output binding can grant seek only after the source is known",
                 "[application][navigation]") {
    apply(app::LoadCommand{
        {item, track, 90000},
        true
    });
    const auto context   = player.eventContext();
    const auto buffering = apply(app::BufferingStarted{context});
    CHECK_FALSE(buffering.source);
    CHECK_FALSE(buffering.canSeek);
    const auto started = apply(app::PlaybackStarted{
        context, time.now(), 0, app::PlaybackSource{a, true}
    });
    CHECK(started.source == a);
    CHECK(started.canSeek);
    REQUIRE(apply(app::SeekByCommand{10000}).positionMs == 10000);
}

TEST_CASE_METHOD(NavigationFixture, "manual source switch commits only the verified source and anchor",
                 "[application][navigation]") {
    const auto old = open();
    progress(old, 30000);
    app::SwitchStartMode mode   = app::SwitchStartMode::FromCurrentPosition;
    std::uint32_t        target = 30000;
    SECTION("continue at the audible position") {}
    SECTION("explicitly restart from zero while paused") {
        apply(app::PauseCommand{});
        mode   = app::SwitchStartMode::FromStart;
        target = 0;
    }
    const auto intent    = player.snapshot().intent;
    const auto switching = apply(app::SwitchSourceCommand{item, b, mode});
    const auto next      = player.eventContext();
    CHECK(switching.state == app::PlaybackState::Switching);
    REQUIRE(switching.pendingSourceSwitch);
    CHECK(switching.pendingSourceSwitch->targetPositionMs == target);
    CHECK(switching.positionMs == 30000);
    CHECK(switching.source == a);
    CHECK_FALSE(switching.canSeek);
    CHECK(next.session == old.session);
    CHECK(next.generation == old.generation + 1);
    CHECK(old.cancellation.isCancelled());
    CHECK(progress(old, 31000).revision == switching.revision);
    CHECK(apply(app::BufferingStarted{next}).revision == switching.revision);
    REQUIRE_FALSE(player.handle(app::SeekByCommand{1000}));
    auto proof = prepared(next, b, target);
    if (mode == app::SwitchStartMode::FromStart) {
        proof.source.seekable = false;
        proof.timelineAligned = false;
    }
    const app::PlaybackStarted premature{next, time.now(), target, proof.source};
    REQUIRE_FALSE(player.handle(premature));
    const auto buffering = apply(proof);
    CHECK(buffering.state == app::PlaybackState::Buffering);
    CHECK(buffering.source == a);
    REQUIRE_FALSE(player.handle(premature)); /* The clock did not tick, but this event has no permit. */
    REQUIRE_FALSE(player.handle(app::PlaybackEnded{
        next, app::DrainedSeekEnd{b, target, target}
    }));
    CHECK(player.snapshot().revision == buffering.revision);
    const auto again = apply(proof);
    CHECK(again.revision == buffering.revision);
    CHECK(permit(again) == permit(buffering));
    const auto active = apply(app::PlaybackStarted{next, time.now(), target, proof.source, permit(buffering)});
    CHECK(active.source == b);
    CHECK(active.track == track);
    CHECK(active.currentItem == item);
    CHECK(active.intent == intent);
    CHECK(active.state ==
          (intent == app::PlaybackIntent::Play ? app::PlaybackState::Playing : app::PlaybackState::Paused));
    CHECK(active.positionMs == target);
    CHECK(active.canSeek == proof.source.seekable);
    CHECK_FALSE(active.pendingSourceSwitch);
}

TEST_CASE_METHOD(NavigationFixture, "resume cannot skip a pending source validation or its media anchor",
                 "[application][navigation]") {
    const auto old = open();
    progress(old, 30000);
    apply(app::SwitchSourceCommand{item, b, app::SwitchStartMode::FromStart});
    const auto                 candidate = player.eventContext();
    const app::PlaybackStarted ready{
        candidate, time.now(), 0, app::PlaybackSource{b, true}
    };
    apply(app::PlaybackPaused{
        candidate, std::nullopt, {app::RetainedOutput{}, app::DeviceInterruption{1, player.snapshot().resumeEpoch}}
    });
    time.advanceBy(1ms);
    const auto whilePaused = time.now();
    time.advanceBy(1ms);
    const auto waiting = apply(app::PlayCommand{});
    REQUIRE(waiting.state == app::PlaybackState::Buffering);
    REQUIRE_FALSE(player.handle(ready));
    CHECK(player.snapshot().revision == waiting.revision);
    CHECK(player.snapshot().positionMs == 30000);
    const auto verified = apply(prepared(candidate, b, 0));
    REQUIRE_FALSE(player.handle(ready)); /* Validation cannot legitimize an already produced start. */
    auto backdated     = ready;
    backdated.evidence = permit(verified);
    REQUIRE_FALSE(player.handle(backdated)); /* Nor may the delivery thread relabel the old timestamp. */
    CHECK(player.snapshot().revision == verified.revision);
    CHECK(player.snapshot().source == a);
    const app::PlaybackStarted authorized{
        candidate, time.now(), 0, app::PlaybackSource{b, true},
           permit(verified)
    };
    time.advanceBy(10ms); /* Delivery time is not the boundary for a valid start. */
    const auto committed = apply(authorized);
    CHECK(committed.source == b);
    CHECK(committed.positionMs == 0);
    CHECK(committed.state == app::PlaybackState::Playing);
    const auto late = apply(app::PlaybackClockUpdated{
        candidate,
        {.session    = candidate.session,
          .generation = candidate.generation,
          .sampleRate = 1000,
          .positionMs = 900,
          .sampledAt  = whilePaused}
    });
    CHECK(late.revision == committed.revision);
    CHECK(progress(candidate, 100).positionMs == 100);
}

TEST_CASE_METHOD(NavigationFixture, "a late pause acknowledgement cannot undo resume during a switch",
                 "[application][navigation]") {
    open();
    apply(app::SwitchSourceCommand{item, b, app::SwitchStartMode::FromStart});
    const auto                 candidate = player.eventContext();
    const auto                 proof     = prepared(candidate, b, 0);
    const auto                 verified  = apply(proof);
    const app::PlaybackStarted ready{candidate, time.now(), 0, proof.source, permit(verified)};
    apply(app::OutputControlReady{candidate});
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest);
    const app::PlaybackPaused ack{candidate, *pause.pendingPauseRequest, {app::RetainedOutput{}}};
    time.advanceBy(1ms);
    const app::PlaybackClockUpdated duringPause{
        candidate,
        {.session    = candidate.session,
          .generation = candidate.generation,
          .sampleRate = 1000,
          .positionMs = 900,
          .sampledAt  = time.now()}
    };
    time.advanceBy(1ms);
    const auto resumed = apply(app::ResumeCommand{});
    REQUIRE(resumed.pendingPauseRequest == pause.pendingPauseRequest);
    const auto retained = apply(ack);
    CHECK(retained.intent == app::PlaybackIntent::Play);
    CHECK_FALSE(retained.pendingPauseRequest);
    CHECK(retained.state == app::PlaybackState::Buffering);
    CHECK(apply(ack).revision == retained.revision);
    const auto started = apply(ready);
    CHECK(started.source == b);
    CHECK(started.state == app::PlaybackState::Playing);
    CHECK(apply(duringPause).revision == started.revision);
    CHECK(progress(candidate, 100).positionMs == 100);
}

TEST_CASE_METHOD(NavigationFixture, "an explicit seek cannot succeed by reopening a sequential stream at zero",
                 "[application][navigation]") {
    const auto old = open();
    progress(old, 30000);
    app::PlayerCommand command = app::SeekCommand{60000, item};
    SECTION("absolute slider release") {}
    SECTION("relative step") { command = app::SeekByCommand{30000}; }
    REQUIRE(apply(command).positionMs == 60000);
    const auto seek = player.eventContext();
    apply(app::BufferingStarted{seek});
    const auto failed = apply(app::PlaybackStarted{
        seek, time.now(), 0, app::PlaybackSource{a, false}
    });
    REQUIRE(failed.state == app::PlaybackState::Failed);
    REQUIRE(failed.error);
    CHECK(failed.error->code == domain::ErrorCode::Unsupported);
    CHECK(failed.error->operation == seek.operation);
    CHECK(failed.positionMs == 30000);
    CHECK(failed.source == a);
    CHECK(seek.cancellation.isCancelled());
    CHECK(progress(seek, 60100).revision == failed.revision);

    /* An explicit retry is an ordinary reopen, no longer a live seek. */
    apply(app::PlayCommand{});
    const auto retry = player.eventContext();
    CHECK_FALSE(apply(app::BufferingStarted{retry}).canSeek);
    CHECK(apply(app::PlaybackStarted{retry, time.now(), 0}).state == app::PlaybackState::Playing);
    CHECK(progress(retry, 100).positionMs == 100);
}

TEST_CASE_METHOD(NavigationFixture, "a seek to the drained end completes without a playable frame",
                 "[application][navigation]") {
    std::optional<std::uint32_t> duration = 90000;
    app::PlayerCommand           command  = app::SeekByCommand{80000};
    SECTION("relative step clamped to the known end") {}
    SECTION("decoder confirms the absolute target on a track of unknown length") {
        duration.reset();
        command = app::SeekCommand{90000, item};
    }
    const auto original = open(duration);
    progress(original, 30000);
    REQUIRE(apply(command).positionMs == 90000);
    const auto seek      = player.eventContext();
    const auto buffering = apply(app::BufferingStarted{seek});
    REQUIRE_FALSE(player.handle(app::PlaybackEnded{
        seek, app::DrainedOutput{clockAt(seek, time.now(), 90000, 0)}})); /* A bare EOF is not a seek result. */
    CHECK(player.snapshot().revision == buffering.revision);
    const app::PlaybackEnded eof{
        seek, app::DrainedSeekEnd{a, 90000, 90000}
    };
    const auto finished = apply(eof);
    CHECK(finished.state == app::PlaybackState::Stopped);
    CHECK_FALSE(finished.session);
    CHECK(finished.currentItem == item);
    CHECK(finished.source == a);
    CHECK(finished.positionMs == 0);
    CHECK_FALSE(finished.error);
    CHECK(seek.cancellation.isCancelled());
    CHECK(apply(eof).revision == finished.revision);
}

TEST_CASE_METHOD(NavigationFixture, "an actual start and EOF survive reordering with the buffering phase",
                 "[application][navigation]") {
    open(std::nullopt);
    const auto                 seeking = apply(app::SeekCommand{5000, item});
    const auto                 ctx     = player.eventContext();
    const app::PlaybackStarted started{
        ctx, time.now(), 5005, app::PlaybackSource{a, true},
           app::SeekLanding{5000}
    };
    const app::BufferingStarted phase{ctx};
    audio::AudioClock           clock{ctx.session, ctx.generation, 1000, started.startPositionMs, time.now()};
    REQUIRE(clock.setRunning(true, time.now()));
    time.advanceBy(45ms);
    REQUIRE(clock.observe({
        ctx.session, ctx.generation, 45, {.renderedFrames = 45, .precise = true},
           time.now()
    }));
    const app::PlaybackEnded eof{
        ctx, app::DrainedOutput{clock.snapshot(), 5050, started.reference()}
    };
    SECTION("start before phase, drain after phase") {
        const auto early = apply(started);
        CHECK(early.state == app::PlaybackState::Seeking);
        CHECK(early.revision == seeking.revision);
        CHECK(early.positionMs == 5000);
        CHECK(apply(started).revision == seeking.revision);
        auto conflicting = started;
        ++conflicting.startPositionMs;
        REQUIRE_FALSE(player.handle(conflicting));
        const auto ready = apply(phase);
        REQUIRE(ready.state == app::PlaybackState::Playing);
        CHECK(ready.positionMs == 5005);
        CHECK(apply(phase).revision == ready.revision);
        apply(eof);
    }
    SECTION("both output facts arrive before the phase") {
        if (GENERATE(false, true)) {
            CHECK(apply(eof).revision == seeking.revision);
            apply(started);
        } else {
            CHECK(apply(started).revision == seeking.revision);
            apply(eof);
        }
        CHECK(player.snapshot().revision == seeking.revision + 1);
        CHECK(apply(phase).revision == seeking.revision + 1); /* No intermediate Playing or need for a late phase. */
    }
    SECTION("terminal evidence survives the originating deadline without admitting stale phase work") {
        auto lateStart             = started;
        lateStart.context.deadline = started.startedAt + 1ms; /* The start was recorded on time. */
        auto lateEnd               = eof;
        lateEnd.context            = lateStart.context;
        CHECK(apply(app::BufferingStarted{lateStart.context}).revision == seeking.revision);
        if (GENERATE(false, true)) {
            CHECK(apply(lateStart).revision == seeking.revision);
            apply(lateEnd);
        } else {
            CHECK(apply(lateEnd).revision == seeking.revision);
            apply(lateStart);
        }
        CHECK(player.snapshot().revision == seeking.revision + 1);
    }
    const auto ended = player.snapshot();
    CHECK(ended.state == app::PlaybackState::Stopped);
    CHECK(ended.durationMs == 5050);
    CHECK_FALSE(ended.session);
    CHECK(apply(eof).revision == ended.revision);
}

TEST_CASE_METHOD(NavigationFixture, "a staged start is local to its attempt and respects a subsequent pause",
                 "[application][navigation]") {
    open(std::nullopt);
    const auto                 seek = apply(app::SeekCommand{5000, item});
    const auto                 ctx  = player.eventContext();
    const app::PlaybackStarted start{
        ctx, time.now(), 5005, app::PlaybackSource{a, true},
           app::SeekLanding{5000}
    };
    CHECK(apply(start).revision == seek.revision);
    time.advanceBy(40ms);
    CHECK(apply(app::PlaybackClockUpdated{ctx, clockAt(ctx, time.now(), 5005, 40)}).revision == seek.revision);
    SECTION("pause while waiting for buffering") {
        const auto pause = apply(app::PauseCommand{});
        REQUIRE(pause.pendingPauseRequest);
        if (GENERATE(false, true)) {
            const auto ready = apply(app::BufferingStarted{ctx});
            CHECK(ready.state == app::PlaybackState::Paused);
            CHECK(ready.pendingPauseRequest == pause.pendingPauseRequest);
        }
        const auto saved = apply(app::PlaybackPaused{
            ctx, *pause.pendingPauseRequest, {app::ReleasedOutput{checkpointAt(start, time.now(), 40)}}});
        CHECK_FALSE(saved.session);
        CHECK(saved.positionMs == 5045);
        CHECK(apply(app::ResumeCommand{}).positionMs == 5045);
    }
    SECTION("a newer seek invalidates the staged start and checkpoint") {
        const auto replacement = apply(app::SeekCommand{6000, item});
        const auto next        = player.eventContext();
        REQUIRE(next.generation != ctx.generation);
        CHECK(apply(app::BufferingStarted{ctx}).revision == replacement.revision);
        CHECK(apply(start).revision == replacement.revision);
        CHECK(apply(app::BufferingStarted{next}).state == app::PlaybackState::Buffering);
        CHECK(apply(app::PlaybackStarted{
                        next, time.now(), 6002, app::PlaybackSource{a, true},
                           app::SeekLanding{6000}
        })
                  .positionMs == 6002);
    }
}

TEST_CASE_METHOD(NavigationFixture, "a verified landing drives navigation and the first playing snapshot",
                 "[application][navigation]") {
    const auto hint = GENERATE(5500U, 90000U);
    progress(open(hint), hint == 5500 ? 500U : 30000U);
    apply(app::SeekCommand{5000, item});
    const auto                  ctx = player.eventContext();
    const app::BufferingStarted phase{ctx};
    const bool                  phaseFirst = GENERATE(false, true);
    if (phaseFirst) {
        apply(phase);
    }
    apply(app::PlaybackStarted{
        ctx, time.now(), 5005, app::PlaybackSource{a, true},
           app::SeekLanding{5000}
    });
    time.advanceBy(1s);
    apply(app::PlaybackClockUpdated{ctx, clockAt(ctx, time.now(), 5005, 1000)});
    CHECK(player.snapshot().durationMs == (hint == 5500 ? std::nullopt : std::optional{hint}));
    if (!phaseFirst) {
        REQUIRE(player.snapshot().state == app::PlaybackState::Seeking);
        CHECK(player.snapshot().positionMs == 5000);
    }
    SECTION("publish and then step") {
        const auto ready = apply(phase);
        CHECK(ready.state == app::PlaybackState::Playing);
        CHECK(ready.positionMs == 6005);
        CHECK(apply(app::SeekByCommand{100}).positionMs == 6105);
    }
    SECTION("step before phase delivery") { CHECK(apply(app::SeekByCommand{100}).positionMs == 6105); }
    SECTION("a disproven catalog hint cannot clip the next drag") {
        CHECK(apply(app::SeekCommand{6500, item}).positionMs == 6500);
    }
    SECTION("switch from the audible position after a retained pause") {
        const auto pause = apply(app::PauseCommand{});
        REQUIRE(pause.pendingPauseRequest);
        apply(app::PlaybackPaused{ctx, pause.pendingPauseRequest, {app::RetainedOutput{}}});
        const auto candidate = apply(app::SwitchSourceCommand{item, b, app::SwitchStartMode::FromCurrentPosition});
        REQUIRE(candidate.pendingSourceSwitch);
        CHECK(candidate.pendingSourceSwitch->targetPositionMs == 6005);
        CHECK(candidate.positionMs == 6005);
    }
}

TEST_CASE_METHOD(NavigationFixture, "navigation uses the physical seek capability of a staged same-source reopen",
                 "[application][navigation]") {
    const auto                 old = open();
    const app::PlaybackStarted original{old, time.now(), 0};
    apply(app::PlaybackPaused{
        old,
        std::nullopt,
        {app::ReleasedOutput{checkpointAt(original, time.now(), 0)}, app::DeviceInterruption{1, app::ResumeEpoch{0}}}
    });
    apply(app::ResumeCommand{});
    const auto ctx = player.eventContext();
    apply(app::OutputControlReady{ctx});
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest);
    REQUIRE(apply(app::PlaybackPaused{ctx, pause.pendingPauseRequest, {app::RetainedOutput{}}}).canSeek);
    const auto staged = apply(app::PlaybackStarted{
        ctx, time.now(), 0, app::PlaybackSource{a, false}
    });
    CHECK_FALSE(staged.canSeek);
    CHECK_FALSE(player.handle(app::SeekByCommand{100}));
    CHECK_FALSE(player.handle(app::SeekCommand{200, item}));
    CHECK(player.snapshot().revision == staged.revision);
}

TEST_CASE_METHOD(NavigationFixture, "a navigation drain arriving before the start cannot validate its own binding",
                 "[application][navigation]") {
    constexpr std::uint32_t target = 30000, end = 30100;
    progress(open(std::nullopt), target);
    const bool switching = GENERATE(false, true);
    if (switching) {
        apply(app::SwitchSourceCommand{item, b, app::SwitchStartMode::FromCurrentPosition});
    } else {
        apply(app::SeekCommand{target, item});
    }
    const auto ctx         = player.eventContext();
    const auto beforeGrant = time.now();
    time.advanceBy(1ms);
    const app::PlaybackSource  binding{switching ? b : a, true};
    app::PlaybackStartEvidence evidence = app::SeekLanding{target};
    if (switching) {
        evidence = permit(apply(prepared(ctx, b, target)));
    } else {
        apply(app::BufferingStarted{ctx});
    }
    const app::PlaybackStarted started{ctx, time.now(), target, binding, evidence};
    apply(app::OutputControlReady{ctx});
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest);
    const auto report = [&](std::optional<app::OutputStartRef> ref) {
        return player.handle(app::PlaybackEnded{
            ctx, app::DrainedOutput{clockAt(ctx, time.now(), target, 0), end, ref}
        });
    };
    REQUIRE_FALSE(report(std::nullopt));
    REQUIRE_FALSE(report(app::OutputStartRef{time.now() + 1ms, evidence}));
    if (switching) {
        REQUIRE_FALSE(report(app::OutputStartRef{beforeGrant, evidence}));
        REQUIRE_FALSE(report(app::OutputStartRef{time.now(), app::SourceSwitchPermit{domain::Uuid::randomV4()}}));
    } else {
        REQUIRE_FALSE(report(app::OutputStartRef{time.now(), app::SeekLanding{target - 1}}));
    }
    const app::PlaybackDrain drain = app::DrainedOutput{clockAt(ctx, time.now(), target, 0), end, started.reference()};
    CHECK(apply(app::PlaybackPaused{ctx, *pause.pendingPauseRequest, {drain}}).revision == pause.revision);
    REQUIRE(report(started.reference())); /* A matching duplicate does not consume the pause request either. */
    REQUIRE_FALSE(player.handle(app::PlaybackEnded{
        ctx, app::DrainedOutput{clockAt(ctx, time.now(), target, 0), end + 1, started.reference()}
    }));
    CHECK(player.snapshot().revision == pause.revision);
    CHECK(player.snapshot().pendingPauseRequest == pause.pendingPauseRequest);
    CHECK(player.snapshot().source == a);
    SECTION("the validated start settles the deferred result once") {
        const auto settled = apply(started);
        CHECK(settled.revision == pause.revision + 1);
        CHECK(settled.source == binding.id);
        CHECK(settled.atConfirmedEnd);
        CHECK(settled.durationMeasured);
        CHECK(settled.durationMs == end);
        CHECK(settled.positionMs == end);
        CHECK_FALSE(settled.session);
        CHECK(apply(app::PlaybackEnded{ctx, drain}).revision == settled.revision);
    }
    SECTION("a matching reference does not excuse the wrong actual source") {
        auto wrong        = started;
        wrong.source      = app::PlaybackSource{c, true};
        const auto failed = apply(wrong);
        CHECK(failed.state == app::PlaybackState::Failed);
        CHECK(failed.source == a);
        CHECK_FALSE(failed.atConfirmedEnd);
        CHECK_FALSE(failed.durationMeasured);
        CHECK(apply(started).revision == failed.revision);
    }
    SECTION("a reference for another start cannot end the actual output") {
        time.advanceBy(1ms);
        auto actual      = started;
        actual.startedAt = time.now();
        const auto bound = apply(actual);
        REQUIRE(bound.source == binding.id);
        CHECK(bound.pipelineRetained);
        CHECK_FALSE(bound.atConfirmedEnd);
        CHECK_FALSE(report(started.reference()));
        REQUIRE(report(actual.reference()));
        CHECK(player.snapshot().atConfirmedEnd);
    }
}

TEST_CASE_METHOD(NavigationFixture, "a paused seek can save drained EOF without starting the clock",
                 "[application][navigation]") {
    const auto old = open();
    progress(old, 30000);
    apply(app::SeekCommand{90000, item});
    const auto seek = player.eventContext();
    apply(app::OutputControlReady{seek});
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest);
    const bool acknowledgeBeforeEOF = GENERATE(false, true);
    if (acknowledgeBeforeEOF) {
        apply(app::PlaybackPaused{seek, *pause.pendingPauseRequest, {app::RetainedOutput{}}});
    }
    const app::DrainedSeekEnd evidence{a, 90000, 90000};
    const auto                paused = apply(app::PlaybackEnded{seek, evidence});
    REQUIRE(paused.state == app::PlaybackState::Paused);
    CHECK(paused.intent == app::PlaybackIntent::Pause);
    CHECK(paused.positionMs == 90000);
    CHECK_FALSE(paused.session);
    CHECK_FALSE(paused.pipelineRetained);
    CHECK_FALSE(paused.pendingPauseRequest);
    CHECK(paused.atConfirmedEnd);
    CHECK(seek.cancellation.isCancelled());
    CHECK(apply(app::PlaybackStarted{seek, time.now(), 90000}).revision == paused.revision);
    SECTION("resume at the saved end") {
        const auto completed = apply(app::ResumeCommand{});
        CHECK(completed.state == app::PlaybackState::Stopped);
        CHECK_FALSE(completed.session);
        CHECK_FALSE(completed.atConfirmedEnd);
    }
    SECTION("step back from the end before resuming") {
        const auto back = apply(app::SeekByCommand{-10000});
        CHECK(back.positionMs == 80000);
        CHECK_FALSE(back.atConfirmedEnd);
        CHECK(apply(app::ResumeCommand{}).positionMs == 80000);
        const auto reopen = player.eventContext();
        const auto ready  = apply(app::BufferingStarted{reopen});
        CHECK(apply(app::PlaybackEnded{seek, evidence}).revision == ready.revision);
        CHECK(apply(app::PlaybackStarted{reopen, time.now(), 80000}).state == app::PlaybackState::Playing);
    }
}

TEST_CASE_METHOD(NavigationFixture, "a verified candidate can complete a switch at drained EOF",
                 "[application][navigation]") {
    open(std::nullopt);
    REQUIRE(pauseAtEnd(90000).durationMs == 90000);
    apply(app::SwitchSourceCommand{item, b, app::SwitchStartMode::FromCurrentPosition});
    const auto candidate   = player.eventContext();
    const auto beforeGrant = time.now();
    time.advanceBy(1ms);
    const auto grant = apply(prepared(candidate, b, 90000));
    REQUIRE(grant.source == a);
    /* A terminal pause receipt is subject to exactly the same permit/target checks as standalone EOF. */
    const auto ready = apply(app::OutputControlReady{candidate});
    REQUIRE(ready.pendingPauseRequest);
    const bool byReceipt = GENERATE(false, true);
    const auto deliver   = [&](const app::DrainedSeekEnd& evidence) -> app::PlayerResult {
        const app::PlaybackEnded eof{candidate, evidence};
        return byReceipt ? player.handle(app::PlaybackPaused{candidate, *ready.pendingPauseRequest, {eof.drain}})
                         : player.handle(eof);
    };
    app::DrainedSeekEnd landing{b, 90000, 90000};
    REQUIRE_FALSE(deliver(landing));
    landing.switchConfirmation =
        app::SwitchDrainConfirmation{app::SourceSwitchPermit{domain::Uuid::randomV4()}, time.now()};
    REQUIRE_FALSE(deliver(landing));
    landing.switchConfirmation = app::SwitchDrainConfirmation{permit(grant), beforeGrant};
    REQUIRE_FALSE(deliver(landing));
    landing.switchConfirmation->confirmedAt = time.now() + 1ms;
    REQUIRE_FALSE(deliver(landing));
    CHECK(player.snapshot().revision == ready.revision);
    CHECK(player.snapshot().pendingPauseRequest == ready.pendingPauseRequest);

    landing.switchConfirmation->confirmedAt = time.now();
    const bool resume                       = GENERATE(false, true);
    if (resume) {
        apply(app::ResumeCommand{});
    }
    time.advanceBy(5ms); /* Valid evidence may be delayed in the queue. */
    SECTION("matching candidate, target and measured end") {}
    SECTION("authorized but the decoder reports a different bound source") {
        landing.source    = c;
        const auto result = deliver(landing);
        REQUIRE(result);
        const auto& failed = *result;
        REQUIRE(failed.state == app::PlaybackState::Failed);
        REQUIRE(failed.error);
        CHECK(failed.error->code == domain::ErrorCode::ResolveFailed);
        CHECK(failed.source == a);
        CHECK(failed.durationMs == 90000);
        return;
    }
    const auto result = deliver(landing);
    REQUIRE(result);
    const auto& end = *result;
    CHECK(end.source == b);
    CHECK_FALSE(end.pendingSourceSwitch);
    CHECK(end.state == (resume ? app::PlaybackState::Stopped : app::PlaybackState::Paused));
    CHECK(end.positionMs == (resume ? 0U : 90000U));
    CHECK(end.durationMs == 90000);
    CHECK(end.durationMeasured);
    CHECK_FALSE(end.pipelineRetained);
    CHECK_FALSE(end.session);
    CHECK(apply(app::PlaybackEnded{candidate, landing}).revision == end.revision);
}

TEST_CASE_METHOD(NavigationFixture, "a staged switch cannot overwrite the committed source's EOF",
                 "[application][navigation]") {
    const auto original = open(90000, false);
    progress(original, 89995);
    apply(app::PauseCommand{});
    REQUIRE(apply(app::PlaybackEnded{
                      original, app::DrainedOutput{clockAt(original, time.now(), 0, 90000), 90000}
    })
                .atConfirmedEnd);
    apply(app::SwitchSourceCommand{item, b, app::SwitchStartMode::FromCurrentPosition});
    const auto candidate = player.eventContext();
    const auto grant     = apply(prepared(candidate, b, 90000));
    const auto output    = apply(app::OutputControlReady{candidate});
    REQUIRE(output.pendingPauseRequest);
    CHECK(output.atConfirmedEnd);
    SECTION("a device release discards the candidate, not A's EOF") {
        const auto held = apply(app::PlaybackPaused{
            candidate,
            std::nullopt,
            {app::ReleasedOutput{}, app::DeviceInterruption{1, player.snapshot().resumeEpoch}}
        });
        REQUIRE(held.state == app::PlaybackState::Paused);
        CHECK(held.source == a);
        CHECK_FALSE(held.pendingSourceSwitch);
        CHECK_FALSE(held.session);
        CHECK(held.positionMs == 90000);
        CHECK(held.durationMeasured);
        REQUIRE(held.atConfirmedEnd);
        const auto resume = apply(app::ResumeCommand{});
        CHECK(resume.state == app::PlaybackState::Stopped);
        CHECK_FALSE(resume.session);
        CHECK(apply(app::PlaybackStarted{
                        candidate, time.now(), 90000, app::PlaybackSource{b, true},
                           permit(grant)
        })
                  .revision == resume.revision);
    }
    SECTION("a user release suspends B; resume must not consume A's EOF") {
        const auto suspended =
            apply(app::PlaybackPaused{candidate, *output.pendingPauseRequest, {app::ReleasedOutput{}}});
        REQUIRE(suspended.pendingSourceSwitch);
        CHECK(suspended.atConfirmedEnd);
        REQUIRE(apply(app::ResumeCommand{}).state == app::PlaybackState::Switching);
        const auto reopened = player.eventContext();
        const auto fresh    = apply(prepared(reopened, b, 90000));
        const auto started  = apply(app::PlaybackStarted{
            reopened, time.now(), 90000, app::PlaybackSource{b, true},
               permit(fresh)
        });
        CHECK(started.source == b);
        CHECK_FALSE(started.atConfirmedEnd);
        CHECK(started.state == app::PlaybackState::Playing);
    }
    SECTION("a candidate's terminal failure does not change the binding or its capability") {
        const app::PlaybackFailure failure{
            .error          = {.code        = domain::ErrorCode::ResolveFailed,
                               .messageKey  = "test.candidate_failed",
                               .source      = a,
                               .safeDetails = {}},
            .sourceSeekable = true
        };
        /* Even an error mentioning A is evidence from the candidate's uncommitted attempt. */
        const auto failed = apply(app::PlaybackPaused{candidate, *output.pendingPauseRequest, {failure}});
        REQUIRE(failed.state == app::PlaybackState::Failed);
        CHECK(failed.atConfirmedEnd);
        CHECK(failed.source == a);
        CHECK_FALSE(failed.pendingSourceSwitch);
        REQUIRE(apply(app::PlayCommand{}).state ==
                app::PlaybackState::Resolving); /* Explicit retry, not a plain resume. */
        CHECK_FALSE(apply(app::BufferingStarted{player.eventContext()}).canSeek);
    }
}

TEST_CASE_METHOD(NavigationFixture, "a measured source end bounds subsequent navigation", "[application][navigation]") {
    open(std::nullopt);
    const auto end = pauseAtEnd(90000);
    REQUIRE(end.positionMs == 90000);
    CHECK(end.durationMs == 90000);
    REQUIRE(end.durationMeasured);
    CHECK(apply(app::SeekByCommand{10000}).revision == end.revision);
    CHECK(apply(app::SeekCommand{150000, item}).revision == end.revision);
    SECTION("clamping a seek to the same saved end does not discard confirmed EOF") {
        CHECK(apply(app::ResumeCommand{}).state == app::PlaybackState::Stopped);
    }
    SECTION("reopening the same source preserves its measured bound for late clock samples") {
        apply(app::SeekByCommand{-5});
        apply(app::ResumeCommand{});
        const auto reopened = player.eventContext();
        apply(app::BufferingStarted{reopened});
        apply(app::PlaybackStarted{
            reopened, time.now(), 89995, app::PlaybackSource{a, true}
        });
        const auto capped = progress(reopened, 90500);
        CHECK(capped.state == app::PlaybackState::Playing);
        CHECK(capped.positionMs == 90000);
        CHECK(capped.durationMs == 90000);
        CHECK(capped.durationMeasured);
        CHECK_FALSE(capped.atConfirmedEnd); /* Reaching the bound is not a drain notification. */
    }
    SECTION("a shorter seek landing cannot override an already measured end") {
        apply(app::SeekCommand{80000, item});
        apply(app::ResumeCommand{});
        const auto failed = apply(app::PlaybackEnded{
            player.eventContext(), app::DrainedSeekEnd{a, 80000, 80000}
        });
        CHECK(failed.state == app::PlaybackState::Failed);
        CHECK(failed.durationMeasured);
        CHECK(failed.durationMs == 90000);
    }
    SECTION("confirmed frames past the measured end fail and retry at that bound in either delivery order") {
        apply(app::SeekCommand{80000, item});
        apply(app::ResumeCommand{});
        const auto reopen = player.eventContext();
        apply(app::BufferingStarted{reopen});
        const app::PlaybackStarted started{reopen, time.now(), 80000};
        apply(started);
        time.advanceBy(11s);
        const app::PlaybackClockUpdated tick{reopen, clockAt(reopen, time.now(), 80000, 10001)};
        const auto                      pause = apply(app::PauseCommand{});
        REQUIRE(pause.pendingPauseRequest);
        if (GENERATE(false, true)) {
            CHECK(apply(tick).positionMs == pause.positionMs);
        }
        const app::OutputCheckpoint checkpoint{started, tick.clock};
        SECTION("drained") { apply(app::PlaybackEnded{reopen, app::DrainedOutput{tick.clock}}); }
        SECTION("released") {
            apply(app::PlaybackPaused{reopen, pause.pendingPauseRequest, {app::ReleasedOutput{checkpoint}}});
        }
        SECTION("failed") {
            apply(app::PlaybackFailed{
                reopen,
                {.error      = {.code        = domain::ErrorCode::AudioDeviceUnavailable,
                                .messageKey  = "test.device_lost",
                                .safeDetails = {}},
                  .checkpoint = checkpoint}
            });
        }
        const auto failed = player.snapshot();
        CHECK(failed.state == app::PlaybackState::Failed);
        REQUIRE(failed.error);
        CHECK(failed.error->messageKey == "player.conflicting_source_end");
        CHECK(failed.source == a);
        CHECK(failed.durationMs == 90000);
        CHECK(failed.durationMeasured);
        CHECK(failed.positionMs == 90000);
        CHECK_FALSE(failed.atConfirmedEnd);
        CHECK(apply(tick).revision == failed.revision);
        const auto retry = apply(app::PlayCommand{});
        CHECK(retry.state == app::PlaybackState::Resolving);
        CHECK(retry.positionMs == 90000);
        CHECK(retry.generation != reopen.generation);
    }
    SECTION("a drain after actual start cannot replace the same measured end either") {
        apply(app::SeekCommand{80000, item});
        apply(app::ResumeCommand{});
        const auto reopen = player.eventContext();
        apply(app::BufferingStarted{reopen});
        apply(app::PlaybackStarted{reopen, time.now(), 80000});
        const auto pause = apply(app::PauseCommand{});
        REQUIRE(pause.pendingPauseRequest);
        const auto               endMs = GENERATE(80000U, 95000U);
        const app::PlaybackEnded eof{
            reopen, app::DrainedOutput{clockAt(reopen, time.now(), 80000, 0), endMs}
        };
        const auto failed = GENERATE(false, true)
                                ? apply(eof)
                                : apply(app::PlaybackPaused{reopen, *pause.pendingPauseRequest, {eof.drain}});
        CHECK(failed.state == app::PlaybackState::Failed);
        CHECK(failed.durationMs == 90000);
        CHECK(failed.durationMeasured);
        CHECK(failed.source == a);
        CHECK_FALSE(failed.atConfirmedEnd);
    }
    SECTION("source A's observed end is not source B's duration") {
        apply(app::SwitchSourceCommand{item, b, app::SwitchStartMode::FromStart});
        const auto context = player.eventContext();
        const auto proof   = prepared(context, b, 0);
        const auto staged  = apply(proof);
        CHECK(staged.durationMs == 90000);
        const auto bound = apply(app::PlaybackStarted{context, time.now(), 0, proof.source, permit(staged)});
        REQUIRE(bound.source == b);
        CHECK_FALSE(bound.durationMs);
        CHECK_FALSE(bound.durationMeasured);
        REQUIRE(apply(app::SeekByCommand{120000}).positionMs == 120000);
        CHECK(apply(app::PlaybackEnded{
                        player.eventContext(), app::DrainedSeekEnd{b, 120000, 120000}
        })
                  .durationMs == 120000);
    }
}

TEST_CASE_METHOD(NavigationFixture, "a release after actual start preserves the new binding in either delivery order",
                 "[application][navigation]") {
    progress(open(), 30000);
    const bool switching = GENERATE(false, true);
    if (switching) {
        apply(app::SwitchSourceCommand{item, b, app::SwitchStartMode::FromStart});
    } else {
        apply(app::SeekCommand{5000, item});
    }
    const auto                 ctx   = player.eventContext();
    app::PlaybackStartEvidence proof = app::SeekLanding{5000};
    if (switching) {
        proof = permit(apply(prepared(ctx, b, 0)));
    }
    apply(app::OutputControlReady{ctx});
    const app::PlaybackSource  binding{switching ? b : a, true};
    const app::PlaybackStarted started{ctx, time.now(), switching ? 0U : 5005U, binding, proof};
    const auto                 pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest);
    const bool resume = GENERATE(false, true);
    if (resume) {
        apply(app::ResumeCommand{});
    }
    const app::PlaybackPaused release{
        ctx, *pause.pendingPauseRequest, {app::ReleasedOutput{checkpointAt(started, time.now(), 0)}}};
    if (GENERATE(false, true)) {
        apply(app::BufferingStarted{ctx});
        apply(started);
    } else if (!switching) {
        /* Remember the physical start, but do not announce playback before buffering is ready. */
        const auto before = player.snapshot();
        CHECK(apply(started).revision == before.revision);
        CHECK(player.snapshot().state == app::PlaybackState::Seeking);
    }
    const auto before  = player.snapshot();
    const auto settled = apply(release);
    CHECK(settled.revision == before.revision + 1);
    CHECK(settled.state == (resume ? app::PlaybackState::Resolving : app::PlaybackState::Paused));
    CHECK(settled.source == binding.id);
    CHECK(settled.positionMs == started.startPositionMs);
    CHECK_FALSE(settled.pendingSourceSwitch);
    CHECK(settled.session.has_value() == resume);
    CHECK(settled.session != ctx.session);
    CHECK(ctx.cancellation.isCancelled());
    CHECK_FALSE(settled.pendingPauseRequest);
    CHECK(apply(app::BufferingStarted{ctx}).revision == settled.revision);
    CHECK(apply(started).revision == settled.revision);
    CHECK(apply(release).revision == settled.revision);
    if (!resume) {
        CHECK(apply(app::ResumeCommand{}).state == app::PlaybackState::Resolving);
    }
}

TEST_CASE_METHOD(NavigationFixture, "failure after a switched output starts retries the source that actually played",
                 "[application][navigation]") {
    progress(open(), 30000);
    apply(app::SwitchSourceCommand{item, b, app::SwitchStartMode::FromStart});
    const auto                 ctx   = player.eventContext();
    const auto                 grant = permit(apply(prepared(ctx, b, 0)));
    const app::PlaybackStarted started{
        ctx, time.now(), 0, app::PlaybackSource{b, true},
           grant
    };
    apply(app::OutputControlReady{ctx});
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest);
    if (GENERATE(false, true)) {
        apply(started);
    }
    const app::PlaybackFailure failure{
        .error          = {.code        = domain::ErrorCode::DecodeFailed,
                           .messageKey  = "test.truncated",
                           .source      = b,
                           .safeDetails = {}},
        .sourceSeekable = false,
        .checkpoint     = checkpointAt(started, time.now(), 0)
    };
    const app::PlaybackFailed fatal{ctx, failure};
    const app::PlaybackPaused receipt{ctx, *pause.pendingPauseRequest, {failure}};
    const auto                before   = player.snapshot();
    auto                      invalid  = failure;
    invalid.checkpoint->start.evidence = app::SourceSwitchPermit{domain::Uuid::randomV4()};
    REQUIRE_FALSE(player.handle(app::PlaybackFailed{ctx, invalid}));
    REQUIRE_FALSE(player.handle(app::PlaybackPaused{ctx, *pause.pendingPauseRequest, {invalid}}));
    CHECK(player.snapshot().pendingPauseRequest == before.pendingPauseRequest);
    CHECK(player.snapshot().revision == before.revision);
    const auto failed = GENERATE(false, true) ? apply(fatal) : apply(receipt);
    CHECK(failed.state == app::PlaybackState::Failed);
    CHECK(failed.intent == app::PlaybackIntent::Pause);
    CHECK(failed.revision == before.revision + 1);
    CHECK(failed.source == b);
    CHECK(failed.positionMs == 0);
    REQUIRE(failed.error);
    CHECK(failed.error->messageKey == "test.truncated");
    CHECK(apply(receipt).revision == failed.revision);
    CHECK(apply(fatal).revision == failed.revision);
    const auto retry = apply(app::PlayCommand{});
    CHECK(retry.source == b);
    CHECK(retry.positionMs == 0);
    const auto reopening = apply(app::BufferingStarted{player.eventContext()});
    CHECK_FALSE(reopening.canSeek);
    CHECK(apply(started).revision == reopening.revision);
}

TEST_CASE_METHOD(NavigationFixture, "teardown cannot substitute an unverified start or rewind an installed anchor",
                 "[application][navigation]") {
    const auto old = open();
    apply(app::SwitchSourceCommand{item, b, app::SwitchStartMode::FromStart});
    const auto                 ctx   = player.eventContext();
    const auto                 grant = permit(apply(prepared(ctx, b, 0)));
    const app::PlaybackStarted started{
        ctx, time.now(), 0, app::PlaybackSource{b, true},
           grant
    };
    audio::AudioClock clock{ctx.session, ctx.generation, 1000, started.startPositionMs, time.now()};
    REQUIRE(clock.setRunning(true, time.now()));
    apply(app::OutputControlReady{ctx});
    auto invalid = started;
    SECTION("a start from another operation cannot complete the receipt") { invalid.context = old; }
    SECTION("a start was stamped in the future") { invalid.startedAt += 1ms; }
    SECTION("the permit was not issued for this candidate") {
        invalid.evidence = app::SourceSwitchPermit{domain::Uuid::randomV4()};
    }
    SECTION("even an already installed anchor must match all copied fields") {
        apply(started);
        time.advanceBy(500ms);
        REQUIRE(clock.observe({ctx.session, ctx.generation, 500, {}, time.now()}));
        REQUIRE(apply(app::PlaybackClockUpdated{ctx, clock.snapshot()}).positionMs == 500);
        REQUIRE(clock.snapshot().confirmedPositionMs == 0);
        invalid.source = app::PlaybackSource{a, true};
    }
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest);
    REQUIRE_FALSE(player.handle(app::PlaybackPaused{
        ctx, *pause.pendingPauseRequest, {app::ReleasedOutput{checkpointAt(invalid, time.now(), 0)}}}));
    CHECK(player.snapshot().revision == pause.revision);
    CHECK(player.snapshot().pendingPauseRequest == pause.pendingPauseRequest);
    const auto released = apply(app::PlaybackPaused{
        ctx, pause.pendingPauseRequest, {app::ReleasedOutput{app::OutputCheckpoint{started, clock.snapshot()}}}});
    CHECK(released.source == b);
    CHECK(released.positionMs == (pause.source == b ? 500U : 0U));
    CHECK_FALSE(released.session);
}

TEST_CASE_METHOD(NavigationFixture, "release while resuming rebuilds the requested navigation, not the old pipeline",
                 "[application][navigation]") {
    progress(open(), 30000);
    const bool switching = GENERATE(false, true);
    if (switching) {
        apply(app::SwitchSourceCommand{item, b, app::SwitchStartMode::FromCurrentPosition});
    } else {
        apply(app::SeekCommand{60000, item});
    }
    const auto                             old = player.eventContext();
    std::optional<app::SourceSwitchPermit> oldPermit;
    if (switching) {
        oldPermit = permit(apply(prepared(old, b, 30000)));
    }
    apply(app::OutputControlReady{old});
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest);
    const app::PlaybackPaused release{old, *pause.pendingPauseRequest, {app::ReleasedOutput{}}};
    if (GENERATE(false, true)) {
        const auto held = apply(release);
        REQUIRE_FALSE(held.session);
        REQUIRE(held.state == app::PlaybackState::Paused);
        CHECK(held.positionMs == (switching ? 30000 : 60000));
        if (switching) {
            REQUIRE(held.pendingSourceSwitch);
            CHECK_FALSE(held.pendingSourceSwitch->verified);
        }
        CHECK(apply(app::OutputControlReady{old}).revision == held.revision);
        apply(app::ResumeCommand{});
    } else {
        apply(app::ResumeCommand{});
        if (GENERATE(false, true)) {
            /* The device was lost before this resume reached the audio owner. */
            const app::DeviceInterruption interrupted{1, pause.resumeEpoch};
            apply(app::PlaybackPaused{
                old, std::nullopt, {app::ReleasedOutput{}, interrupted}
            });
        } else {
            apply(release);
        }
    }
    const auto restarting = player.snapshot();
    CHECK(restarting.session != old.session);
    CHECK(old.cancellation.isCancelled());
    CHECK(restarting.intent == app::PlaybackIntent::Play);
    const auto next = player.eventContext();
    if (switching) {
        REQUIRE(restarting.state == app::PlaybackState::Switching);
        REQUIRE(restarting.pendingSourceSwitch);
        CHECK_FALSE(restarting.pendingSourceSwitch->verified);
        CHECK(restarting.pendingSourceSwitch->targetPositionMs == 30000);
        const auto proof  = prepared(next, b, 30000);
        const auto staged = apply(proof);
        REQUIRE_FALSE(player.handle(app::PlaybackStarted{next, time.now(), 30000, proof.source, *oldPermit}));
        CHECK(apply(app::PlaybackStarted{next, time.now(), 30000, proof.source, permit(staged)}).source == b);
    } else {
        CHECK(restarting.state == app::PlaybackState::Seeking);
        CHECK(restarting.positionMs == 60000);
        apply(app::BufferingStarted{next});
        CHECK(apply(app::PlaybackStarted{
                        next, time.now(), 60005, app::PlaybackSource{a, true},
                           app::SeekLanding{60000}
        })
                  .positionMs == 60005);
    }
    CHECK(player.snapshot().state == app::PlaybackState::Playing);
}

TEST_CASE_METHOD(NavigationFixture, "a suspended switch retains no authority over a subsequent command",
                 "[application][navigation]") {
    progress(open(), 30000);
    apply(app::SwitchSourceCommand{item, b, app::SwitchStartMode::FromCurrentPosition});
    const auto                 old   = player.eventContext();
    const auto                 proof = prepared(old, b, 30000);
    const app::PlaybackStarted stale{old, time.now(), 30000, proof.source, permit(apply(proof))};
    apply(app::OutputControlReady{old});
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest);
    const auto suspended = apply(app::PlaybackPaused{old, *pause.pendingPauseRequest, {app::ReleasedOutput{}}});
    REQUIRE(suspended.pendingSourceSwitch);
    SECTION("stop cancels the selection") {
        REQUIRE_FALSE(apply(app::StopCommand{}).pendingSourceSwitch);
        CHECK(apply(app::PlayCommand{}).state == app::PlaybackState::Resolving);
        CHECK(player.snapshot().positionMs == 0);
    }
    SECTION("loading another item clears the old target") {
        const auto replacement = domain::QueueItemId{domain::Uuid::randomV4()};
        const auto loaded      = apply(app::LoadCommand{
            {replacement, track, 50000, app::PlaybackSource{c, true}},
            true
        });
        CHECK(loaded.currentItem == replacement);
        CHECK_FALSE(loaded.pendingSourceSwitch);
        CHECK(loaded.source == c);
    }
    SECTION("selecting C requires C's own preparation") {
        const auto retry = apply(app::SwitchSourceCommand{item, c, app::SwitchStartMode::FromCurrentPosition});
        REQUIRE(retry.pendingSourceSwitch);
        CHECK(retry.pendingSourceSwitch->target == c);
        CHECK_FALSE(retry.pendingSourceSwitch->verified);
    }
    const auto revision = player.snapshot().revision;
    CHECK(apply(stale).revision == revision);
    CHECK(apply(app::OutputControlReady{old}).revision == revision);
}

TEST_CASE_METHOD(NavigationFixture, "a switched anchor beyond catalog metadata is never moved backwards",
                 "[application][navigation]") {
    const auto original = open(90000);
    apply(app::PauseCommand{});
    REQUIRE(apply(app::PlaybackEnded{
                      original, app::DrainedOutput{clockAt(original, time.now(), 0, 91000), 91000}
    })
                .durationMs == 91000);
    apply(app::SeekCommand{90500, item});
    apply(app::SwitchSourceCommand{item, b, app::SwitchStartMode::FromCurrentPosition});
    const auto next   = player.eventContext();
    const auto grant  = apply(prepared(next, b, 90500));
    const auto active = apply(app::PlaybackStarted{
        next, time.now(), 90500, app::PlaybackSource{b, true},
           permit(grant)
    });
    CHECK(active.source == b);
    CHECK(active.positionMs == 90500);
    CHECK_FALSE(active.durationMs); /* No duration is known for B; neither A's end nor the disproven hint applies. */
    REQUIRE(active.pendingPauseRequest);
    apply(app::PlaybackPaused{next, *active.pendingPauseRequest, {app::RetainedOutput{}}});
    apply(app::ResumeCommand{});
    REQUIRE(progress(next, 90600).positionMs == 90600);
    const auto another = apply(app::SwitchSourceCommand{item, c, app::SwitchStartMode::FromCurrentPosition});
    REQUIRE(another.pendingSourceSwitch);
    CHECK(another.pendingSourceSwitch->targetPositionMs == 90600);
}

TEST_CASE_METHOD(NavigationFixture, "a clock passing the catalog hint carries its real position to the next source",
                 "[application][navigation]") {
    const auto old = open(90000);
    progress(old, 89995);
    apply(app::SwitchSourceCommand{item, b, app::SwitchStartMode::FromCurrentPosition});
    const auto next  = player.eventContext();
    const auto proof = prepared(next, b, 89995);
    const auto grant = permit(apply(proof));
    REQUIRE(apply(app::PlaybackStarted{next, time.now(), 89995, proof.source, grant}).durationMs == 90000);
    CHECK(progress(old, 100000).durationMs == 90000); /* A stale sample cannot discard B's hint. */
    const auto later = progress(next, 90500);
    CHECK_FALSE(later.durationMs);
    CHECK_FALSE(later.durationMeasured);
    CHECK(later.positionMs == 90500);
    const auto switching = apply(app::SwitchSourceCommand{item, c, app::SwitchStartMode::FromCurrentPosition});
    REQUIRE(switching.pendingSourceSwitch);
    CHECK(switching.pendingSourceSwitch->targetPositionMs == 90500);
}

TEST_CASE_METHOD(NavigationFixture, "a candidate's confirmed end is independent of the committed source's end",
                 "[application][navigation]") {
    open(std::nullopt);
    REQUIRE(pauseAtEnd(90000).durationMs == 90000);
    apply(app::SeekByCommand{-10});
    apply(app::SwitchSourceCommand{item, b, app::SwitchStartMode::FromCurrentPosition});
    const auto next  = player.eventContext();
    const auto grant = apply(prepared(next, b, 89990));
    REQUIRE(grant.durationMs == 90000);
    const auto end = apply(app::PlaybackEnded{
        next, app::DrainedSeekEnd{b, 89990, 89990, app::SwitchDrainConfirmation{permit(grant), time.now()}}
    });
    REQUIRE(end.state == app::PlaybackState::Paused);
    CHECK(end.source == b);
    CHECK(end.durationMs == 89990);
    CHECK(end.positionMs == 89990);
}

TEST_CASE_METHOD(NavigationFixture, "only a current source-bound seek to the actual end can complete without a frame",
                 "[application][navigation]") {
    const auto old = open();
    progress(old, 30000);
    apply(app::SeekCommand{90000, item});
    const auto          seek = player.eventContext();
    app::DrainedSeekEnd report{a, 90000, 90000};
    SECTION("stale report after retargeting the seek") {
        const auto next = apply(app::SeekCommand{60000, item});
        CHECK(apply(app::PlaybackEnded{seek, report}).revision == next.revision);
        CHECK(player.snapshot().state == app::PlaybackState::Seeking);
        return;
    }
    SECTION("different source") { report.source = b; }
    SECTION("different target") { report.targetPositionMs = 60000; }
    SECTION("stream ended before the requested position") { report.endPositionMs = 60000; }
    const auto failed = apply(app::PlaybackEnded{player.eventContext(), report});
    REQUIRE(failed.state == app::PlaybackState::Failed);
    REQUIRE(failed.error);
    CHECK(failed.error->code == domain::ErrorCode::DecodeFailed);
    CHECK(failed.positionMs == 30000);
    CHECK(failed.source == a);
}

TEST_CASE_METHOD(NavigationFixture, "a reported nonseekable source stays nonseekable on retry",
                 "[application][navigation]") {
    const auto original = open();
    progress(original, 30000);
    apply(app::SeekCommand{60000, item});
    const auto seek = player.eventContext();
    apply(app::BufferingStarted{seek});
    app::PlaybackFailed event{seek,
                              {.error = {.code        = domain::ErrorCode::Unsupported,
                                         .messageKey  = "test.seek_unsupported",
                                         .source      = a,
                                         .operation   = seek.operation,
                                         .safeDetails = {}}}};
    event.failure.sourceSeekable = GENERATE(std::optional<bool>{false}, std::optional<bool>{});
    const auto failed            = apply(event);
    REQUIRE(failed.state == app::PlaybackState::Failed);
    CHECK(failed.positionMs == 30000);
    apply(app::PlayCommand{});
    const auto retry = player.eventContext();
    CHECK_FALSE(apply(app::BufferingStarted{retry}).canSeek);
    REQUIRE_FALSE(player.handle(app::SeekCommand{60000, item}));
    SECTION("no new capability in the output binding") {
        CHECK_FALSE(apply(app::PlaybackStarted{retry, time.now(), 0}).canSeek);
        CHECK_FALSE(player.handle(app::SeekByCommand{10000}));
    }
    SECTION("only a fresh binding can re-enable seeking") {
        const auto playing = apply(app::PlaybackStarted{
            retry, time.now(), 0, app::PlaybackSource{a, true}
        });
        REQUIRE(playing.canSeek);
        CHECK(apply(event).revision == playing.revision); /* The old failure cannot revoke it again. */
        CHECK(apply(app::SeekByCommand{10000}).state == app::PlaybackState::Seeking);
    }
}

TEST_CASE_METHOD(NavigationFixture, "unrelated failures do not revoke the committed source's seek capability",
                 "[application][navigation]") {
    open();
    apply(app::SeekCommand{60000, item});
    const auto          seek = player.eventContext();
    app::PlaybackFailed event{seek,
                              {.error = {.code        = domain::ErrorCode::Unsupported,
                                         .messageKey  = "test.unsupported",
                                         .source      = a,
                                         .safeDetails = {}}}};
    SECTION("the decoder explicitly confirms the source is still seekable") { event.failure.sourceSeekable = true; }
    SECTION("non-capability error on the same source") { event.failure.error.code = domain::ErrorCode::DecodeFailed; }
    SECTION("capability loss is not for this source") {
        event.failure.error.source   = b;
        event.failure.sourceSeekable = false;
    }
    SECTION("unsupported but no source is identified") { event.failure.error.source.reset(); }
    SECTION("even a same-ID switch candidate is not the committed binding") {
        apply(app::PlaybackPaused{
            seek, std::nullopt, {app::RetainedOutput{}, app::DeviceInterruption{1, player.snapshot().resumeEpoch}}
        });
        apply(app::SwitchSourceCommand{item, a, app::SwitchStartMode::FromStart});
        event.context                = player.eventContext();
        event.failure.sourceSeekable = false;
    }
    REQUIRE(apply(event).state == app::PlaybackState::Failed);
    apply(app::PlayCommand{});
    CHECK(apply(app::BufferingStarted{player.eventContext()}).canSeek);
}

TEST_CASE_METHOD(NavigationFixture, "a seek landing must confirm the bounded target on the actual source",
                 "[application][navigation]") {
    const auto old = open();
    progress(old, 30000);
    REQUIRE(apply(app::SeekByCommand{80000}).positionMs == 90000);
    const auto current = player.eventContext();
    apply(app::BufferingStarted{current});
    app::PlaybackStarted landing{
        current, time.now(), 90005, app::PlaybackSource{a, true},
           app::SeekLanding{90000}
    };
    SECTION("the first playable frame can disprove an unmeasured catalog end") {
        const auto accepted = apply(landing);
        CHECK(accepted.state == app::PlaybackState::Playing);
        CHECK(accepted.positionMs == 90005);
        CHECK_FALSE(accepted.durationMs);
        return;
    }
    SECTION("a matching number alone is not a decoder seek result") {
        landing.startPositionMs = 90000;
        landing.evidence        = std::monostate{};
    }
    SECTION("the decoder landed a different request") { landing.evidence = app::SeekLanding{80000}; }
    SECTION("the output is not source-bound") { landing.source.reset(); }
    SECTION("the output is bound to a different source") { landing.source->id = b; }
    SECTION("the decoder did not discard pre-target frames") { landing.startPositionMs = 0; }
    const auto failed = apply(landing);
    REQUIRE(failed.state == app::PlaybackState::Failed);
    REQUIRE(failed.error);
    CHECK(failed.error->code == domain::ErrorCode::DecodeFailed);
    CHECK(failed.source == a);
    CHECK(failed.positionMs == 30000);
}

TEST_CASE_METHOD(NavigationFixture, "a released pause saves a position without demanding a live seek on resume",
                 "[application][navigation]") {
    const auto old = open();
    progress(old, 30000);
    apply(app::SeekCommand{60000, item});
    const auto seek = player.eventContext();
    apply(app::BufferingStarted{seek});
    apply(app::OutputControlReady{seek});
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest);
    const auto released = apply(app::PlaybackPaused{seek, *pause.pendingPauseRequest, {app::ReleasedOutput{}}});
    CHECK_FALSE(released.session);
    CHECK(released.positionMs == 60000); /* The unfinished drag survives unless explicitly superseded below. */
    CHECK(apply(app::SeekCommand{10000, item}).positionMs == 10000);
    CHECK(apply(app::ResumeCommand{}).positionMs == 10000);
    const auto next      = player.eventContext();
    const auto buffering = apply(app::BufferingStarted{next});
    CHECK(apply(app::PlaybackStarted{
                    seek, time.now(), 60005, app::PlaybackSource{a, true},
                       app::SeekLanding{60000}
    })
              .revision == buffering.revision);
    const auto reopened = apply(app::PlaybackStarted{
        next, time.now(), 0, app::PlaybackSource{a, false}
    });
    CHECK(reopened.state == app::PlaybackState::Playing);
    CHECK_FALSE(reopened.canSeek);
    CHECK(reopened.positionMs == 0);
    CHECK(progress(next, 100).positionMs == 100);
}

TEST_CASE_METHOD(NavigationFixture, "failed or superseded candidates never replace the committed source",
                 "[application][navigation]") {
    const auto old = open();
    progress(old, 30000);
    apply(app::SwitchSourceCommand{item, b, app::SwitchStartMode::FromCurrentPosition});
    const auto rejected  = player.eventContext();
    const auto oldPermit = permit(apply(prepared(rejected, b, 30000)));
    apply(app::SwitchSourceCommand{item, c, app::SwitchStartMode::FromCurrentPosition});
    const auto current = player.eventContext();
    const auto before  = player.snapshot();
    CHECK(apply(prepared(rejected, b, 30000)).revision == before.revision);
    CHECK(apply(app::PlaybackStarted{
                    rejected, time.now(), 30000, app::PlaybackSource{b, true},
                       oldPermit
    })
              .revision == before.revision);
    auto proof = prepared(current, c, 30000);
    SECTION("different source") { proof.source.id = b; }
    SECTION("different track") { proof.track = domain::TrackId{domain::Uuid::randomV4()}; }
    SECTION("cannot seek") { proof.source.seekable = false; }
    SECTION("no timeline verification") { proof.timelineAligned = false; }
    SECTION("would silently start from zero") { proof.startPositionMs = 0; }
    SECTION("actual start differs after validation") {
        const auto grant = permit(apply(proof));
        apply(app::PlaybackStarted{current, time.now(), 0, proof.source, grant});
    }
    SECTION("actual start has no source binding") {
        const auto grant = permit(apply(proof));
        apply(app::PlaybackStarted{current, time.now(), 30000, std::nullopt, grant});
    }
    SECTION("actual output source differs from the validated source") {
        const auto verified = apply(proof);
        REQUIRE_FALSE(player.handle(app::PlaybackStarted{current, time.now(), 30000, proof.source, oldPermit}));
        REQUIRE(player.snapshot().revision == verified.revision);
        apply(app::PlaybackStarted{
            current, time.now(), 30000, app::PlaybackSource{b, true},
               permit(verified)
        });
    }
    if (player.snapshot().state != app::PlaybackState::Failed) {
        apply(proof);
    }
    const auto failed = player.snapshot();
    REQUIRE(failed.state == app::PlaybackState::Failed);
    REQUIRE(failed.error);
    CHECK(failed.error->code == domain::ErrorCode::ResolveFailed);
    CHECK(failed.source == a);
    CHECK(failed.positionMs == 30000);
    CHECK_FALSE(failed.pendingSourceSwitch);
    CHECK(current.cancellation.isCancelled());
    CHECK(progress(current, 0).revision == failed.revision);
}

TEST_CASE_METHOD(NavigationFixture, "rapid slider releases retain only the final generation",
                 "[application][navigation]") {
    open();
    apply(app::PauseCommand{});
    apply(app::SeekCommand{20000, item});
    const auto first = player.eventContext();
    const auto last  = apply(app::SeekCommand{5000, item});
    CHECK(last.intent == app::PlaybackIntent::Pause);
    const auto current = player.eventContext();
    REQUIRE(first.cancellation.isCancelled());
    CHECK(apply(app::BufferingStarted{first}).revision == last.revision);
    CHECK(apply(app::PlaybackStarted{first, time.now(), 20000}).revision == last.revision);
    apply(app::BufferingStarted{current});
    const auto ready = apply(app::PlaybackStarted{
        current, time.now(), 5005, app::PlaybackSource{a, true},
           app::SeekLanding{5000}
    });
    CHECK(ready.state == app::PlaybackState::Paused);
    CHECK(ready.positionMs == 5005);
}

TEST_CASE_METHOD(NavigationFixture, "switch retry uses confirmed position rather than an unsuccessful seek",
                 "[application][navigation]") {
    const auto old = open();
    progress(old, 8000);
    REQUIRE(apply(app::SeekCommand{30000, item}).positionMs == 30000);
    const auto failed = apply(app::PlaybackFailed{
        player.eventContext(),
        {.error = {.code = domain::ErrorCode::DecodeFailed, .messageKey = "test.decode_failed", .safeDetails = {}}}});
    CHECK(failed.positionMs == 8000);
    const auto switchAttempt = apply(app::SwitchSourceCommand{item, b, app::SwitchStartMode::FromCurrentPosition});
    REQUIRE(switchAttempt.pendingSourceSwitch);
    CHECK(switchAttempt.pendingSourceSwitch->targetPositionMs == 8000);
    CHECK(switchAttempt.intent == app::PlaybackIntent::Play);
    const auto current  = player.eventContext();
    const auto verified = apply(prepared(current, b, 8000));
    CHECK(verified.source == a);
    SECTION("stop invalidates the staged candidate") { apply(app::StopCommand{}); }
    SECTION("releasing an unconfirmed pipeline keeps the original source") {
        apply(app::PlaybackPaused{
            current, std::nullopt, {app::ReleasedOutput{}, app::DeviceInterruption{1, player.snapshot().resumeEpoch}}
        });
    }
    const auto discarded = player.snapshot();
    CHECK_FALSE(discarded.pendingSourceSwitch);
    CHECK(discarded.source == a);
    CHECK(apply(app::PlaybackStarted{
                    current, time.now(), 8000, app::PlaybackSource{b, true},
                       permit(verified)
    })
              .revision == discarded.revision);
}
TEST_CASE_METHOD(NavigationFixture, "SELECT-03 exact variant participates in navigation identity and output proof",
                 "[application][navigation]") {
    open();
    const domain::VariantId        x{domain::Uuid::randomV4()}, y{domain::Uuid::randomV4()};
    const app::SwitchSourceCommand first{item, a, app::SwitchStartMode::FromStart, x};
    const auto                     selecting = apply(first);
    const auto                     stale     = player.eventContext();
    auto                           old       = prepared(stale, a, 0);
    old.source.edition                       = {.variant = x, .extent = domain::MediaExtent::FullTrack};
    const auto oldPermit                     = permit(apply(old));
    CHECK(apply(first).generation == selecting.generation);
    const auto next = apply(app::SwitchSourceCommand{item, a, app::SwitchStartMode::FromStart, y});
    REQUIRE(next.generation > selecting.generation);
    REQUIRE(next.pendingSourceSwitch->exactVariant == y);
    CHECK(apply(old).revision == next.revision);
    CHECK(apply(app::PlaybackStarted{stale, time.now(), 0, old.source, oldPermit}).revision == next.revision);
    auto proof           = prepared(player.eventContext(), a, 0);
    proof.source.edition = {.variant = y, .extent = domain::MediaExtent::FullTrack};
    SECTION("supplied preview cannot satisfy the locked full variant") {
        proof.source.edition.extent = domain::MediaExtent::Preview;
        CHECK(apply(proof).state == app::PlaybackState::Failed);
    }
    SECTION("prepare cannot authorize the other variant") {
        proof.source.edition.variant = x;
        CHECK(apply(proof).state == app::PlaybackState::Failed);
    }
    SECTION("actual binding is published only after matching start") {
        const auto ready = apply(proof);
        REQUIRE(ready.activeBinding);
        CHECK_FALSE(ready.activeBinding->edition.variant);
        const auto binding = apply(app::PlaybackStarted{proof.context, time.now(), 0, proof.source, permit(ready)});
        CHECK(binding.activeBinding == proof.source);
    }
    SECTION("matching permit cannot substitute other media") {
        const auto grant = permit(apply(proof));
        CHECK(apply(app::PlaybackStarted{proof.context, time.now(), 0, old.source, grant}).state ==
              app::PlaybackState::Failed);
    }
}

TEST_CASE_METHOD(NavigationFixture, "SELECT-04 full recording does not inherit same-source preview end",
                 "[application][navigation]") {
    const domain::VariantId id{domain::Uuid::randomV4()};
    app::PlaybackSource     preview{
        a, true, {id, domain::MediaExtent::Preview}
    };
    preview.edition.previewEndMs = 30000;
    apply(app::LoadCommand{
        {item, track, 180000, preview},
        true
    });
    const auto first = player.eventContext();
    apply(app::BufferingStarted{first});
    apply(atPreviewFrame(first, preview));
    apply(app::PauseCommand{});
    apply(app::SeekCommand{30000, item});
    const auto end = apply(app::PlaybackEnded{
        player.eventContext(), app::DrainedSeekEnd{a, 30000, 30000, std::nullopt, preview.edition}
    });
    REQUIRE(end.durationMeasured);
    REQUIRE(end.durationMs == 30000);
    apply(app::SwitchSourceCommand{item, a, app::SwitchStartMode::FromStart, id});
    const auto ctx      = player.eventContext();
    auto       full     = prepared(ctx, a, 0);
    full.source.edition = {id, domain::MediaExtent::FullTrack};
    const auto grant    = permit(apply(full));
    const auto started  = apply(app::PlaybackStarted{ctx, time.now(), 0, full.source, grant});
    REQUIRE(started.activeBinding == full.source);
    CHECK_FALSE(started.durationMeasured);
    CHECK_FALSE(started.atConfirmedEnd);
    time.advanceBy(180s);
    const auto finished = apply(app::PlaybackEnded{
        ctx, app::DrainedOutput{clockAt(ctx, time.now(), 0, 180000), 180000}
    });
    CHECK(finished.state == app::PlaybackState::Paused);
    CHECK(finished.durationMeasured);
    CHECK(finished.durationMs == 180000);
}

TEST_CASE_METHOD(NavigationFixture, "only the verified media revision keeps its measured EOF",
                 "[application][navigation]") {
    const domain::VariantId      variant{domain::Uuid::randomV4()};
    const domain::MediaVersionId version{domain::Uuid::randomV4()};
    app::PlaybackSource          binding{
        a, true, {variant, domain::MediaExtent::FullTrack, version}
    };
    apply(app::LoadCommand{
        {item, track, std::nullopt, binding},
        true, variant
    });
    auto ctx = player.eventContext();
    apply(app::BufferingStarted{ctx});
    apply(app::PlaybackStarted{ctx, time.now(), 0, binding});
    apply(app::PauseCommand{});
    apply(app::SeekCommand{30000, item});
    REQUIRE(apply(app::PlaybackEnded{
                      player.eventContext(), app::DrainedSeekEnd{a, 30000, 30000, std::nullopt, binding.edition}
    })
                .durationMeasured);
    apply(app::SwitchSourceCommand{item, a, app::SwitchStartMode::FromStart, variant});
    ctx                = player.eventContext();
    auto proof         = prepared(ctx, a, 0);
    proof.source       = binding;
    const bool changed = GENERATE(false, true);
    if (changed)
        proof.source.edition.version = domain::MediaVersionId{domain::Uuid::randomV4()};
    proof.source.seekable = false;
    const auto grant      = permit(apply(proof));
    const auto committed  = apply(app::PlaybackStarted{ctx, time.now(), 0, proof.source, grant});
    CHECK(committed.durationMeasured == !changed);
    CHECK(committed.durationMs.has_value() == !changed);
}

TEST_CASE_METHOD(NavigationFixture, "exact initial load rejects substitution without replacing the playing item",
                 "[application][navigation]") {
    open();
    const auto              initial = player.snapshot();
    const domain::VariantId id{domain::Uuid::randomV4()};
    app::PlaybackSource     binding{
        b, true, {id, domain::MediaExtent::Preview}
    };
    REQUIRE_FALSE(player.handle(app::LoadCommand{
        {item, track, 180000, binding},
        true, id
    }));
    CHECK(player.snapshot().revision == initial.revision);
    binding.edition.extent = domain::MediaExtent::FullTrack;
    apply(app::LoadCommand{
        {item, track, 180000, binding},
        true, id
    });
    const auto ctx = player.eventContext();
    apply(app::BufferingStarted{ctx});
    REQUIRE_FALSE(player.handle(app::PlaybackStarted{ctx, time.now(), 0}));
    CHECK_FALSE(player.snapshot().activeBinding);
    CHECK(apply(app::PlaybackStarted{ctx, time.now(), 0, binding}).activeBinding == binding);
}

TEST_CASE_METHOD(NavigationFixture, "source-only resolution enriches metadata but confirmed output cannot substitute",
                 "[application][navigation]") {
    const domain::VariantId x{domain::Uuid::randomV4()};
    app::PlaybackSource     full{
        a, true, {x, domain::MediaExtent::FullTrack},
          domain::MediaQuality::Lossless
    };
    apply(app::LoadCommand{
        {item, track, 180000, app::PlaybackSource{a, true}},
        true
    });
    const auto ctx = player.eventContext();
    apply(app::BufferingStarted{ctx});
    SECTION("direct confirmed start") {
        CHECK(apply(app::PlaybackStarted{ctx, time.now(), 0, full}).activeBinding == full);
    }
    SECTION("resolution is not a committed start") {
        auto other = full;
        other.id   = b;
        REQUIRE_FALSE(player.handle(app::SourceResolved{ctx, other}));
        CHECK_FALSE(apply(app::SourceResolved{ctx, full}).activeBinding);
        auto wrong            = full;
        wrong.edition.variant = domain::VariantId{domain::Uuid::randomV4()};
        REQUIRE_FALSE(player.handle(app::PlaybackStarted{ctx, time.now(), 0, wrong}));
        CHECK(apply(app::PlaybackStarted{ctx, time.now(), 0, full}).activeBinding == full);
    }
    SECTION("stop and play rechecks the selected source not its old preview edition") {
        auto preview           = full;
        preview.edition.extent = domain::MediaExtent::Preview;
        CHECK(apply(app::PlaybackStarted{ctx, time.now(), 0, preview}).activeBinding == preview);
        apply(app::StopCommand{});
        apply(app::PlayCommand{});
        auto next = player.eventContext();
        apply(app::SourceResolved{next, full});
        apply(app::BufferingStarted{next});
        CHECK(apply(app::PlaybackStarted{next, time.now(), 0, full}).activeBinding == full);
    }
}

TEST_CASE_METHOD(NavigationFixture, "a preview never borrows the catalog duration for seek",
                 "[application][navigation]") {
    app::PlaybackSource clip{
        a, true, {std::nullopt, domain::MediaExtent::Preview}
    };
    const bool known = GENERATE(false, true);
    if (known)
        clip.edition.previewEndMs = 30000;
    auto loaded = apply(app::LoadCommand{
        {item, track, 180000, clip},
        true
    });
    REQUIRE(loaded.durationMs == clip.edition.previewEndMs);
    auto ctx = player.eventContext();
    apply(app::BufferingStarted{ctx});
    auto playing = apply(known ? atPreviewFrame(ctx, clip) : app::PlaybackStarted{ctx, time.now(), 0, clip});
    CHECK(playing.canSeek == known);
    if (known) {
        CHECK(apply(app::SeekCommand{120000, item}).positionMs == 30000);
    } else {
        CHECK_FALSE(player.handle(app::SeekCommand{120000, item}));
    }
}

TEST_CASE_METHOD(NavigationFixture, "locked variant stays locked when replay rechecks entitlements",
                 "[application][navigation]") {
    const domain::VariantId x{domain::Uuid::randomV4()};
    app::PlaybackSource     full{
        a, true, {x, domain::MediaExtent::FullTrack}
    };
    apply(app::LoadCommand{
        {item, track, 180000, app::PlaybackSource{a, true}},
        true, x
    });
    auto ctx = player.eventContext();
    apply(app::SourceResolved{ctx, full});
    apply(app::BufferingStarted{ctx});
    apply(app::PlaybackStarted{ctx, time.now(), 0, full});
    apply(app::StopCommand{});
    apply(app::PlayCommand{});
    auto replay           = player.eventContext();
    auto wrong            = full;
    wrong.edition.variant = domain::VariantId{domain::Uuid::randomV4()};
    REQUIRE_FALSE(player.handle(app::SourceResolved{replay, wrong}));
    REQUIRE_FALSE(player.handle(app::PlaybackStarted{replay, time.now(), 0, wrong}));
    apply(app::SourceResolved{replay, full});
    apply(app::BufferingStarted{replay});
    CHECK(apply(app::PlaybackStarted{replay, time.now(), 0, full}).activeBinding == full);
}

TEST_CASE_METHOD(NavigationFixture, "an exact load rejects known conflicts but resolves incomplete catalog hints",
                 "[application][navigation][binding]") {
    const domain::VariantId x{domain::Uuid::randomV4()}, y{domain::Uuid::randomV4()};
    app::PlaybackSource     hint{
        a, true, {x, domain::MediaExtent::Unknown}
    };
    const app::PlaybackSource full{
        a, true, {x, domain::MediaExtent::FullTrack, domain::MediaVersionId{domain::Uuid::randomV4()}}
    };
    SECTION("known variant, unknown extent") {}
    SECTION("known extent, no variant key yet") { hint.edition = {.extent = domain::MediaExtent::FullTrack}; }
    SECTION("different known variant, unknown extent") {
        hint.edition.variant = y;
        REQUIRE_FALSE(player.handle(app::LoadCommand{
            {item, track, 180000, hint},
            true, x
        }));
        CHECK(player.snapshot().state == app::PlaybackState::Idle);
        return;
    }
    const auto loaded = apply(app::LoadCommand{
        {item, track, 180000, hint},
        true, x
    });
    REQUIRE_FALSE(loaded.activeBinding);
    const auto ctx = player.eventContext();
    apply(app::BufferingStarted{ctx});
    REQUIRE_FALSE(player.handle(app::PlaybackStarted{ctx, time.now(), 0, hint}));
    auto wrong            = full;
    wrong.edition.variant = y;
    REQUIRE_FALSE(player.handle(app::SourceResolved{ctx, wrong}));
    wrong                = full;
    wrong.edition.extent = domain::MediaExtent::Preview;
    REQUIRE_FALSE(player.handle(app::SourceResolved{ctx, wrong}));
    const auto resolved = apply(app::SourceResolved{ctx, full});
    REQUIRE_FALSE(resolved.activeBinding);
    wrong = full;
    wrong.edition.version.reset();
    REQUIRE_FALSE(player.handle(app::PlaybackStarted{ctx, time.now(), 0, wrong}));
    CHECK(apply(app::PlaybackStarted{ctx, time.now(), 0, full}).activeBinding == full);
}

TEST_CASE_METHOD(NavigationFixture, "a frameless restored end commits only the resolution for this attempt",
                 "[application][navigation][binding]") {
    const app::PlaybackSource hint{a, true};
    const app::PlaybackSource verified{
        a,
        true,
        {domain::VariantId{domain::Uuid::randomV4()}, domain::MediaExtent::FullTrack},
        domain::MediaQuality::Lossless
    };
    apply(app::LoadCommand{
        {item, track, 180000, hint},
        true
    });
    const auto first = player.eventContext();
    apply(app::BufferingStarted{first});
    const bool savedWhileReleased = GENERATE(true, false);
    if (savedWhileReleased)
        releaseBeforeStart(first);
    const auto positioned = apply(app::SeekCommand{30000, item});
    REQUIRE(positioned.positionMs == 30000);
    if (savedWhileReleased)
        apply(app::ResumeCommand{});
    const auto reopened = player.eventContext();
    const auto resolved = apply(app::SourceResolved{reopened, verified});
    REQUIRE_FALSE(resolved.activeBinding);
    apply(app::PauseCommand{});
    const bool matchesResolution = GENERATE(true, false);
    const auto ended             = apply(app::PlaybackEnded{
        reopened,
        app::DrainedSeekEnd{a, 30000, 30000, std::nullopt, matchesResolution ? verified.edition : hint.edition}
    });
    if (matchesResolution) {
        CHECK(ended.state == app::PlaybackState::Paused);
        CHECK(ended.activeBinding == verified);
        CHECK(ended.durationMeasured);
        CHECK(ended.durationMs == 30000);
        CHECK(ended.atConfirmedEnd);
    } else {
        CHECK(ended.state == app::PlaybackState::Failed);
        REQUIRE(ended.error);
        CHECK(ended.error->code == domain::ErrorCode::DecodeFailed);
        CHECK_FALSE(ended.activeBinding);
        CHECK_FALSE(ended.atConfirmedEnd);
        CHECK_FALSE(ended.durationMeasured);
    }
}

TEST_CASE_METHOD(NavigationFixture, "resolution refusing an explicit seek cannot subsequently confirm a frameless end",
                 "[application][navigation][binding]") {
    open();
    apply(app::SeekCommand{30000, item});
    const auto seek   = player.eventContext();
    const auto failed = apply(app::SourceResolved{
        seek, app::PlaybackSource{a, false}
    });
    REQUIRE(failed.state == app::PlaybackState::Failed);
    REQUIRE(failed.error);
    CHECK(failed.error->code == domain::ErrorCode::Unsupported);
    const auto late = apply(app::PlaybackEnded{
        seek, app::DrainedSeekEnd{a, 30000, 30000}
    });
    CHECK(late.revision == failed.revision);
    CHECK_FALSE(late.atConfirmedEnd);
}

TEST_CASE_METHOD(NavigationFixture, "a pre-start release drops the unpublished resolution across generations",
                 "[application][navigation][binding]") {
    const app::PlaybackSource preview{
        a, true, {domain::VariantId{domain::Uuid::randomV4()}, domain::MediaExtent::Preview, std::nullopt, 30000}
    };
    const app::PlaybackSource full{
        a, true, {domain::VariantId{domain::Uuid::randomV4()}, domain::MediaExtent::FullTrack}
    };
    apply(app::LoadCommand{
        {item, track, 180000, app::PlaybackSource{a, true}},
        true
    });
    SECTION("no committed media") {}
    SECTION("a fresh replay must not inherit an even older committed edition") {
        const auto first = player.eventContext();
        apply(app::BufferingStarted{first});
        apply(atPreviewFrame(first, preview));
        apply(app::StopCommand{});
        apply(app::PlayCommand{});
    }
    const auto old       = player.eventContext();
    const auto resolving = apply(app::SourceResolved{old, preview});
    releaseBeforeStart(old);
    if (!resolving.activeBinding) {
        CHECK(resolving.durationMs == 30000);
        CHECK(player.snapshot().durationMs == 180000); /* The uncommitted preview limit died with its input. */
    }
    apply(app::ResumeCommand{});
    const auto current = player.eventContext();
    REQUIRE(current.generation > old.generation);
    CHECK(old.cancellation.isCancelled());
    const auto reopened = player.snapshot();
    CHECK(apply(app::SourceResolved{old, preview}).revision == reopened.revision);
    auto other = full;
    other.id   = b;
    REQUIRE_FALSE(player.handle(app::SourceResolved{current, other}));
    CHECK(apply(app::SourceResolved{current, full}).activeBinding == resolving.activeBinding);
    apply(app::BufferingStarted{current});
    REQUIRE_FALSE(player.handle(atPreviewFrame(current, preview)));
    CHECK(apply(app::PlaybackStarted{current, time.now(), 0, full}).activeBinding == full);
}

TEST_CASE_METHOD(NavigationFixture, "a pre-start release retains the exact choice but not the old version",
                 "[application][navigation][binding]") {
    const domain::VariantId   x{domain::Uuid::randomV4()};
    const app::PlaybackSource oldMedia{
        a, true, {x, domain::MediaExtent::FullTrack, domain::MediaVersionId{domain::Uuid::randomV4()}}
    };
    apply(app::LoadCommand{
        {item, track, 180000, app::PlaybackSource{a, true}},
        true, x
    });
    const auto old = player.eventContext();
    apply(app::SourceResolved{old, oldMedia});
    releaseBeforeStart(old);
    apply(app::ResumeCommand{});
    const auto current    = player.eventContext();
    auto       wrong      = oldMedia;
    wrong.edition.variant = domain::VariantId{domain::Uuid::randomV4()};
    REQUIRE_FALSE(player.handle(app::SourceResolved{current, wrong}));
    auto newMedia            = oldMedia;
    newMedia.edition.version = domain::MediaVersionId{domain::Uuid::randomV4()};
    apply(app::SourceResolved{current, newMedia});
    apply(app::BufferingStarted{current});
    REQUIRE_FALSE(player.handle(app::PlaybackStarted{current, time.now(), 0, oldMedia}));
    const auto playing = apply(app::PlaybackStarted{current, time.now(), 0, newMedia});
    CHECK(playing.activeBinding == newMedia);
}

TEST_CASE_METHOD(NavigationFixture, "a seek before first output pins the timeline being displayed",
                 "[application][navigation][boundary]") {
    const app::PlaybackSource full{
        a,
        true,
        {domain::VariantId{domain::Uuid::randomV4()}, domain::MediaExtent::FullTrack},
        domain::MediaQuality::Lossless
    };
    const app::PlaybackSource preview{
        a, true, {domain::VariantId{domain::Uuid::randomV4()}, domain::MediaExtent::Preview, std::nullopt, 30000}
    };
    const auto hint = GENERATE(false, true) ? full : app::PlaybackSource{a, true};
    apply(app::LoadCommand{
        {item, track, 180000, hint},
        true
    });
    const auto first         = player.eventContext();
    const auto initialBuffer = apply(app::BufferingStarted{first});
    if (hint.edition.variant)
        CHECK_FALSE(initialBuffer.canSeek); /* The catalogue is not a verified timeline. */
    apply(app::SourceResolved{first, full});
    REQUIRE(apply(app::BufferingStarted{first}).canSeek);
    REQUIRE(apply(app::SeekCommand{5000, item}).state == app::PlaybackState::Seeking);
    if (GENERATE(false, true)) {
        /* Releasing before the landing must keep the outstanding user seek, not just its number. */
        releaseBeforeStart(player.eventContext());
        apply(app::ResumeCommand{});
    }
    if (GENERATE(false, true)) {
        apply(app::BufferingStarted{player.eventContext()});
        REQUIRE(apply(app::SeekByCommand{1000}).positionMs == 6000);
    }
    const auto target = player.snapshot().positionMs;
    const auto seek   = player.eventContext();
    REQUIRE_FALSE(player.handle(app::SourceResolved{seek, preview}));
    SECTION("valid full-track landing") {
        apply(app::SourceResolved{seek, full});
        apply(app::BufferingStarted{seek});
        const auto active = apply(app::PlaybackStarted{seek, time.now(), target, full, app::SeekLanding{target}});
        CHECK(active.activeBinding == full);
        CHECK(active.positionMs == target);
    }
    SECTION("wrong frameless EOF does not bind or publish a duration") {
        const auto failed = apply(app::PlaybackEnded{
            seek, app::DrainedSeekEnd{a, target, target, std::nullopt, preview.edition}
        });
        CHECK(failed.state == app::PlaybackState::Failed);
        CHECK_FALSE(failed.activeBinding);
        CHECK_FALSE(failed.durationMeasured);
    }
    SECTION("combined start and landing cannot select another edition either") {
        const auto failed = apply(atPreviewFrame(seek, preview, target, 1000, app::SeekLanding{target}));
        CHECK(failed.state == app::PlaybackState::Failed);
        CHECK_FALSE(failed.activeBinding);
    }
}

TEST_CASE_METHOD(NavigationFixture, "a saved pre-start position retains its edition across a failed recovery",
                 "[application][navigation][boundary]") {
    const app::PlaybackSource full{
        a, true, {domain::VariantId{domain::Uuid::randomV4()}, domain::MediaExtent::FullTrack}
    };
    const app::PlaybackSource preview{
        a, true, {domain::VariantId{domain::Uuid::randomV4()}, domain::MediaExtent::Preview}
    };
    auto ctx = saveBeforeFirstFrame(app::PlaybackSource{a, true}, full);
    apply(app::SourceResolved{ctx, full});
    if (GENERATE(false, true)) {
        apply(app::BufferingStarted{ctx});
        apply(app::SeekCommand{9000, item}); /* Abandon this target, not the saved 8 s position. */
        ctx = player.eventContext();
    }
    if (GENERATE(false, true)) {
        apply(app::PlaybackPaused{
            ctx, std::nullopt, {app::ReleasedOutput{}, app::DeviceInterruption{1, app::ResumeEpoch{0}}}
        });
    } else {
        apply(app::PlaybackFailed{ctx,
                                  {.error = {.code        = domain::ErrorCode::StreamOpenFailed,
                                             .messageKey  = "test.open_failed",
                                             .source      = a,
                                             .safeDetails = {}}}});
    }
    REQUIRE_FALSE(player.snapshot().activeBinding);
    REQUIRE(apply(app::PlayCommand{}).positionMs == 8000);
    ctx = player.eventContext();
    SECTION("neither a resolution nor a combined start may substitute another edition") {
        REQUIRE_FALSE(player.handle(app::SourceResolved{ctx, preview}));
        apply(app::BufferingStarted{ctx});
        REQUIRE_FALSE(player.handle(app::PlaybackStarted{ctx, time.now(), 8000, preview}));
        REQUIRE_FALSE(player.handle(app::PlaybackStarted{ctx, time.now(), 8000}));
        apply(app::SourceResolved{ctx, full});
        CHECK(apply(app::PlaybackStarted{ctx, time.now(), 8000, full}).activeBinding == full);
    }
    SECTION("a frameless end must prove the saved edition too") {
        apply(app::PauseCommand{});
        const bool matches = GENERATE(false, true);
        const auto end     = apply(app::PlaybackEnded{
            ctx, app::DrainedSeekEnd{a, 8000, 8000, std::nullopt, matches ? full.edition : domain::MediaEdition{}}
        });
        CHECK(end.atConfirmedEnd == matches);
        CHECK(end.durationMeasured == matches);
        CHECK(end.activeBinding.has_value() == matches);
    }
    SECTION("stop discards both position and edition") {
        apply(app::StopCommand{});
        REQUIRE(apply(app::PlayCommand{}).positionMs == 0);
        ctx = player.eventContext();
        apply(app::BufferingStarted{ctx});
        CHECK(apply(app::PlaybackStarted{ctx, time.now(), 0, preview}).activeBinding == preview);
    }
}

TEST_CASE_METHOD(NavigationFixture, "a durable position belongs to the same freshly authorized timeline after restart",
                 "[application][navigation][checkpoint]") {
    const domain::VariantId      variant{domain::Uuid::randomV4()};
    const domain::MediaVersionId version{domain::Uuid::randomV4()};
    app::PlaybackSource          media{
        a, true, {variant, domain::MediaExtent::FullTrack, version}
    };
    const app::PlaybackItem current{item, track, 180000};
    SECTION("no stable version cannot export a nonzero position") {
        media.edition.version.reset();
        saveBeforeFirstFrame(std::nullopt, media);
        CHECK_FALSE(player.savedPosition());
        return;
    }
    SECTION("a whole recording") {}
    SECTION("a versioned clip") {
        media.edition.extent       = domain::MediaExtent::Preview;
        media.edition.previewEndMs = 30000;
    }
    auto ctx = saveBeforeFirstFrame(std::nullopt, media);
    apply(app::SourceResolved{ctx, media});
    apply(app::BufferingStarted{ctx});
    REQUIRE(apply(app::SeekCommand{9000, item}).positionMs == 9000);
    const auto saved = player.savedPosition();
    REQUIRE(saved);
    const auto restore = [&](const app::PlaybackItem& itemToRestore, const app::PlaybackSource& authorized) {
        app::PlayerService fresh{[this] { return time.now(); }};
        if (fresh.handle(app::RestoreItemCommand{itemToRestore, saved})) {
            REQUIRE(fresh.handle(app::PlayCommand{}));
            const auto ctx = fresh.eventContext();
            REQUIRE(fresh.handle(app::SourceResolved{ctx, authorized}));
            return fresh.restoreSeekTarget(ctx);
        }
        return std::optional<app::RestoreSeekTarget>{};
    };
    const auto target = restore(current, media);
    REQUIRE(target);
    CHECK(target->positionMs == 8000); /* Never persist the still-unconfirmed seek. */
    auto changed = media;
    changed.id   = b;
    CHECK_FALSE(restore(current, changed));
    changed                 = media;
    changed.edition.version = domain::MediaVersionId{domain::Uuid::randomV4()};
    CHECK_FALSE(restore(current, changed));
    changed                 = media;
    changed.edition.variant = domain::VariantId{domain::Uuid::randomV4()};
    CHECK_FALSE(restore(current, changed));
    changed                = media;
    changed.edition.extent = media.edition.extent == domain::MediaExtent::FullTrack ? domain::MediaExtent::Preview
                                                                                    : domain::MediaExtent::FullTrack;
    changed.edition.previewEndMs =
        changed.edition.extent == domain::MediaExtent::Preview ? std::optional{30000U} : std::nullopt;
    CHECK_FALSE(restore(current, changed));
    changed          = media;
    changed.seekable = false;
    CHECK_FALSE(restore(current, changed));
    auto other      = current;
    other.queueItem = domain::QueueItemId{domain::Uuid::randomV4()};
    CHECK_FALSE(restore(other, media));
    apply(app::StopCommand{});
    CHECK_FALSE(player.savedPosition());
}

TEST_CASE_METHOD(NavigationFixture, "an automatic seek refusal revokes the actual saved source before first output",
                 "[application][navigation][checkpoint]") {
    app::PlaybackSource full{
        a, true, {domain::VariantId{domain::Uuid::randomV4()}, domain::MediaExtent::FullTrack}
    };
    auto ctx = saveBeforeFirstFrame(std::nullopt, full);
    apply(app::SourceResolved{ctx, full});
    apply(app::BufferingStarted{ctx});
    apply(app::SeekCommand{9000, item});
    ctx               = player.eventContext();
    full.seekable     = false;
    const auto failed = GENERATE(false, true) ? apply(app::SourceResolved{ctx, full})
                                              : apply(app::PlaybackStarted{ctx, time.now(), 0, full});
    REQUIRE(failed.error);
    CHECK(failed.error->code == domain::ErrorCode::Unsupported);
    CHECK(failed.error->source == a);
    CHECK_FALSE(failed.activeBinding);
    REQUIRE(apply(app::PlayCommand{}).positionMs == 8000);
    ctx = player.eventContext();
    CHECK_FALSE(apply(app::BufferingStarted{ctx}).canSeek);
    REQUIRE_FALSE(player.handle(app::SeekCommand{9000, item}));
    full.seekable = true;
    CHECK(apply(app::SourceResolved{ctx, full}).canSeek);
}

TEST_CASE_METHOD(NavigationFixture, "drag and step are bounded by the physical first frame's edition",
                 "[application][navigation][checkpoint]") {
    const app::PlaybackSource full{
        a, true, {domain::VariantId{domain::Uuid::randomV4()}, domain::MediaExtent::FullTrack}
    };
    const app::PlaybackSource clip{
        a, true, {domain::VariantId{domain::Uuid::randomV4()}, domain::MediaExtent::Preview, std::nullopt, 30000}
    };
    const bool playFull = GENERATE(false, true);
    apply(app::LoadCommand{
        {item, track, 180000, playFull ? clip : full},
        true
    });
    const auto ctx = player.eventContext();
    apply(app::OutputControlReady{ctx});
    auto pause = apply(app::PauseCommand{});
    apply(app::PlaybackPaused{ctx, pause.pendingPauseRequest, {app::RetainedOutput{}}});
    if (GENERATE(false, true))
        apply(app::BufferingStarted{ctx});
    REQUIRE(apply(playFull ? app::PlaybackStarted{ctx, time.now(), 0, full} : atPreviewFrame(ctx, clip)).canSeek);
    const auto seek = GENERATE(false, true) ? apply(app::SeekByCommand{60000}) : apply(app::SeekCommand{60000, item});
    CHECK(seek.positionMs == (playFull ? 60000U : 30000U));
    CHECK(seek.durationMs == (playFull ? 180000U : 30000U));
}

TEST_CASE_METHOD(NavigationFixture, "cross-source continuation can use a verified pre-start checkpoint but not a hint",
                 "[application][navigation][checkpoint]") {
    const app::PlaybackSource full{
        a, true, {domain::VariantId{domain::Uuid::randomV4()}, domain::MediaExtent::FullTrack}
    };
    const app::PlaybackSource clip{
        a, true, {domain::VariantId{domain::Uuid::randomV4()}, domain::MediaExtent::Preview, std::nullopt, 30000}
    };
    std::optional<app::PlaybackSource> origin = full;
    auto                               target = full;
    target.id                                 = b;
    bool aligned = true, allowed = false;
    SECTION("confirmed whole recording and freshly verified aligned candidate") { allowed = true; }
    SECTION("the saved position belongs to a preview") { origin = clip; }
    SECTION("the saved position came only from a catalogue hint") { origin.reset(); }
    SECTION("the candidate is only a preview") { target.edition = clip.edition; }
    SECTION("the candidate did not verify alignment") { aligned = false; }
    SECTION("the candidate cannot seek") { target.seekable = false; }
    const auto ctx    = saveBeforeFirstFrame(app::PlaybackSource{a, true}, origin);
    const auto failed = apply(app::PlaybackFailed{ctx,
                                                  {.error = {.code        = domain::ErrorCode::StreamOpenFailed,
                                                             .messageKey  = "test.open_failed",
                                                             .source      = a,
                                                             .safeDetails = {}}}});
    REQUIRE_FALSE(failed.activeBinding);
    const auto switching = apply(app::SwitchSourceCommand{item, b, app::SwitchStartMode::FromCurrentPosition});
    REQUIRE(switching.pendingSourceSwitch);
    REQUIRE(switching.pendingSourceSwitch->targetPositionMs == 8000);
    const auto next       = player.eventContext();
    auto       proof      = prepared(next, b, 8000);
    proof.source          = target;
    proof.timelineAligned = aligned;
    const auto ready      = apply(proof);
    REQUIRE_FALSE(ready.activeBinding);
    if (allowed) {
        const auto playing = apply(app::PlaybackStarted{next, time.now(), 8000, target, permit(ready)});
        CHECK(playing.activeBinding == target);
        CHECK(playing.positionMs == 8000);
    } else {
        CHECK(ready.state == app::PlaybackState::Failed);
        CHECK_FALSE(ready.pendingSourceSwitch);
        CHECK(ready.positionMs == 8000);
    }
}

TEST_CASE_METHOD(NavigationFixture, "a preview overrun is terminal only when consumption is confirmed",
                 "[application][navigation][boundary]") {
    const app::PlaybackSource clip{
        a, true, {domain::VariantId{domain::Uuid::randomV4()}, domain::MediaExtent::Preview, std::nullopt, 30000}
    };
    apply(app::LoadCommand{
        {item, track, 180000, app::PlaybackSource{a, true}},
        true
    });
    const auto ctx    = player.eventContext();
    const bool staged = GENERATE(false, true);
    if (!staged)
        apply(app::BufferingStarted{ctx});
    const auto              anchor = GENERATE(0U, 5000U);
    constexpr std::uint32_t rate   = 48000;
    const auto              start  = atPreviewFrame(ctx, clip, audio::completePcmFrames(anchor, rate), rate);
    apply(start);
    const auto exactClock = [&](std::uint32_t mediaMs) {
        auto clock           = clockAt(ctx, time.now(), anchor, mediaMs - anchor);
        clock.sampleRate     = rate;
        clock.renderedFrames = audio::completePcmFrames(mediaMs - anchor, rate);
        return clock;
    };
    time.advanceBy(45s);
    auto estimate                = exactClock(45000);
    estimate.confirmedPositionMs = 29000;
    estimate.precise             = false;
    estimate.exactFrameCount     = false;
    const auto projected         = apply(app::PlaybackClockUpdated{ctx, estimate});
    CHECK_FALSE(projected.error);
    CHECK(projected.positionMs <= 30000);
    CHECK_FALSE(ctx.cancellation.isCancelled());
    time.advanceBy(1ms);
    const auto atEnd = apply(app::PlaybackClockUpdated{ctx, exactClock(30000)});
    CHECK_FALSE(atEnd.error);
    CHECK_FALSE(atEnd.atConfirmedEnd);
    time.advanceBy(1ms);
    auto over = exactClock(45000);
    SECTION("confirmed milliseconds") {}
    SECTION("one exact frame past the end even though milliseconds round down") {
        over = exactClock(30000);
        ++over.renderedFrames;
    }
    const app::PlaybackClockUpdated tick{ctx, over};
    const app::PlaybackEnded        final{
        ctx, app::DrainedOutput{over, std::nullopt, start.reference()}
    };
    const auto failed = GENERATE(false, true) ? apply(tick) : apply(final);
    REQUIRE(failed.state == app::PlaybackState::Failed);
    REQUIRE(failed.error);
    CHECK(failed.error->source == a);
    CHECK(failed.error->code == domain::ErrorCode::DecodeFailed);
    CHECK(failed.error->messageKey == "player.preview_limit_exceeded");
    CHECK(failed.activeBinding == clip);
    CHECK(failed.positionMs == 30000);
    CHECK_FALSE(failed.atConfirmedEnd);
    CHECK_FALSE(failed.pipelineRetained);
    CHECK(ctx.cancellation.isCancelled());
    CHECK(apply(app::BufferingStarted{ctx}).revision == failed.revision);
}

TEST_CASE_METHOD(NavigationFixture, "preview clock uses the pump's exact submillisecond frame window",
                 "[application][audio][boundary]") {
    const app::PlaybackSource clip{
        a, true, {.extent = domain::MediaExtent::Preview, .previewEndMs = 1}
    };
    const audio::PcmFormat       format{44100, audio::ChannelLayout::Mono, audio::SampleType::Signed16};
    audio::PcmRingBuffer         ring{format, 6};
    audio::test::MockAudioOutput device{6, {}};
    REQUIRE(device.open({}, format) == format);
    const audio::OutputPump pump{ring, device, clip.edition, 41};
    REQUIRE(pump.previewWindow());
    REQUIRE(pump.previewWindow()->frameCount() == 3);
    apply(app::LoadCommand{
        {item, track, 180000, clip},
        true
    });
    const auto ctx = player.eventContext();
    apply(app::BufferingStarted{ctx});
    app::PlaybackStarted start{ctx, time.now(), 0, clip};
    REQUIRE_FALSE(player.handle(start)); /* Bounded output cannot fall back to rounded milliseconds. */
    start.previewWindow       = pump.previewWindow();
    auto wrongWindow          = start;
    wrongWindow.previewWindow = audio::PreviewFrameWindow::fromOutput(2, format.sampleRate, 41);
    REQUIRE_FALSE(player.handle(wrongWindow));
    REQUIRE(apply(start).state == app::PlaybackState::Playing);
    wrongWindow.previewWindow = audio::PreviewFrameWindow::fromOutput(1, format.sampleRate, 40);
    REQUIRE_FALSE(player.handle(wrongWindow)); /* Same millisecond, different physical start. */
    audio::AudioClock clock{ctx.session, ctx.generation, format.sampleRate, start.startPositionMs, time.now()};
    REQUIRE(clock.setRunning(true, time.now()));
    auto sample = [&](std::uint64_t frames, bool exact) {
        time.advanceBy(1ms);
        REQUIRE(clock.observe({
            ctx.session,
            ctx.generation,
            6,
            {.renderedFrames = frames, .queuedFrames = 6 - frames, .precise = exact},
            time.now()
        }));
        return clock.snapshot();
    };
    CHECK(apply(app::PlaybackClockUpdated{ctx, sample(5, false)}).state == app::PlaybackState::Playing);
    CHECK(apply(app::PlaybackClockUpdated{ctx, sample(3, true)}).state == app::PlaybackState::Playing);
    auto over = sample(4, true);
    if (GENERATE(false, true)) {
        over = sample(5, false); /* Only this later estimate reaches PlayerService; do not lose the exact 4. */
        REQUIRE_FALSE(over.exactFrameCount);
    }
    REQUIRE(over.confirmedPositionMs == 0);
    auto wrongRate       = over;
    wrongRate.sampleRate = 48000;
    CHECK(apply(app::PlaybackClockUpdated{ctx, wrongRate}).state == app::PlaybackState::Playing);
    REQUIRE_FALSE(player.handle(app::PlaybackEnded{ctx, app::DrainedOutput{wrongRate}}));
    SECTION("periodic device observation") { apply(app::PlaybackClockUpdated{ctx, over}); }
    SECTION("final drain") {
        apply(app::PlaybackEnded{
            ctx, app::DrainedOutput{over, std::nullopt, start.reference()}
        });
    }
    SECTION("release checkpoint") {
        apply(app::PlaybackPaused{
            ctx,
            std::nullopt,
            {app::ReleasedOutput{app::OutputCheckpoint{start, over}},
                       app::DeviceInterruption{1, app::ResumeEpoch{0}}}
        });
    }
    REQUIRE(player.snapshot().state == app::PlaybackState::Failed);
    REQUIRE(player.snapshot().error);
    CHECK(player.snapshot().error->messageKey == "player.preview_limit_exceeded");
    CHECK(ctx.cancellation.isCancelled());
}

TEST_CASE_METHOD(NavigationFixture, "unclassified variant hints load but cannot resolve or start output",
                 "[application][navigation][boundary]") {
    const app::PlaybackSource hint{
        a, true, {domain::VariantId{domain::Uuid::randomV4()}, domain::MediaExtent::Unknown}
    };
    const auto source = GENERATE(false, true) ? std::optional{hint} : std::nullopt;
    apply(app::LoadCommand{
        {item, track, 180000, source},
        true
    });
    const auto ctx = player.eventContext();
    REQUIRE_FALSE(player.handle(app::SourceResolved{ctx, hint}));
    apply(app::BufferingStarted{ctx});
    REQUIRE_FALSE(player.handle(app::PlaybackStarted{ctx, time.now(), 0, hint}));
    REQUIRE_FALSE(player.snapshot().activeBinding);
    auto confirmed           = hint;
    confirmed.edition.extent = GENERATE(domain::MediaExtent::FullTrack, domain::MediaExtent::Preview);
    apply(app::SourceResolved{ctx, confirmed});
    CHECK(apply(app::PlaybackStarted{ctx, time.now(), 0, confirmed}).activeBinding == confirmed);
}

TEST_CASE_METHOD(NavigationFixture, "switch permits require a classified variant even from the beginning",
                 "[application][navigation][boundary]") {
    const app::PlaybackSource origin{
        a, true, {domain::VariantId{domain::Uuid::randomV4()}, domain::MediaExtent::FullTrack}
    };
    apply(app::LoadCommand{
        {item, track, 180000, origin},
        true
    });
    const auto ctx = player.eventContext();
    apply(app::BufferingStarted{ctx});
    apply(app::PlaybackStarted{ctx, time.now(), 0, origin});
    progress(ctx, 5000);
    const auto mode              = GENERATE(app::SwitchStartMode::FromStart, app::SwitchStartMode::FromCurrentPosition);
    const auto switching         = apply(app::SwitchSourceCommand{item, b, mode});
    auto       proof             = prepared(player.eventContext(), b, switching.pendingSourceSwitch->targetPositionMs);
    proof.source.edition.variant = domain::VariantId{domain::Uuid::randomV4()};
    proof.source.edition.extent =
        GENERATE(domain::MediaExtent::Unknown, domain::MediaExtent::Preview, domain::MediaExtent::FullTrack);
    const auto result = apply(proof);
    if (proof.source.edition.extent == domain::MediaExtent::Unknown ||
        (mode == app::SwitchStartMode::FromCurrentPosition &&
         proof.source.edition.extent == domain::MediaExtent::Preview)) {
        CHECK(result.state == app::PlaybackState::Failed);
        CHECK_FALSE(result.pendingSourceSwitch);
        CHECK(result.activeBinding == origin);
    } else {
        REQUIRE(result.pendingSourceSwitch);
        CHECK(result.pendingSourceSwitch->verified.has_value());
    }
}

TEST_CASE_METHOD(NavigationFixture, "legacy continuation needs explicit full-asset evidence",
                 "[application][navigation][boundary]") {
    progress(open(), 5000);
    const auto request  = apply(app::SwitchSourceCommand{item, b, app::SwitchStartMode::FromCurrentPosition});
    auto       proof    = prepared(player.eventContext(), b, request.pendingSourceSwitch->targetPositionMs);
    const bool verified = GENERATE(false, true);
    proof.legacyWholeAssetsVerified = verified;
    const auto ready                = apply(proof);
    if (verified) {
        REQUIRE(ready.pendingSourceSwitch);
        CHECK(ready.pendingSourceSwitch->verified);
    } else {
        CHECK(ready.state == app::PlaybackState::Failed);
        CHECK_FALSE(ready.pendingSourceSwitch);
        CHECK(ready.source == a);
    }
}

TEST_CASE_METHOD(NavigationFixture, "legacy start and frameless EOF do not promote catalogue quality",
                 "[application][navigation][boundary]") {
    const app::PlaybackSource hint{a, true, {}, domain::MediaQuality::Lossless};
    apply(app::LoadCommand{
        {item, track, 180000, hint},
        true
    });
    const auto ctx = player.eventContext();
    apply(app::BufferingStarted{ctx});
    SECTION("start without media metadata") { apply(app::PlaybackStarted{ctx, time.now(), 0}); }
    SECTION("EOF without media metadata") {
        releaseBeforeStart(ctx);
        apply(app::SeekCommand{30000, item});
        apply(app::ResumeCommand{});
        const auto reopen = player.eventContext();
        apply(app::PauseCommand{});
        apply(app::PlaybackEnded{
            reopen, app::DrainedSeekEnd{a, 30000, 30000}
        });
    }
    SECTION("trusted resolution and matching start still report the actual quality") {
        apply(app::SourceResolved{ctx, hint});
        const auto started = apply(app::PlaybackStarted{ctx, time.now(), 0, hint});
        CHECK(started.activeBinding == hint);
        return;
    }
    const auto snapshot = player.snapshot();
    REQUIRE(snapshot.activeBinding);
    CHECK(snapshot.activeBinding->id == a);
    CHECK(snapshot.activeBinding->quality == domain::MediaQuality::Unknown);
    CHECK(snapshot.activeBinding->edition.extent == domain::MediaExtent::Unknown);
}

} /* namespace */
