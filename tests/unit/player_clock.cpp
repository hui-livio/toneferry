#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.Test.PlayerClockSample;
import ToneFerry.Test.VirtualClock;

namespace
{
namespace app    = tone_ferry::core::application;
namespace audio  = tone_ferry::core::audio;
namespace domain = tone_ferry::core::domain;
using tone_ferry::test::checkpoint_at;
using tone_ferry::test::clock_at;
using namespace std::chrono_literals;

struct PlayerClockFixture
{
    tone_ferry::test::VirtualClock time_;
    bool                           failClockRead_ = false;
    app::PlayerService             player_{[this] {
        if (failClockRead_)
        {
            throw std::runtime_error("injected clock failure");
        }
        return time_.now();
    }};

    app::PlaybackSnapshot apply(const auto& input)
    {
        const auto result = player_.handle(input);
        REQUIRE(result);
        return *result;
    }

    app::PlaybackEventContext load(std::optional<std::uint32_t> duration = 1000, bool seekable = true)
    {
        const app::PlaybackItem item{
            domain::QueueItemId{domain::Uuid::random_v4()},
            domain::TrackId{domain::Uuid::random_v4()},
            duration,
            app::PlaybackSource{domain::SourceId{domain::Uuid::random_v4()}, seekable}
        };
        REQUIRE(player_.handle(app::LoadCommand{item, true}));
        return player_.event_context();
    }

    app::PlaybackStarted start(const app::PlaybackEventContext& context, std::uint32_t startPositionMs)
    {
        REQUIRE(player_.handle(app::BufferingStarted{context}));
        const app::PlaybackStarted started{context, time_.now(), startPositionMs};
        REQUIRE(apply(started).state_ == app::PlaybackState::Playing);
        return started;
    }

    app::PlaybackStarted seek_start(const app::PlaybackEventContext& context, const app::PlaybackSnapshot& request,
                                    std::uint32_t actualMs)
    {
        REQUIRE(request.source_);
        return {
            context, time_.now(), actualMs, app::PlaybackSource{*request.source_, true},
            app::SeekLanding{request.positionMs_}
        };
    }

    app::PlaybackClockUpdated tick(const app::PlaybackEventContext& context, std::uint32_t position)
    {
        time_.advance_by(50ms);
        return {
            context,
            {.session_    = context.session_,
              .generation_ = context.generation_,
              .sampleRate_ = 1000,
              .positionMs_ = position,
              .sampledAt_  = time_.now()}
        };
    }

    void expect_ignored(const app::PlaybackClockUpdated& event)
    {
        const auto before = player_.snapshot();
        const auto result = player_.handle(event);
        REQUIRE(result);
        CHECK(result->revision_ == before.revision_);
        CHECK(result->positionMs_ == before.positionMs_);
        CHECK(result->state_ == before.state_);
    }
};

TEST_CASE_METHOD(PlayerClockFixture, "player projects the audio clock position, not queued frames",
                 "[application][clock]")
{
    const auto context = load();
    start(context, 0);
    audio::AudioClock clock{context.session_, context.generation_, 48000, 0, time_.now()};
    REQUIRE(clock.set_running(true, time_.now()));
    time_.advance_by(50ms);
    const audio::OutputTiming timing{
        .renderedFrames_ = 2400, .queuedFrames_ = 4800, .latencyMs_ = 100, .precise_ = true};
    REQUIRE(clock.observe({context.session_, context.generation_, 7200, timing, time_.now()}));
    const auto                      before = player_.snapshot();
    const app::PlaybackClockUpdated event{context, clock.snapshot()};
    const auto                      updated = player_.handle(event);
    REQUIRE(updated);
    CHECK(updated->positionMs_ == 50);
    CHECK(updated->revision_ == before.revision_ + 1);
    CHECK(updated->bufferedMs_ == before.bufferedMs_);
    expect_ignored(event);

    /* Even an unchanged position consumes its timestamp, but does not publish a revision. */
    const auto late = tick(context, 70);
    expect_ignored(tick(context, 50));
    expect_ignored(late);
    expect_ignored(tick(context, 45));
    const auto atEnd = player_.handle(tick(context, 1050));
    REQUIRE(atEnd);
    CHECK(atEnd->positionMs_ == 1050);
    CHECK_FALSE(atEnd->durationMs_);                     /* Catalog duration, not a measured EOF. */
    CHECK(atEnd->state_ == app::PlaybackState::Playing); /* A clock sample is not EOF. */
    CHECK(apply(tick(context, 1200)).positionMs_ == 1200);
}

TEST_CASE_METHOD(PlayerClockFixture, "reopening a nonseekable track adopts the new clock's media anchor",
                 "[application][clock]")
{
    const auto old         = load(std::nullopt, false);
    const auto actualStart = start(old, 0);
    REQUIRE(apply(tick(old, 30'000)).positionMs_ == 30'000);
    const auto paused = apply(app::PlaybackPaused{
        old,
        std::nullopt,
        {app::ReleasedOutput{checkpoint_at(actualStart, time_.now(), 30000)},
                   app::DeviceInterruption{1, player_.snapshot().resumeEpoch_}}
    });
    REQUIRE_FALSE(paused.pipelineRetained_);
    REQUIRE_FALSE(paused.canSeek_);

    const auto resolving = apply(app::ResumeCommand{});
    const auto current   = player_.event_context();
    REQUIRE(current.generation_ != old.generation_);
    REQUIRE(current.session_ != old.session_);
    REQUIRE(resolving.positionMs_ ==
            30'000); /* Preserve the resume request until the new pipeline confirms its start. */
    const auto buffering = apply(app::BufferingStarted{current});
    /* A late start from the released session must not re-anchor the new one. */
    const auto stale = apply(app::PlaybackStarted{old, time_.now(), 5'000});
    CHECK(stale.revision_ == buffering.revision_);
    CHECK(stale.positionMs_ == 30'000);

    audio::AudioClock          clock{current.session_, current.generation_, 1000, 0, time_.now()};
    const app::PlaybackStarted ready{current, time_.now(), clock.snapshot().positionMs_};
    SECTION("start arrives while buffering")
    {
        apply(ready);
    }
    SECTION("retained pause is acknowledged before the start arrives")
    {
        apply(app::OutputControlReady{current});
        const auto pause = apply(app::PauseCommand{});
        REQUIRE(pause.pendingPauseRequest_);
        const auto held = apply(app::PlaybackPaused{current, *pause.pendingPauseRequest_, {app::RetainedOutput{}}});
        REQUIRE(held.state_ == app::PlaybackState::Paused);
        REQUIRE(held.pipelineRetained_);
        CHECK(held.positionMs_ == 30'000);
        const auto whilePaused = tick(current, 500);
        expect_ignored(whilePaused);
        time_.advance_by(1ms);

        SECTION("late anchor is accepted while paused, then resume uses it")
        {
            const auto confirmed = apply(ready);
            CHECK(confirmed.state_ == app::PlaybackState::Paused);
            CHECK(confirmed.intent_ == app::PlaybackIntent::Pause);
            CHECK(confirmed.positionMs_ == 0);
            CHECK(confirmed.revision_ == held.revision_ + 1);
            apply(app::ResumeCommand{});
        }
        SECTION("a resume request waits for the late anchor")
        {
            const auto waiting = apply(app::ResumeCommand{});
            REQUIRE(waiting.state_ == app::PlaybackState::Buffering);
            CHECK(waiting.intent_ == app::PlaybackIntent::Play);
            CHECK(waiting.positionMs_ == 30'000);
            expect_ignored(tick(current, 800));
            /* A new pause/play while waiting establishes a later fence without starting the clock. */
            const auto secondPause = apply(app::PauseCommand{});
            REQUIRE(secondPause.pendingPauseRequest_);
            const auto duringSecondPause = tick(current, 750);
            time_.advance_by(1ms);
            REQUIRE(apply(app::PlayCommand{}).state_ == app::PlaybackState::Buffering);
            REQUIRE(apply(ready).state_ == app::PlaybackState::Buffering);
            REQUIRE(apply(app::PlaybackPaused{current, *secondPause.pendingPauseRequest_, {app::RetainedOutput{}}})
                        .state_ == app::PlaybackState::Playing);
            expect_ignored(duringSecondPause);
        }
        expect_ignored(whilePaused); /* The queued start cannot move the sample fence behind resume. */
    }
    const auto started = player_.snapshot();
    REQUIRE(started.state_ == app::PlaybackState::Playing);
    CHECK(started.generation_ == current.generation_);
    CHECK(started.positionMs_ == 0);
    REQUIRE(clock.set_running(true, time_.now()));
    time_.advance_by(100ms);
    const audio::OutputTiming timing{.renderedFrames_ = 100, .precise_ = true};
    REQUIRE(clock.observe({current.session_, current.generation_, 100, timing, time_.now()}));
    const auto updated = apply(app::PlaybackClockUpdated{current, clock.snapshot()});
    CHECK(updated.positionMs_ == 100);
    CHECK(updated.revision_ == started.revision_ + 1);
    expect_ignored(tick(old, 30'100));
    expect_ignored(tick(current, 90)); /* No backwards movement within the new generation. */
}

TEST_CASE_METHOD(PlayerClockFixture, "a pending media anchor cannot revive a superseded pipeline",
                 "[application][clock]")
{
    const auto first = load();
    start(first, 0);
    REQUIRE(apply(tick(first, 600)).positionMs_ == 600);
    const auto seek    = apply(app::SeekCommand{300});
    const auto pending = player_.event_context();
    const auto ready   = seek_start(pending, seek, 305);
    const auto held    = apply(app::PlaybackPaused{
        pending, std::nullopt, {app::RetainedOutput{}, app::DeviceInterruption{1, player_.snapshot().resumeEpoch_}}
    });
    REQUIRE(held.state_ == app::PlaybackState::Paused);
    CHECK(apply(app::BufferingStarted{pending}).revision_ == held.revision_);
    CHECK(apply(app::PlaybackPaused{
                    pending,
                    std::nullopt,
                    {app::RetainedOutput{}, app::DeviceInterruption{1, player_.snapshot().resumeEpoch_}}
    })
              .revision_ == held.revision_);
    const auto future = player_.handle(app::PlaybackStarted{pending, time_.now() + 1ms, 0});
    REQUIRE_FALSE(future);
    CHECK(future.error().error_.code_ == domain::ErrorCode::InvalidArgument);
    REQUIRE(player_.snapshot().revision_ == held.revision_);

    SECTION("pipeline is released while paused")
    {
        const auto released = apply(app::PlaybackPaused{
            pending,
            std::nullopt,
            {app::ReleasedOutput{}, app::DeviceInterruption{2, player_.snapshot().resumeEpoch_}}
        });
        REQUIRE_FALSE(released.session_);
        REQUIRE_FALSE(released.pipelineRetained_);
    }
    SECTION("another seek creates a new generation under the same session")
    {
        const auto seeking = apply(app::SeekCommand{400});
        REQUIRE(seeking.generation_ != pending.generation_);
        REQUIRE(seeking.session_ == pending.session_);
    }
    SECTION("preparation fails while the anchor is pending")
    {
        const auto failed = apply(app::PlaybackFailed{pending,
                                                      {.error_ = {.code_        = domain::ErrorCode::DecodeFailed,
                                                                  .messageKey_  = "test.decode_failed",
                                                                  .safeDetails_ = {}}}});
        REQUIRE(failed.state_ == app::PlaybackState::Failed);
    }
    const auto before = player_.snapshot();
    const auto after  = apply(ready);
    CHECK(after.revision_ == before.revision_);
    CHECK(after.positionMs_ == before.positionMs_);
    CHECK(after.state_ == before.state_);
}

TEST_CASE_METHOD(PlayerClockFixture, "a paused seek adopts its confirmed media anchor and retains it on resume",
                 "[application][clock]")
{
    const auto old = load(1000);
    start(old, 0);
    REQUIRE(apply(tick(old, 700)).positionMs_ == 700);
    REQUIRE(apply(app::PauseCommand{}).state_ == app::PlaybackState::Paused);
    const auto seek = apply(app::SeekCommand{200});
    REQUIRE(seek.positionMs_ == 200);
    const auto current = player_.event_context();
    REQUIRE(apply(app::BufferingStarted{current}).state_ == app::PlaybackState::Buffering);
    std::uint32_t reported = 205, expected = 205;
    SECTION("first playable position after the seek target")
    {
    }
    SECTION("the first playable frame can disprove the catalog duration")
    {
        reported = 1005;
        expected = 1005;
    }
    const auto ready = apply(seek_start(current, seek, reported));
    CHECK(ready.state_ == app::PlaybackState::Paused);
    CHECK(ready.positionMs_ == expected);
    REQUIRE(ready.pendingPauseRequest_);
    apply(app::PlaybackPaused{current, *ready.pendingPauseRequest_, {app::RetainedOutput{}}});
    const auto resumed = apply(app::ResumeCommand{});
    CHECK(resumed.state_ == app::PlaybackState::Playing);
    CHECK(resumed.generation_ == current.generation_);
    CHECK(resumed.positionMs_ == expected);
    expect_ignored(tick(current, 100));
}

TEST_CASE_METHOD(PlayerClockFixture, "queued playback start uses the audio start time rather than delivery time",
                 "[application][clock]")
{
    const auto context = load();
    REQUIRE(player_.handle(app::BufferingStarted{context}));
    const app::PlaybackStarted started{context, time_.now(), 0};
    /* This sample was produced 50 ms after start. Both notifications arrive together at 100 ms. */
    const auto afterStart     = tick(context, 50);
    auto       atStart        = afterStart;
    atStart.clock_.sampledAt_ = started.startedAt_;
    time_.advance_by(50ms);
    const auto playing = apply(started);
    expect_ignored(atStart);
    const auto projected = apply(afterStart);
    CHECK(projected.revision_ == playing.revision_ + 1);
    CHECK(projected.positionMs_ == 50);
    CHECK(apply(app::PauseCommand{}).positionMs_ == 50);
}

TEST_CASE_METHOD(PlayerClockFixture, "future-dated playback start does not change buffering state",
                 "[application][clock]")
{
    const auto context   = load();
    const auto buffering = apply(app::BufferingStarted{context});
    const auto rejected  = player_.handle(app::PlaybackStarted{context, time_.now() + 1ms, 400});
    REQUIRE_FALSE(rejected);
    CHECK(rejected.error().error_.code_ == domain::ErrorCode::InvalidArgument);
    CHECK(player_.snapshot().revision_ == buffering.revision_);
    CHECK(player_.snapshot().positionMs_ == buffering.positionMs_);
    CHECK(player_.snapshot().state_ == app::PlaybackState::Buffering);
    REQUIRE(apply(app::PlaybackStarted{context, time_.now(), 0}).state_ == app::PlaybackState::Playing);
}

TEST_CASE_METHOD(PlayerClockFixture, "clock failure leaves retained play and resume commands uncommitted",
                 "[application][clock]")
{
    const auto context = load();
    start(context, 0);
    REQUIRE(apply(tick(context, 100)).positionMs_ == 100);
    const auto paused = apply(app::PauseCommand{});
    REQUIRE(paused.pendingPauseRequest_);
    app::PlayerCommand command = app::ResumeCommand{};
    SECTION("resume")
    {
    }
    SECTION("play")
    {
        command = app::PlayCommand{};
    }
    failClockRead_ = true;
    REQUIRE_THROWS_AS(player_.handle(command), std::runtime_error);
    const auto unchanged = player_.snapshot();
    CHECK(unchanged.intent_ == paused.intent_);
    CHECK(unchanged.state_ == paused.state_);
    CHECK(unchanged.userInitiated_ == paused.userInitiated_);
    CHECK(unchanged.positionMs_ == paused.positionMs_);
    CHECK(unchanged.revision_ == paused.revision_);
    CHECK(unchanged.session_ == paused.session_);
    CHECK(unchanged.generation_ == paused.generation_);
    CHECK(unchanged.operation_ == paused.operation_);
    CHECK(unchanged.pendingPauseRequest_ == paused.pendingPauseRequest_);
    CHECK(unchanged.pipelineRetained_);

    failClockRead_     = false;
    const auto delayed = tick(context, 150);
    time_.advance_by(1ms);
    const auto resumed = apply(command);
    CHECK(resumed.state_ == app::PlaybackState::Buffering);
    CHECK(resumed.revision_ == paused.revision_ + 1);
    const auto beforeAck = tick(context, 175);
    REQUIRE(apply(app::PlaybackPaused{context, *paused.pendingPauseRequest_, {app::RetainedOutput{}}}).state_ ==
            app::PlaybackState::Playing);
    expect_ignored(beforeAck);
    expect_ignored(delayed);
    REQUIRE(apply(tick(context, 200)).positionMs_ == 200);
}

TEST_CASE_METHOD(PlayerClockFixture, "player drops clock events from inactive playback intervals",
                 "[application][clock]")
{
    const auto context = load(std::nullopt);
    expect_ignored(tick(context, 10));
    REQUIRE(player_.handle(app::BufferingStarted{context}));
    const auto buffered = tick(context, 20);
    expect_ignored(buffered);
    time_.advance_by(1ms);
    REQUIRE(player_.handle(app::PlaybackStarted{context, time_.now(), 0}));
    expect_ignored(buffered);
    REQUIRE(apply(tick(context, 1500)).positionMs_ == 1500); /* Unknown duration has no inferred upper bound. */
    const auto late   = tick(context, 1600);
    const auto paused = apply(app::PauseCommand{});
    REQUIRE(paused.pendingPauseRequest_);
    apply(app::PlaybackPaused{context, *paused.pendingPauseRequest_, {app::RetainedOutput{}}});
    expect_ignored(late);
    time_.advance_by(1ms);
    SECTION("retained pause and resume command")
    {
        apply(app::ResumeCommand{});
    }
    SECTION("retained pause and play command")
    {
        apply(app::PlayCommand{});
    }
    CHECK(player_.snapshot().positionMs_ == 1500);
    CHECK(player_.snapshot().generation_ == context.generation_);
    expect_ignored(late);
    REQUIRE(apply(tick(context, 1700)).positionMs_ == 1700);
}

TEST_CASE_METHOD(PlayerClockFixture, "only the outstanding pause request can acknowledge or release a pipeline",
                 "[application][clock]")
{
    const auto context     = load();
    const auto actualStart = start(context, 0);
    const auto first       = apply(app::PauseCommand{});
    REQUIRE(first.pendingPauseRequest_);
    const app::PlaybackPaused ack{context, *first.pendingPauseRequest_, {app::RetainedOutput{}}};
    const app::PlaybackPaused release{
        context, *first.pendingPauseRequest_, {app::ReleasedOutput{checkpoint_at(actualStart, time_.now(), 0)}}};
    CHECK(apply(app::PauseCommand{}).revision_ == first.revision_);

    SECTION("redelivery of an acknowledged pause cannot undo play")
    {
        const auto held = apply(ack);
        CHECK_FALSE(held.pendingPauseRequest_);
        CHECK(apply(ack).revision_ == held.revision_);
        const auto playing = apply(app::PlayCommand{});
        REQUIRE(playing.state_ == app::PlaybackState::Playing);
        CHECK(apply(ack).revision_ == playing.revision_);
        const auto interrupted = apply(app::PlaybackPaused{
            context,
            std::nullopt,
            {app::ReleasedOutput{checkpoint_at(actualStart, time_.now(), 0)},
                       app::DeviceInterruption{1, player_.snapshot().resumeEpoch_}}
        });
        CHECK(interrupted.state_ == app::PlaybackState::Paused);
        CHECK_FALSE(interrupted.session_);
    }
    SECTION("a consumed release cannot affect a new pause after actually resuming")
    {
        apply(ack);
        const auto resumed = apply(app::ResumeCommand{});
        REQUIRE_FALSE(resumed.pendingPauseRequest_);
        const auto second = apply(app::PauseCommand{});
        REQUIRE(second.pendingPauseRequest_);
        CHECK(second.pendingPauseRequest_ != first.pendingPauseRequest_);
        const auto ignored = apply(release);
        CHECK(ignored.revision_ == second.revision_);
        CHECK(ignored.pendingPauseRequest_ == second.pendingPauseRequest_);
        CHECK(ignored.pipelineRetained_);
        const auto released = apply(app::PlaybackPaused{
            context, *second.pendingPauseRequest_, {app::ReleasedOutput{checkpoint_at(actualStart, time_.now(), 0)}}});
        CHECK_FALSE(released.session_);
        CHECK_FALSE(released.pendingPauseRequest_);
    }
    SECTION("pause-resume-pause while waiting coalesces onto the one physical pause")
    {
        const auto waiting = apply(app::ResumeCommand{});
        CHECK(waiting.pendingPauseRequest_ == first.pendingPauseRequest_);
        CHECK(apply(app::ResumeCommand{}).revision_ == waiting.revision_);
        const auto second = apply(app::PauseCommand{});
        CHECK(second.pendingPauseRequest_ == first.pendingPauseRequest_);
        const auto released = apply(release);
        CHECK(released.state_ == app::PlaybackState::Paused);
        CHECK_FALSE(released.session_);
    }
    SECTION("an unsolicited retained interruption changes intent but does not complete a physical pause")
    {
        apply(app::ResumeCommand{});
        const auto interrupted = apply(app::PlaybackPaused{
            context,
            std::nullopt,
            {app::RetainedOutput{}, app::DeviceInterruption{1, player_.snapshot().resumeEpoch_}}
        });
        CHECK(interrupted.intent_ == app::PlaybackIntent::Pause);
        CHECK(interrupted.pendingPauseRequest_ == first.pendingPauseRequest_);
        const auto released = apply(release);
        CHECK(released.state_ == app::PlaybackState::Paused);
        CHECK_FALSE(released.session_);
    }
}

TEST_CASE_METHOD(PlayerClockFixture, "buffering and start do not change the outstanding pause request",
                 "[application][clock]")
{
    const auto context = load();
    CHECK_FALSE(apply(app::PauseCommand{}).pendingPauseRequest_);
    const auto pause = apply(app::OutputControlReady{context});
    REQUIRE(pause.pendingPauseRequest_);
    CHECK(apply(app::OutputControlReady{context}).revision_ == pause.revision_);
    const app::PlaybackStarted started{context, time_.now(), 75};
    apply(app::BufferingStarted{context});
    const auto ready = apply(started);
    CHECK(ready.revision_ > pause.revision_);
    CHECK(ready.pendingPauseRequest_ == pause.pendingPauseRequest_);
    const auto released = apply(app::PlaybackPaused{
        context, *pause.pendingPauseRequest_, {app::ReleasedOutput{checkpoint_at(started, time_.now(), 0)}}});
    CHECK(released.positionMs_ == 75);
    CHECK_FALSE(released.session_);
    CHECK_FALSE(released.pendingPauseRequest_);
}

TEST_CASE_METHOD(PlayerClockFixture, "resume waits for the fate of the physical output", "[application][clock]")
{
    const auto old         = load();
    const auto actualStart = start(old, 0);
    auto       output      = audio::make_null_audio_output();
    REQUIRE(output->open({}, {.sampleRate_ = 48000}));
    REQUIRE(output->start());
    REQUIRE(apply(tick(old, 400)).positionMs_ == 400);
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest_);
    const auto lastQueued = tick(old, 450);
    REQUIRE(output->pause());
    output->close();
    const app::PlaybackPaused released{
        old, *pause.pendingPauseRequest_, {app::ReleasedOutput{checkpoint_at(actualStart, time_.now(), 400)}}};
    const auto waiting = apply(app::ResumeCommand{});
    REQUIRE(waiting.state_ == app::PlaybackState::Buffering);
    CHECK(waiting.intent_ == app::PlaybackIntent::Play);
    CHECK(waiting.pendingPauseRequest_ == pause.pendingPauseRequest_);
    expect_ignored(lastQueued);
    CHECK_FALSE(output->start()); /* Cannot resume a closed device in place. */
    const auto reopen = apply(released);
    REQUIRE(reopen.state_ == app::PlaybackState::Resolving);
    CHECK(reopen.intent_ == app::PlaybackIntent::Play);
    CHECK(reopen.positionMs_ == 400);
    CHECK(reopen.session_ != old.session_);
    CHECK(reopen.generation_ > old.generation_);
    CHECK(old.cancellation_.is_cancelled());
    CHECK_FALSE(reopen.pendingPauseRequest_);
    CHECK(apply(released).revision_ == reopen.revision_);
    REQUIRE(output->open({}, {.sampleRate_ = 48000}));
    REQUIRE(output->start());
    start(player_.event_context(), 400);
}

TEST_CASE_METHOD(PlayerClockFixture, "a terminal output result survives a racing pause after the anchor",
                 "[application][clock]")
{
    const auto context     = load(90000);
    const auto actualStart = start(context, 89995);
    const auto held        = apply(app::PauseCommand{});
    REQUIRE(held.pendingPauseRequest_);
    if (GENERATE(false, true))
    {
        apply(app::PlaybackPaused{context, *held.pendingPauseRequest_, {app::RetainedOutput{}}});
    }
    SECTION("drained")
    {
        const auto ended =
            apply(app::PlaybackEnded{context, app::DrainedOutput{clock_at(context, time_.now(), 89995, 0)}});
        CHECK(ended.state_ == app::PlaybackState::Paused);
        CHECK(ended.positionMs_ == 89995); /* No measured end; use the last confirmed position, not the hint. */
        CHECK_FALSE(ended.durationMeasured_);
        CHECK_FALSE(ended.session_);
        CHECK(ended.atConfirmedEnd_);
        CHECK(apply(app::ResumeCommand{}).state_ == app::PlaybackState::Stopped);
    }
    SECTION("failed")
    {
        const auto failed = apply(app::PlaybackFailed{
            context,
            {.error_          = {.code_        = domain::ErrorCode::DecodeFailed,
                                 .messageKey_  = "test.decode_failed",
                                 .source_      = held.source_,
                                 .safeDetails_ = {}},
              .sourceSeekable_ = false,
              .checkpoint_     = checkpoint_at(actualStart, time_.now(), 0)}
        });
        CHECK(failed.state_ == app::PlaybackState::Failed);
        CHECK(failed.intent_ == app::PlaybackIntent::Pause);
        REQUIRE(failed.error_);
        CHECK(failed.error_->code_ == domain::ErrorCode::DecodeFailed);
        CHECK(failed.positionMs_ == 89995);
        CHECK(apply(app::PlayCommand{}).state_ == app::PlaybackState::Resolving);
        CHECK_FALSE(apply(app::BufferingStarted{player_.event_context()}).canSeek_);
    }
    CHECK(context.cancellation_.is_cancelled());
    CHECK_FALSE(player_.snapshot().pipelineRetained_);
    const auto revision = player_.snapshot().revision_;
    CHECK(apply(app::PlaybackPaused{context, *held.pendingPauseRequest_, {app::RetainedOutput{}}}).revision_ ==
          revision);
}

TEST_CASE_METHOD(PlayerClockFixture, "a measured output drain wins over pending control acknowledgements",
                 "[application][clock]")
{
    const auto context = load(std::nullopt);
    start(context, 89995);
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest_);
    const bool resume = GENERATE(false, true);
    if (resume)
    {
        REQUIRE(apply(app::PlayCommand{}).state_ == app::PlaybackState::Buffering);
    }
    const auto end = apply(app::PlaybackEnded{
        context, app::DrainedOutput{clock_at(context, time_.now(), 89995, 0), 90000}
    });
    CHECK(end.state_ == (resume ? app::PlaybackState::Stopped : app::PlaybackState::Paused));
    CHECK(end.positionMs_ == (resume ? 0U : 90000U));
    CHECK(end.durationMs_ == 90000);
    CHECK_FALSE(end.session_);
    CHECK(apply(app::PlaybackPaused{context, *pause.pendingPauseRequest_, {app::ReleasedOutput{}}}).revision_ ==
          end.revision_);
}

TEST_CASE_METHOD(PlayerClockFixture, "release and failure settle the same output regardless of delivery order",
                 "[application][clock]")
{
    const auto context     = load(90000);
    const auto actualStart = start(context, 30000);
    const auto pause       = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest_);
    if (GENERATE(false, true))
    {
        apply(app::ResumeCommand{});
    }
    const auto                before = player_.snapshot();
    const app::PlaybackFailed fatal{
        context,
        {.error_          = {.code_        = domain::ErrorCode::DecodeFailed,
                             .messageKey_  = "test.decode_failed",
                             .source_      = before.source_,
                             .operation_   = context.operation_,
                             .safeDetails_ = {}},
          .sourceSeekable_ = false,
          .checkpoint_     = checkpoint_at(actualStart, time_.now(), 0)}
    };
    const app::PlaybackPaused receipt{context, *pause.pendingPauseRequest_, {fatal.failure_}};
    CHECK(apply(app::PlaybackPaused{context, app::PauseRequestId{0}, {fatal.failure_}}).revision_ == before.revision_);
    CHECK(player_.snapshot().pendingPauseRequest_ == pause.pendingPauseRequest_);
    if (GENERATE(false, true))
    {
        apply(receipt);
        apply(fatal);
    }
    else
    {
        apply(fatal);
        apply(receipt);
    }
    const auto settled = player_.snapshot();
    REQUIRE(settled.state_ == app::PlaybackState::Failed);
    CHECK(settled.revision_ == before.revision_ + 1);
    CHECK(settled.intent_ == before.intent_);
    CHECK(settled.positionMs_ == 30000);
    REQUIRE(settled.error_);
    CHECK(settled.error_->messageKey_ == "test.decode_failed");
    CHECK(settled.error_->operation_ == context.operation_);
    CHECK_FALSE(settled.pendingPauseRequest_);
    CHECK(context.cancellation_.is_cancelled());
    apply(app::PlayCommand{});
    const auto retry = apply(app::BufferingStarted{player_.event_context()});
    CHECK_FALSE(retry.canSeek_);
    CHECK(apply(receipt).revision_ == retry.revision_);
    CHECK(apply(fatal).revision_ == retry.revision_);
}

TEST_CASE_METHOD(PlayerClockFixture, "a drain delivered before the start waits for its anchor", "[application][clock]")
{
    const auto ctx = load(std::nullopt);
    apply(app::BufferingStarted{ctx});
    apply(app::OutputControlReady{ctx});
    const app::PlaybackStarted started{ctx, time_.now(), 0};
    time_.advance_by(100ms);
    app::DrainedOutput output{clock_at(ctx, time_.now(), 0, 100), 100};
    if (GENERATE(false, true))
    {
        output.start_ = started.reference();
    }
    const app::PlaybackEnded eof{ctx, output};
    const auto               pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest_);
    const app::PlaybackPaused receipt{ctx, *pause.pendingPauseRequest_, {eof.drain_}};
    if (GENERATE(false, true))
    {
        apply(receipt);
        apply(eof);
    }
    else
    {
        apply(eof);
        apply(receipt);
    }
    CHECK(player_.snapshot().revision_ == pause.revision_);
    CHECK(player_.snapshot().pendingPauseRequest_ == pause.pendingPauseRequest_);
    CHECK_FALSE(player_.snapshot().atConfirmedEnd_);
    const bool resume  = GENERATE(false, true); /* Use the intent at settlement, not when the drain was queued. */
    const auto before  = resume ? apply(app::ResumeCommand{}) : pause;
    const auto settled = apply(started);
    CHECK(settled.revision_ == before.revision_ + 1);
    CHECK(settled.state_ == (resume ? app::PlaybackState::Stopped : app::PlaybackState::Paused));
    CHECK(settled.atConfirmedEnd_ == !resume);
    CHECK(settled.durationMs_ == 100);
    CHECK_FALSE(settled.pendingPauseRequest_);
    CHECK_FALSE(settled.session_);
    CHECK(apply(receipt).revision_ == settled.revision_);
}

TEST_CASE_METHOD(PlayerClockFixture, "a deferred output drain cannot end a replacement pipeline",
                 "[application][clock]")
{
    const auto               old      = load(std::nullopt);
    const auto               buffered = apply(app::BufferingStarted{old});
    const app::PlaybackEnded eof{
        old, app::DrainedOutput{clock_at(old, time_.now(), 0, 100), 100}
    };
    REQUIRE(apply(eof).revision_ == buffered.revision_);
    SECTION("stop and replay")
    {
        apply(app::StopCommand{});
        apply(app::PlayCommand{});
    }
    SECTION("load a different item")
    {
        load(std::nullopt);
    }
    SECTION("failure and retry")
    {
        apply(app::PlaybackFailed{old,
                                  {.error_ = {.code_        = domain::ErrorCode::DecodeFailed,
                                              .messageKey_  = "test.decode_failed",
                                              .safeDetails_ = {}}}});
        apply(app::PlayCommand{});
    }
    SECTION("a seek supersedes this output under the same session")
    {
        const auto seek = apply(app::SeekCommand{50});
        const auto next = player_.event_context();
        apply(app::BufferingStarted{next});
        REQUIRE(apply(seek_start(next, seek, 50)).state_ == app::PlaybackState::Playing);
        CHECK(apply(eof).state_ == app::PlaybackState::Playing);
        return;
    }
    const auto next = player_.event_context();
    REQUIRE(next.generation_ != old.generation_);
    start(next, 0);
    const auto playing = player_.snapshot();
    CHECK_FALSE(playing.durationMeasured_);
    CHECK(apply(eof).revision_ == playing.revision_);
}

TEST_CASE_METHOD(PlayerClockFixture, "an interruption first delivered after a newer resume does not pause output",
                 "[application][clock]")
{
    const auto ctx         = load();
    const auto actualStart = start(ctx, 0);
    const auto pause       = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest_);
    const auto held = apply(app::PlaybackPaused{ctx, *pause.pendingPauseRequest_, {app::RetainedOutput{}}});
    const app::PlaybackPaused interrupt{
        ctx, std::nullopt, {app::RetainedOutput{}, app::DeviceInterruption{1, held.resumeEpoch_}}
    };
    const bool delayed = GENERATE(false, true);
    if (!delayed)
    {
        CHECK(apply(interrupt).revision_ == held.revision_);
    }
    const auto resumed = apply(app::ResumeCommand{});
    REQUIRE(resumed.state_ == app::PlaybackState::Playing);
    CHECK(resumed.resumeEpoch_ != held.resumeEpoch_); /* All of these controls may share the same monotonic tick. */
    CHECK(apply(interrupt).revision_ == resumed.revision_);
    CHECK(player_.snapshot().state_ == app::PlaybackState::Playing);
    SECTION("only an issued resume epoch can consume an interruption sequence")
    {
        const app::DeviceInterruption unissued{2, app::ResumeEpoch{resumed.resumeEpoch_.value() + 1}};
        REQUIRE_FALSE(player_.handle(app::PlaybackPaused{
            ctx, std::nullopt, {app::ReleasedOutput{checkpoint_at(actualStart, time_.now(), 0)}, unissued}
        }));
        CHECK(player_.snapshot().revision_ == resumed.revision_);
        const app::DeviceInterruption current{2, resumed.resumeEpoch_};
        const auto                    fresh = apply(app::PlaybackPaused{
            ctx, std::nullopt, {app::RetainedOutput{}, current}
        });
        CHECK(fresh.state_ == app::PlaybackState::Paused);
        CHECK(fresh.intent_ == app::PlaybackIntent::Pause);
    }
    SECTION("a superseded release still invalidates the old device, without undoing resume")
    {
        const app::DeviceInterruption previous{2, held.resumeEpoch_};
        const auto                    retry = apply(app::PlaybackPaused{
            ctx, std::nullopt, {app::ReleasedOutput{checkpoint_at(actualStart, time_.now(), 0)}, previous}
        });
        CHECK(retry.state_ == app::PlaybackState::Resolving);
        CHECK(retry.intent_ == app::PlaybackIntent::Play);
        CHECK(retry.generation_ != ctx.generation_);
        CHECK(retry.resumeEpoch_ == app::ResumeEpoch{0});
        CHECK(ctx.cancellation_.is_cancelled());
        CHECK(apply(interrupt).revision_ == retry.revision_);
    }
    SECTION("terminal evidence still settles against the newer intent")
    {
        const app::DeviceInterruption previous{2, held.resumeEpoch_};
        const auto                    end = apply(app::PlaybackPaused{
            ctx,
            std::nullopt,
            {app::PlaybackDrain{app::DrainedOutput{clock_at(ctx, time_.now(), 0, 100), 100}}, previous}
        });
        CHECK(end.state_ == app::PlaybackState::Stopped);
        CHECK(end.durationMeasured_);
        CHECK(end.durationMs_ == 100);
    }
}

TEST_CASE_METHOD(PlayerClockFixture, "a positive relative seek at EOF is a no-op even without an end position",
                 "[application][clock]")
{
    const auto ctx = load(std::nullopt);
    start(ctx, 0);
    apply(tick(ctx, 88000));
    apply(app::PauseCommand{});
    const auto ended = apply(app::PlaybackEnded{ctx, app::DrainedOutput{clock_at(ctx, time_.now(), 0, 88000)}});
    REQUIRE(ended.atConfirmedEnd_);
    REQUIRE_FALSE(ended.durationMs_);
    const auto forward = apply(app::SeekByCommand{10000});
    CHECK(forward.revision_ == ended.revision_);
    CHECK(forward.positionMs_ == 88000);
    CHECK(forward.atConfirmedEnd_);
    SECTION("direct resume completes natural end")
    {
        CHECK(apply(app::ResumeCommand{}).state_ == app::PlaybackState::Stopped);
    }
    SECTION("stepping back explicitly selects a new position")
    {
        const auto back = apply(app::SeekByCommand{-10000});
        CHECK(back.positionMs_ == 78000);
        CHECK_FALSE(back.atConfirmedEnd_);
        CHECK(apply(app::ResumeCommand{}).state_ == app::PlaybackState::Resolving);
        start(player_.event_context(), 78000);
    }
}

TEST_CASE_METHOD(PlayerClockFixture, "one device release racing a pause receipt obeys the observed resume",
                 "[application][clock]")
{
    const auto ctx         = load();
    const auto actualStart = start(ctx, 0);
    const auto pause       = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest_);
    const auto                    resume      = apply(app::ResumeCommand{});
    const bool                    afterResume = GENERATE(false, true);
    const app::DeviceInterruption loss{1, afterResume ? resume.resumeEpoch_ : pause.resumeEpoch_};
    const app::OutputPauseResult  facts{app::ReleasedOutput{checkpoint_at(actualStart, time_.now(), 0)},
                                        loss}; /* One physical loss; two delivery paths. */
    const app::PlaybackPaused     notice{ctx, std::nullopt, facts};
    const app::PlaybackPaused     receipt{ctx, *pause.pendingPauseRequest_, facts};
    const bool                    receiptFirst = GENERATE(false, true);
    const auto                    settled      = apply(receiptFirst ? receipt : notice);
    CHECK(apply(receiptFirst ? notice : receipt).revision_ == settled.revision_);
    CHECK(settled.revision_ == resume.revision_ + 1);
    CHECK(settled.state_ == (afterResume ? app::PlaybackState::Paused : app::PlaybackState::Resolving));
    CHECK(settled.intent_ == (afterResume ? app::PlaybackIntent::Pause : app::PlaybackIntent::Play));
    CHECK(settled.session_.has_value() == !afterResume);
    CHECK_FALSE(settled.pendingPauseRequest_);
    CHECK(ctx.cancellation_.is_cancelled());
}

TEST_CASE_METHOD(PlayerClockFixture, "a retained interruption and its receipt settle distinct control facts",
                 "[application][clock]")
{
    const auto ctx = load();
    start(ctx, 0);
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest_);
    const auto                   resume  = apply(app::ResumeCommand{});
    const bool                   current = GENERATE(false, true);
    const app::OutputPauseResult facts{
        app::RetainedOutput{},
        app::DeviceInterruption{1, current ? resume.resumeEpoch_ : pause.resumeEpoch_}
    };
    const app::PlaybackPaused notice{ctx, std::nullopt, facts};
    const app::PlaybackPaused receipt{ctx, *pause.pendingPauseRequest_, facts};
    REQUIRE_FALSE(player_.handle(app::PlaybackPaused{ctx, std::nullopt, {app::RetainedOutput{}}}));
    CHECK(apply(app::PlaybackPaused{ctx, app::PauseRequestId{0}, facts}).revision_ == resume.revision_);
    if (GENERATE(false, true))
    {
        CHECK(apply(notice).pendingPauseRequest_ == pause.pendingPauseRequest_);
    }
    const auto settled = apply(receipt);
    CHECK_FALSE(settled.pendingPauseRequest_);
    CHECK(settled.intent_ == (current ? app::PlaybackIntent::Pause : app::PlaybackIntent::Play));
    CHECK(settled.state_ == (current ? app::PlaybackState::Paused : app::PlaybackState::Playing));
    CHECK(apply(notice).revision_ == settled.revision_);
    CHECK(apply(receipt).revision_ == settled.revision_);
}

TEST_CASE_METHOD(PlayerClockFixture, "stepping back from unmeasured EOF can select zero before the first clock tick",
                 "[application][clock]")
{
    const auto ctx = load(std::nullopt);
    start(ctx, 0);
    apply(app::PauseCommand{});
    const auto end = apply(app::PlaybackEnded{ctx, app::DrainedOutput{clock_at(ctx, time_.now(), 0, 0)}});
    REQUIRE(end.atConfirmedEnd_);
    REQUIRE(end.positionMs_ == 0);
    REQUIRE_FALSE(end.durationMs_);
    CHECK(apply(app::SeekByCommand{0}).revision_ == end.revision_);
    CHECK(apply(app::SeekByCommand{10000}).revision_ == end.revision_);
    const auto back = apply(app::SeekByCommand{-10000});
    CHECK_FALSE(back.atConfirmedEnd_);
    CHECK(back.revision_ == end.revision_ + 1);
    REQUIRE(apply(app::ResumeCommand{}).state_ == app::PlaybackState::Resolving);
    start(player_.event_context(), 0);
}

TEST_CASE_METHOD(PlayerClockFixture, "exact consumption below a held estimate still constrains the drain",
                 "[application][clock]")
{
    const auto ctx = load(std::nullopt);
    start(ctx, 89995);
    audio::AudioClock clock{ctx.session_, ctx.generation_, 1000, 89995, time_.now()};
    REQUIRE(clock.set_running(true, time_.now()));
    time_.advance_by(10ms);
    REQUIRE(clock.observe({ctx.session_, ctx.generation_, 11, {.precise_ = false}, time_.now()}));
    const auto est = apply(app::PlaybackClockUpdated{ctx, clock.snapshot()});
    REQUIRE(est.positionMs_ == 90006);
    time_.advance_by(10ms);
    REQUIRE(clock.observe({
        ctx.session_, ctx.generation_, 11, {.renderedFrames_ = 9, .queuedFrames_ = 2, .precise_ = true},
           time_.now()
    }));
    CHECK_FALSE(clock.snapshot().precise_); /* The display is held at the previous estimate, not 90004. */
    CHECK(clock.snapshot().confirmedPositionMs_ == 90004);
    const app::PlaybackClockUpdated exact{ctx, clock.snapshot()};
    time_.advance_by(1ms);
    const bool viaReceipt = GENERATE(false, true);
    if (GENERATE(false, true))
    {
        CHECK(apply(exact).revision_ == est.revision_);
    }
    const auto paused = apply(app::PauseCommand{});
    CHECK(paused.positionMs_ == est.positionMs_);
    const app::PlaybackEnded eof{
        ctx, app::DrainedOutput{clock.snapshot(), 90000}
    };
    const auto before = player_.snapshot();
    REQUIRE(before.pendingPauseRequest_);
    const auto end =
        viaReceipt ? apply(app::PlaybackPaused{ctx, *before.pendingPauseRequest_, {eof.drain_}}) : apply(eof);
    REQUIRE(end.atConfirmedEnd_);
    CHECK(end.revision_ == before.revision_ + 1);
    CHECK_FALSE(end.durationMeasured_);
    CHECK_FALSE(end.durationMs_);
    CHECK(end.positionMs_ == est.positionMs_);
    CHECK(apply(exact).revision_ == end.revision_);
}

TEST_CASE_METHOD(PlayerClockFixture, "drain saves the confirmed floor even when the display froze behind it",
                 "[application][clock]")
{
    const auto ctx = load(1500);
    start(ctx, 1000);
    audio::AudioClock clock{ctx.session_, ctx.generation_, 1000, 1000, time_.now()};
    REQUIRE(clock.set_running(true, time_.now()));
    time_.advance_by(1100ms);
    REQUIRE(clock.observe({
        ctx.session_, ctx.generation_, 1100, {.renderedFrames_ = 1100, .precise_ = true},
           time_.now()
    }));
    const app::PlaybackClockUpdated exact{ctx, clock.snapshot()};
    REQUIRE(exact.clock_.confirmedPositionMs_ == 2100);
    const auto pause = apply(app::PauseCommand{});
    CHECK(apply(exact).revision_ == pause.revision_ + 1); /* Revokes the 1500 ms hint without moving the display. */
    CHECK(player_.snapshot().positionMs_ == 1000);
    const auto measured = GENERATE(std::optional<std::uint32_t>{}, std::optional{1800U});
    const auto end      = apply(app::PlaybackEnded{
        ctx, app::DrainedOutput{clock.snapshot(), measured}
    });
    CHECK(end.positionMs_ == 2100);
    CHECK(end.atConfirmedEnd_);
    CHECK_FALSE(end.durationMeasured_);
    CHECK_FALSE(end.durationMs_);
    REQUIRE(end.currentItem_);
    const auto next = apply(app::SwitchSourceCommand{*end.currentItem_, domain::SourceId{domain::Uuid::random_v4()},
                                                     app::SwitchStartMode::FromCurrentPosition});
    REQUIRE(next.pendingSourceSwitch_);
    CHECK(next.pendingSourceSwitch_->targetPositionMs_ == 2100);
}

TEST_CASE_METHOD(PlayerClockFixture, "exact frame fixture counts only frames since the media anchor",
                 "[application][clock]")
{
    const auto ctx     = load();
    const auto initial = clock_at(ctx, time_.now(), 89995, 0);
    CHECK(initial.renderedFrames_ == 0);
    CHECK(initial.positionMs_ == 89995);
    const auto next = clock_at(ctx, time_.now() + 5ms, 89995, 5);
    CHECK(next.renderedFrames_ == 5);
    CHECK(next.confirmedPositionMs_ == 90000);
}

TEST_CASE_METHOD(PlayerClockFixture, "only a fresh clock of the paused output can constrain its end",
                 "[application][clock]")
{
    const auto ctx = load(std::nullopt);
    start(ctx, 0);
    const auto estimate = tick(ctx, 200);
    apply(estimate);
    auto exact                        = tick(ctx, 190);
    exact.clock_.confirmedPositionMs_ = 190;
    const auto pause                  = apply(app::PauseCommand{});
    SECTION("another generation")
    {
        ++exact.clock_.generation_;
    }
    SECTION("sampled in the future")
    {
        exact.clock_.sampledAt_ += 1ms;
    }
    SECTION("not newer than the accepted observation")
    {
        exact.clock_.sampledAt_ -= 50ms;
    }
    SECTION("contradictory confirmed position")
    {
        exact.clock_.positionMs_ = 180;
    }
    CHECK(apply(exact).revision_ == pause.revision_);
    CHECK(player_.snapshot().positionMs_ == estimate.clock_.positionMs_);
    const auto end = apply(app::PlaybackEnded{
        ctx, app::DrainedOutput{estimate.clock_, 185}
    });
    CHECK(end.durationMeasured_);
    CHECK(end.durationMs_ == 185);
}

TEST_CASE_METHOD(PlayerClockFixture,
                 "a late confirmed checkpoint drives navigation without advancing the frozen display",
                 "[application][clock]")
{
    const auto        ctx         = load(1500);
    const auto        actualStart = start(ctx, 1000);
    audio::AudioClock clock{ctx.session_, ctx.generation_, 1000, 1000, time_.now()};
    REQUIRE(clock.set_running(true, time_.now()));
    time_.advance_by(1100ms);
    REQUIRE(clock.observe({
        ctx.session_, ctx.generation_, 1100, {.renderedFrames_ = 1100, .precise_ = true},
           time_.now()
    }));
    const app::PlaybackClockUpdated exact{ctx, clock.snapshot()};
    time_.advance_by(1ms);
    const bool sampleFirst = GENERATE(false, true);
    if (sampleFirst)
    {
        REQUIRE(apply(exact).positionMs_ == 2100);
    }
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest_);
    const auto held = apply(exact);
    CHECK(held.state_ == app::PlaybackState::Paused);
    CHECK(held.positionMs_ == pause.positionMs_);
    CHECK(held.positionMs_ == (sampleFirst ? 2100U : 1000U));
    CHECK_FALSE(held.durationMs_);
    CHECK_FALSE(held.durationMeasured_);
    CHECK(held.revision_ == pause.revision_ + (sampleFirst ? 0 : 1)); /* Publish a revocation, not frozen progress. */
    CHECK(apply(exact).revision_ == held.revision_);
    SECTION("release, then resume at the audible checkpoint")
    {
        const auto released = apply(app::PlaybackPaused{
            ctx, *pause.pendingPauseRequest_, {app::ReleasedOutput{app::OutputCheckpoint{actualStart, exact.clock_}}}});
        CHECK(released.positionMs_ == 2100);
        CHECK(apply(app::ResumeCommand{}).positionMs_ == 2100);
    }
    SECTION("failure and retry")
    {
        const app::PlaybackFailure failure{
            .error_      = {.code_ = domain::ErrorCode::DecodeFailed, .messageKey_ = "test.failed", .safeDetails_ = {}},
            .checkpoint_ = app::OutputCheckpoint{actualStart, exact.clock_}
        };
        CHECK(apply(app::PlaybackFailed{ctx, failure}).positionMs_ == 2100);
        CHECK(apply(app::PlayCommand{}).positionMs_ == 2100);
    }
    SECTION("same-position switch")
    {
        const auto candidate =
            apply(app::SwitchSourceCommand{*held.currentItem_, domain::SourceId{domain::Uuid::random_v4()},
                                           app::SwitchStartMode::FromCurrentPosition});
        REQUIRE(candidate.pendingSourceSwitch_);
        CHECK(candidate.pendingSourceSwitch_->targetPositionMs_ == 2100);
    }
    SECTION("absolute seek is not clipped to a disproven hint")
    {
        CHECK(apply(app::SeekCommand{2200}).positionMs_ == 2200);
    }
    SECTION("relative seek uses the audible checkpoint, not an older display")
    {
        CHECK(apply(app::SeekByCommand{100}).positionMs_ == 2200);
    }
}

TEST_CASE_METHOD(PlayerClockFixture, "delivery expiry cannot strand the matching physical pause receipt",
                 "[application][clock]")
{
    const auto ctx = load();
    start(ctx, 0);
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest_);
    const auto resume        = apply(app::ResumeCommand{});
    auto       receiptCtx    = ctx;
    const auto producer      = ctx.cancellation_.child();
    receiptCtx.cancellation_ = producer.observe();
    receiptCtx.deadline_     = time_.now() + 10ms;
    const app::PlaybackStarted committed{receiptCtx, time_.now(), 0};
    const bool                 late      = GENERATE(false, true);
    const bool                 cancelled = GENERATE(false, true);
    app::OutputPauseResult     result{app::ReleasedOutput{checkpoint_at(committed, time_.now(), 0)}};
    auto                       expected = app::PlaybackState::Resolving;
    SECTION("release and rebuild from the user's later resume")
    {
    }
    SECTION("retained pause acknowledges once and permits the later resume")
    {
        result.output_ = app::RetainedOutput{};
        expected       = app::PlaybackState::Playing;
    }
    SECTION("drain instead of pause")
    {
        result.output_ = app::PlaybackDrain{
            app::DrainedOutput{clock_at(ctx, time_.now(), 0, 0), 0}
        };
        expected = app::PlaybackState::Stopped;
    }
    SECTION("failure instead of pause")
    {
        result.output_ = app::PlaybackFailure{
            .error_      = {.code_ = domain::ErrorCode::DecodeFailed, .messageKey_ = "test.failed", .safeDetails_ = {}},
            .checkpoint_ = checkpoint_at(committed, time_.now(), 0)
        };
        expected = app::PlaybackState::Failed;
    }
    const app::PlaybackPaused receipt{receiptCtx, *pause.pendingPauseRequest_, result};
    if (cancelled)
    {
        producer.cancel(); /* Cancels the producer's work, not the already performed pause or later user resume. */
    }
    time_.advance_by(late ? 11ms : 9ms);
    auto invalid     = receipt;
    invalid.request_ = app::PauseRequestId{0};
    CHECK(apply(invalid).revision_ == resume.revision_);
    invalid = receipt;
    ++invalid.context_.generation_;
    CHECK(apply(invalid).revision_ == resume.revision_);
    invalid = receipt;
    invalid.context_.operation_.reset();
    CHECK(apply(invalid).revision_ == resume.revision_);
    const auto settled = apply(receipt);
    CHECK_FALSE(settled.pendingPauseRequest_);
    CHECK(settled.state_ == expected);
    CHECK(settled.revision_ == resume.revision_ + 1);
    CHECK(ctx.cancellation_.is_cancelled() == (expected != app::PlaybackState::Playing));
    if (expected == app::PlaybackState::Resolving)
    {
        CHECK(settled.session_ != ctx.session_);
        CHECK(settled.generation_ != ctx.generation_);
    }
    CHECK(apply(receipt).revision_ == settled.revision_);
}

TEST_CASE_METHOD(PlayerClockFixture, "a verified early start can acknowledge an existing pause before buffering",
                 "[application][clock]")
{
    const auto ctx = load();
    CHECK_FALSE(apply(app::PauseCommand{}).pendingPauseRequest_);
    const auto early = apply(app::PlaybackStarted{ctx, time_.now(), 100});
    REQUIRE(early.pendingPauseRequest_);
    CHECK(early.state_ == app::PlaybackState::Resolving);
    CHECK(early.positionMs_ == 0);
    const auto held = apply(app::PlaybackPaused{ctx, *early.pendingPauseRequest_, {app::RetainedOutput{}}});
    CHECK_FALSE(held.pendingPauseRequest_);
    const auto ready = apply(app::BufferingStarted{ctx});
    CHECK(ready.state_ == app::PlaybackState::Paused);
    CHECK(ready.positionMs_ == 100);
    CHECK_FALSE(ready.pendingPauseRequest_);
    CHECK(apply(app::ResumeCommand{}).state_ == app::PlaybackState::Playing);
}

TEST_CASE_METHOD(PlayerClockFixture, "staged start admission depends on its delivery not the later buffering phase",
                 "[application][clock]")
{
    const auto ctx = load();
    apply(app::OutputControlReady{ctx});
    auto       producer    = ctx;
    const auto work        = ctx.cancellation_.child();
    producer.cancellation_ = work.observe();
    const bool cancel      = GENERATE(false, true);
    if (!cancel)
    {
        producer.deadline_ = time_.now() + 10ms;
    }
    time_.advance_by(9ms);
    const app::PlaybackStarted started{producer, time_.now(), 100};
    const bool                 onTime = GENERATE(false, true);
    if (onTime)
    {
        apply(started);
    }
    time_.advance_by(2ms);
    if (cancel)
    {
        work.cancel();
    }
    if (!onTime)
    {
        apply(started);
    }
    /* Redelivery under a live budget must not upgrade a late first delivery. */
    auto duplicate     = started;
    duplicate.context_ = ctx;
    const auto waiting = player_.snapshot();
    CHECK(apply(duplicate).revision_ == waiting.revision_);
    CHECK(apply(app::BufferingStarted{producer}).revision_ == waiting.revision_);
    const bool sampled = GENERATE(false, true);
    if (sampled)
    {
        audio::AudioClock clock{ctx.session_, ctx.generation_, 1000, 100, started.startedAt_};
        REQUIRE(clock.set_running(true, started.startedAt_));
        REQUIRE(clock.observe({ctx.session_, ctx.generation_, 2, {}, time_.now()}));
        CHECK(apply(app::PlaybackClockUpdated{ctx, clock.snapshot()}).revision_ == waiting.revision_);
    }
    const auto ready = apply(app::BufferingStarted{ctx});
    CHECK(ready.state_ == (onTime ? app::PlaybackState::Playing : app::PlaybackState::Buffering));
    CHECK(ready.positionMs_ == (onTime ? (sampled ? 102 : 100) : 0));
    CHECK(ready.intent_ == app::PlaybackIntent::Play);
    CHECK_FALSE(ready.pendingPauseRequest_);
    CHECK(apply(app::BufferingStarted{ctx}).revision_ == ready.revision_);
}

TEST_CASE_METHOD(PlayerClockFixture, "a late physical start must issue the user's pause in either order",
                 "[application][clock]")
{
    const auto ctx            = load();
    const bool bufferingFirst = GENERATE(false, true);
    if (bufferingFirst)
    {
        apply(app::BufferingStarted{ctx});
    }
    auto       producer    = ctx;
    const auto work        = ctx.cancellation_.child();
    producer.cancellation_ = work.observe();
    producer.deadline_     = time_.now() + 10ms;
    const app::PlaybackStarted started{producer, time_.now(), 100};
    if (GENERATE(false, true))
    {
        work.cancel();
    }
    else
    {
        time_.advance_by(11ms);
    }
    if (GENERATE(false, true))
    {
        CHECK_FALSE(apply(app::PauseCommand{}).pendingPauseRequest_);
        auto stale = started;
        ++stale.context_.generation_;
        CHECK_FALSE(apply(stale).pendingPauseRequest_);
        apply(started);
    }
    else
    {
        const auto observed = apply(started);
        REQUIRE(observed.state_ != app::PlaybackState::Playing);
        apply(app::PauseCommand{});
    }
    const auto paused = player_.snapshot();
    CHECK(paused.intent_ == app::PlaybackIntent::Pause);
    CHECK(paused.state_ != app::PlaybackState::Playing);
    CHECK(paused.pipelineRetained_);
    REQUIRE(paused.pendingPauseRequest_);
    CHECK(apply(started).revision_ == paused.revision_);
    CHECK(apply(app::PauseCommand{}).pendingPauseRequest_ == paused.pendingPauseRequest_);
    const auto held = apply(app::PlaybackPaused{producer, paused.pendingPauseRequest_, {app::RetainedOutput{}}});
    CHECK_FALSE(held.pendingPauseRequest_);
    CHECK(held.state_ == app::PlaybackState::Paused);
    const auto resumed = apply(app::ResumeCommand{});
    CHECK(resumed.state_ == (bufferingFirst ? app::PlaybackState::Playing : app::PlaybackState::Buffering));
    if (!bufferingFirst)
    {
        CHECK(apply(app::BufferingStarted{ctx}).state_ == app::PlaybackState::Playing);
    }
}

TEST_CASE_METHOD(PlayerClockFixture, "a retained resume authorizes an earlier physical start regardless of delivery",
                 "[application][clock]")
{
    const auto ctx      = load();
    const bool buffered = GENERATE(false, true);
    if (buffered)
    {
        apply(app::BufferingStarted{ctx});
    }
    apply(app::OutputControlReady{ctx});
    auto       producer    = ctx;
    const auto work        = ctx.cancellation_.child();
    producer.cancellation_ = work.observe();
    producer.deadline_     = time_.now() + 10ms;
    time_.advance_by(1ms);
    const app::PlaybackStarted start{producer, time_.now(), 100};
    const auto                 request = apply(app::PauseCommand{}).pendingPauseRequest_;
    REQUIRE(request);
    if (GENERATE(false, true))
    {
        work.cancel();
    }
    else
    {
        time_.advance_by(10ms);
    }
    enum class Delivery
    {
        Start,
        Resume,
        Ack
    };
    using enum Delivery;
    using Order      = std::array<Delivery, 3>;
    const auto order = GENERATE(Order{Start, Resume, Ack}, Order{Start, Ack, Resume}, Order{Resume, Start, Ack},
                                Order{Resume, Ack, Start}, Order{Ack, Start, Resume}, Order{Ack, Resume, Start});
    for (std::size_t i = 0; i < order.size(); ++i)
    {
        time_.advance_by(1ms);
        switch (order[i])
        {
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
        CHECK((player_.snapshot().state_ == app::PlaybackState::Playing) == (buffered && i + 1 == order.size()));
    }
    const auto ready = apply(app::BufferingStarted{ctx});
    CHECK(ready.state_ == app::PlaybackState::Playing);
    CHECK(ready.intent_ == app::PlaybackIntent::Play);
    CHECK(ready.positionMs_ == 100);
    CHECK(ready.generation_ == ctx.generation_);
    CHECK_FALSE(ready.pendingPauseRequest_);
    CHECK(apply(start).revision_ == ready.revision_);
}

TEST_CASE_METHOD(PlayerClockFixture, "an earlier resume is not authorization for a later expired start",
                 "[application][clock]")
{
    const auto ctx = load();
    apply(app::BufferingStarted{ctx});
    apply(app::OutputControlReady{ctx});
    const auto request = apply(app::PauseCommand{}).pendingPauseRequest_;
    REQUIRE(request);
    apply(app::ResumeCommand{});
    time_.advance_by(1ms);
    auto producer      = ctx;
    producer.deadline_ = time_.now() + 1ms;
    const app::PlaybackStarted start{producer, time_.now(), 100};
    time_.advance_by(2ms);
    const app::PlaybackPaused receipt{ctx, request, {app::RetainedOutput{}}};
    if (GENERATE(false, true))
    {
        apply(receipt);
        apply(start);
    }
    else
    {
        apply(start);
        apply(receipt);
    }
    CHECK(player_.snapshot().state_ == app::PlaybackState::Buffering);
    CHECK(player_.snapshot().positionMs_ == 0);
}

TEST_CASE_METHOD(PlayerClockFixture, "a same-tick start carries the resume epoch actually seen by the audio owner",
                 "[application][clock]")
{
    const auto ctx = load();
    apply(app::BufferingStarted{ctx});
    apply(app::OutputControlReady{ctx});
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest_);
    apply(app::PlaybackPaused{ctx, pause.pendingPauseRequest_, {app::RetainedOutput{}}});
    const auto resume                       = apply(app::ResumeCommand{});
    auto       producer                     = ctx;
    producer.deadline_                      = time_.now() + 1ms;
    const bool                 beforeResume = GENERATE(false, true);
    const app::PlaybackStarted start{
        producer, time_.now(), 100, std::nullopt, {}, beforeResume ? pause.resumeEpoch_ : resume.resumeEpoch_};
    time_.advance_by(2ms);
    auto invalid            = start;
    invalid.observedResume_ = app::ResumeEpoch{resume.resumeEpoch_.value() + 1};
    CHECK_FALSE(player_.handle(invalid));
    CHECK_FALSE(player_.handle(app::PlaybackEnded{
        ctx, app::DrainedOutput{clock_at(ctx, time_.now(), 100, 0), std::nullopt, invalid.reference()}
    }));
    CHECK(player_.snapshot().revision_ == resume.revision_);
    const auto result = apply(start);
    CHECK(result.state_ == (beforeResume ? app::PlaybackState::Playing : app::PlaybackState::Buffering));
    CHECK(result.positionMs_ == (beforeResume ? 100 : 0));
}

TEST_CASE_METHOD(PlayerClockFixture, "output closed before its first device sample can settle from its start anchor",
                 "[application][clock]")
{
    const auto        ctx = load();
    audio::AudioClock clock{ctx.session_, ctx.generation_, 1000, 100, time_.now()};
    const auto        preroll = clock.snapshot();
    time_.advance_by(1ms);
    const auto started = start(ctx, 100);
    REQUIRE(clock.set_running(true, started.startedAt_));
    time_.advance_by(1ms);
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest_);
    REQUIRE(clock.set_running(false, time_.now()));
    REQUIRE_FALSE(player_.handle(app::PlaybackPaused{
        ctx, pause.pendingPauseRequest_, {app::ReleasedOutput{app::OutputCheckpoint{started, preroll}}}}));
    CHECK(player_.snapshot().revision_ == pause.revision_);
    const app::OutputCheckpoint checkpoint{started, clock.snapshot()};
    SECTION("released")
    {
        apply(app::PlaybackPaused{ctx, pause.pendingPauseRequest_, {app::ReleasedOutput{checkpoint}}});
        CHECK(player_.snapshot().state_ == app::PlaybackState::Paused);
        CHECK_FALSE(player_.snapshot().atConfirmedEnd_);
    }
    SECTION("failed")
    {
        apply(app::PlaybackFailed{
            ctx,
            {.error_      = {.code_        = domain::ErrorCode::AudioDeviceUnavailable,
                             .messageKey_  = "test.device_lost",
                             .safeDetails_ = {}},
              .checkpoint_ = checkpoint}
        });
        CHECK(player_.snapshot().state_ == app::PlaybackState::Failed);
        REQUIRE(player_.snapshot().error_);
        CHECK(player_.snapshot().error_->code_ == domain::ErrorCode::AudioDeviceUnavailable);
    }
    SECTION("drained")
    {
        apply(app::PlaybackEnded{ctx, app::DrainedOutput{clock.snapshot()}});
        CHECK(player_.snapshot().atConfirmedEnd_);
        CHECK_FALSE(player_.snapshot().durationMeasured_);
    }
    CHECK(player_.snapshot().positionMs_ == 100);
    CHECK_FALSE(player_.snapshot().pendingPauseRequest_);
    CHECK_FALSE(player_.snapshot().pipelineRetained_);
}

TEST_CASE_METHOD(PlayerClockFixture, "release carries the audible checkpoint even if the periodic tick never arrived",
                 "[application][clock]")
{
    const auto ctx = load(GENERATE(1500U, 2150U));
    apply(app::BufferingStarted{ctx});
    apply(app::OutputControlReady{ctx});
    const app::PlaybackStarted started{ctx, time_.now(), 1000};
    audio::AudioClock          clock{ctx.session_, ctx.generation_, 1000, 1000, time_.now()};
    REQUIRE(clock.set_running(true, time_.now()));
    time_.advance_by(1100ms);
    REQUIRE(clock.observe({ctx.session_, ctx.generation_, 1200, {}, time_.now()}));
    time_.advance_by(1ms);
    REQUIRE(clock.observe({
        ctx.session_,
        ctx.generation_,
        1200,
        {.renderedFrames_ = 1100, .queuedFrames_ = 100, .precise_ = true},
        time_.now()
    }));
    REQUIRE(clock.set_running(false, time_.now()));
    REQUIRE(clock.snapshot().positionMs_ == 2200);
    REQUIRE(clock.snapshot().confirmedPositionMs_ == 2100);
    const app::PlaybackClockUpdated tick{ctx, clock.snapshot()};
    enum class Control
    {
        UserPause,
        UserResume,
        DeviceLoss
    };
    const auto                         control = GENERATE(Control::UserPause, Control::UserResume, Control::DeviceLoss);
    std::optional<app::PauseRequestId> request;
    if (control != Control::DeviceLoss)
    {
        request = apply(app::PauseCommand{}).pendingPauseRequest_;
        REQUIRE(request);
    }
    const bool resume = control == Control::UserResume;
    if (resume)
    {
        apply(app::ResumeCommand{});
    }
    const app::OutputCheckpoint checkpoint{started, clock.snapshot()};
    const bool                  failed = GENERATE(false, true);
    app::OutputPauseResult      result{app::ReleasedOutput{checkpoint}};
    if (control == Control::DeviceLoss)
    {
        result.interruption_ = app::DeviceInterruption{1, player_.snapshot().resumeEpoch_};
    }
    if (failed)
    {
        result.output_ = app::PlaybackFailure{
            .error_      = {.code_ = domain::ErrorCode::DecodeFailed, .messageKey_ = "test.failed", .safeDetails_ = {}},
            .checkpoint_ = checkpoint
        };
    }
    const app::PlaybackPaused receipt{ctx, request, result};

    enum class Delivery
    {
        Start,
        Clock,
        Release
    };
    using enum Delivery;
    using Order = std::array<Delivery, 3>;
    const auto order =
        GENERATE(Order{Start, Clock, Release}, Order{Start, Release, Clock}, Order{Clock, Start, Release},
                 Order{Clock, Release, Start}, Order{Release, Start, Clock}, Order{Release, Clock, Start});
    for (const auto delivery : order)
    {
        switch (delivery)
        {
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
    const auto saved = player_.snapshot();
    CHECK(saved.positionMs_ == 2100);
    CHECK_FALSE(saved.durationMs_);
    CHECK_FALSE(saved.durationMeasured_);
    CHECK_FALSE(saved.atConfirmedEnd_);
    CHECK_FALSE(saved.pendingPauseRequest_);
    CHECK(saved.state_ == (failed   ? app::PlaybackState::Failed
                           : resume ? app::PlaybackState::Resolving
                                    : app::PlaybackState::Paused));
    CHECK(apply(receipt).revision_ == saved.revision_);
    if (failed)
    {
        CHECK(apply(app::PlayCommand{}).positionMs_ == 2100);
    }
    else if (!resume)
    {
        CHECK(apply(app::ResumeCommand{}).positionMs_ == 2100);
    }
    CHECK(apply(tick).positionMs_ == 2100);
    REQUIRE(apply(app::BufferingStarted{player_.event_context()}).canSeek_);
    CHECK(apply(app::SeekCommand{3000}).positionMs_ == 3000);
}

TEST_CASE_METHOD(PlayerClockFixture, "reopening uses the last consumption sample rather than the peak display",
                 "[application][clock]")
{
    const auto        ctx     = load();
    const auto        started = start(ctx, 0);
    audio::AudioClock clock{ctx.session_, ctx.generation_, 1000, 0, started.startedAt_};
    REQUIRE(clock.set_running(true, started.startedAt_));
    time_.advance_by(1s);
    REQUIRE(clock.observe({ctx.session_, ctx.generation_, 1000, {}, time_.now()}));
    REQUIRE(apply(app::PlaybackClockUpdated{ctx, clock.snapshot()}).positionMs_ == 1000);
    time_.advance_by(1ms);
    REQUIRE(clock.observe({
        ctx.session_,
        ctx.generation_,
        1000,
        {.renderedFrames_ = 100, .queuedFrames_ = 900, .precise_ = true},
        time_.now()
    }));
    const auto queued = GENERATE(900U, 800U);
    time_.advance_by(1ms);
    REQUIRE(clock.observe({ctx.session_, ctx.generation_, 1000, {.queuedFrames_ = queued}, time_.now()}));
    REQUIRE(clock.set_running(false, time_.now()));
    const auto final = clock.snapshot();
    REQUIRE_FALSE(final.exactFrameCount_);
    CHECK(final.confirmedPositionMs_ == 100);
    const app::PlaybackClockUpdated tick{ctx, final};
    if (GENERATE(false, true))
    {
        CHECK(apply(tick).positionMs_ == 1000);
    }
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest_);
    const app::OutputCheckpoint checkpoint{started, final};
    const bool                  failed = GENERATE(false, true);
    if (failed)
    {
        apply(app::PlaybackFailed{
            ctx,
            {.error_ = {.code_ = domain::ErrorCode::DecodeFailed, .messageKey_ = "test.failed", .safeDetails_ = {}},
              .checkpoint_ = checkpoint}
        });
    }
    else
    {
        apply(app::PlaybackPaused{ctx, pause.pendingPauseRequest_, {app::ReleasedOutput{checkpoint}}});
    }
    const auto saved = player_.snapshot();
    CHECK(saved.state_ == (failed ? app::PlaybackState::Failed : app::PlaybackState::Paused));
    CHECK(saved.positionMs_ == 1000 - queued);
    CHECK(apply(tick).revision_ == saved.revision_);
    const auto retry = failed ? apply(app::PlayCommand{}) : apply(app::ResumeCommand{});
    CHECK(retry.positionMs_ == 1000 - queued);
}

TEST_CASE_METHOD(PlayerClockFixture, "a bad teardown checkpoint cannot consume a pause or overwrite the source",
                 "[application][clock]")
{
    const auto ctx     = load(1500);
    const auto started = start(ctx, 1000);
    time_.advance_by(100ms);
    REQUIRE(apply(app::PlaybackClockUpdated{ctx, clock_at(ctx, time_.now(), 1000, 100)}).positionMs_ == 1100);
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest_);
    time_.advance_by(1s);
    const auto    good = checkpoint_at(started, time_.now(), 1100);
    std::optional bad{good};
    SECTION("started output requires a clock")
    {
        bad.reset();
    }
    SECTION("another session's clock")
    {
        bad->finalClock_.session_ = domain::PlaybackSessionId{domain::Uuid::random_v4()};
    }
    SECTION("another generation's clock")
    {
        ++bad->finalClock_.generation_;
    }
    SECTION("wrong start operation")
    {
        bad->start_.context_.operation_.reset();
    }
    SECTION("wrong start position")
    {
        ++bad->start_.startPositionMs_;
    }
    SECTION("future sample")
    {
        bad->finalClock_.sampledAt_ += 1ms;
    }
    SECTION("sample predates the latest accepted observation")
    {
        bad->finalClock_.sampledAt_ = started.startedAt_;
    }
    SECTION("confirmed frames regressed")
    {
        bad->finalClock_.confirmedPositionMs_ = 1099;
    }
    SECTION("estimate below confirmation")
    {
        bad->finalClock_.positionMs_ = 2099;
    }
    SECTION("the last estimate cannot fall below confirmed consumption")
    {
        bad->finalClock_.precise_         = false;
        bad->finalClock_.exactFrameCount_ = false;
        --bad->finalClock_.sampledPositionMs_;
    }
    SECTION("the last estimate cannot exceed the monotonic display")
    {
        bad->finalClock_.precise_         = false;
        bad->finalClock_.exactFrameCount_ = false;
        ++bad->finalClock_.sampledPositionMs_;
    }
    SECTION("an exact count fixes the sampled position even when the display is held")
    {
        bad->finalClock_.precise_     = false;
        bad->finalClock_.positionMs_ += 2;
        ++bad->finalClock_.sampledPositionMs_;
    }
    SECTION("the display claims precision without an exact frame count")
    {
        bad->finalClock_.exactFrameCount_ = false;
    }
    SECTION("the held estimate cannot be marked precise")
    {
        ++bad->finalClock_.positionMs_;
    }
    REQUIRE_FALSE(player_.handle(app::PlaybackPaused{ctx, pause.pendingPauseRequest_, {app::ReleasedOutput{bad}}}));
    REQUIRE_FALSE(player_.handle(app::PlaybackFailed{
        ctx,
        {.error_      = {.code_ = domain::ErrorCode::DecodeFailed, .messageKey_ = "test.failed", .safeDetails_ = {}},
          .checkpoint_ = bad}
    }));
    CHECK(player_.snapshot().revision_ == pause.revision_);
    CHECK(player_.snapshot().durationMs_ == 1500);
    CHECK(player_.snapshot().pendingPauseRequest_ == pause.pendingPauseRequest_);
    const auto released = apply(app::PlaybackPaused{ctx, pause.pendingPauseRequest_, {app::ReleasedOutput{good}}});
    CHECK(released.positionMs_ == 2100);
    CHECK_FALSE(released.durationMs_);
    CHECK_FALSE(released.session_);
}

TEST_CASE_METHOD(PlayerClockFixture, "an invalid final clock cannot release or measure another output",
                 "[application][clock]")
{
    const auto ctx = load(std::nullopt);
    start(ctx, 1000);
    time_.advance_by(50ms);
    const auto sample = clock_at(ctx, time_.now(), 1000, 100);
    REQUIRE(apply(app::PlaybackClockUpdated{ctx, sample}).positionMs_ == 1100);
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest_);
    auto invalid = sample;
    SECTION("a different clock generation")
    {
        ++invalid.generation_;
    }
    SECTION("another session")
    {
        invalid.session_ = domain::PlaybackSessionId{domain::Uuid::random_v4()};
    }
    SECTION("a future observation")
    {
        invalid.sampledAt_ += 1ms;
    }
    SECTION("older than the last accepted observation")
    {
        invalid.sampledAt_ -= 1ms;
    }
    SECTION("confirmed frames cannot regress")
    {
        --invalid.confirmedPositionMs_;
    }
    SECTION("the estimate cannot be below the confirmed floor")
    {
        --invalid.positionMs_;
    }
    SECTION("there is no negotiated sample rate")
    {
        invalid.sampleRate_ = 0;
    }
    const app::PlaybackEnded bad{
        ctx, app::DrainedOutput{invalid, 1200}
    };
    REQUIRE_FALSE(player_.handle(bad));
    REQUIRE_FALSE(player_.handle(app::PlaybackPaused{ctx, *pause.pendingPauseRequest_, {bad.drain_}}));
    CHECK(player_.snapshot().revision_ == pause.revision_);
    CHECK(player_.snapshot().pendingPauseRequest_ == pause.pendingPauseRequest_);
    const auto end = apply(app::PlaybackEnded{
        ctx, app::DrainedOutput{sample, 1200}
    });
    CHECK(end.atConfirmedEnd_);
    CHECK(end.durationMs_ == 1200);
}

TEST_CASE_METHOD(PlayerClockFixture, "a pending drain validates its final clock against the actual start",
                 "[application][clock]")
{
    const auto ctx = load(std::nullopt);
    apply(app::BufferingStarted{ctx});
    time_.advance_by(1ms);
    const app::PlaybackStarted start{ctx, time_.now(), 1000};
    apply(app::PauseCommand{});
    time_.advance_by(10ms);
    auto clock   = clock_at(ctx, time_.now(), 1000, 10);
    bool matches = true;
    SECTION("the retained final floor is used even before periodic samples arrive")
    {
    }
    SECTION("the output clock predates the eventual start")
    {
        clock.sampledAt_ = start.startedAt_ - 1ms;
        matches          = false;
    }
    SECTION("the final clock is behind the start's actual media position")
    {
        clock   = clock_at(ctx, time_.now(), 900, 0);
        matches = false;
    }
    const auto               before = player_.snapshot();
    const app::PlaybackEnded drain{
        ctx, app::DrainedOutput{clock, 1005}
    };
    REQUIRE(apply(drain).revision_ == before.revision_); /* Cannot finish without the actual start. */
    const auto anchored = apply(start);
    CHECK(anchored.revision_ == before.revision_ + 1);
    CHECK_FALSE(anchored.durationMeasured_);
    CHECK(anchored.atConfirmedEnd_ == matches);
    CHECK(anchored.positionMs_ == (matches ? 1010U : 1000U));
    if (!matches)
    {
        REQUIRE_FALSE(player_.handle(drain));
        CHECK(apply(app::PlaybackEnded{
                        ctx, app::DrainedOutput{clock_at(ctx, time_.now(), 1000, 10), 1015}
        })
                  .positionMs_ == 1015);
    }
}

TEST_CASE_METHOD(PlayerClockFixture, "a measured drain corrects the clock's final estimate", "[application][clock]")
{
    const auto context = load(std::nullopt);
    start(context, 0);
    auto earlier   = tick(context, 89995);
    earlier.clock_ = clock_at(context, earlier.clock_.sampledAt_, 0, 89995);
    apply(earlier);
    auto estimate                        = tick(context, 90002);
    estimate.clock_.confirmedPositionMs_ = earlier.clock_.confirmedPositionMs_;
    REQUIRE_FALSE(estimate.clock_.precise_);
    REQUIRE(apply(estimate).positionMs_ == 90002);
    SECTION("terminal evidence wins over an estimate")
    {
        const auto pause = apply(app::PauseCommand{});
        REQUIRE(pause.pendingPauseRequest_);
        const app::PlaybackEnded eof{
            context, app::DrainedOutput{estimate.clock_, 90000}
        };
        const auto end = GENERATE(false, true)
                             ? apply(eof)
                             : apply(app::PlaybackPaused{context, *pause.pendingPauseRequest_, {eof.drain_}});
        CHECK(end.atConfirmedEnd_);
        REQUIRE(end.durationMeasured_);
        CHECK(end.durationMs_ == 90000);
        CHECK(end.positionMs_ == 90000);
        CHECK(apply(app::SeekCommand{90000}).revision_ == end.revision_);
        CHECK(apply(app::ResumeCommand{}).state_ == app::PlaybackState::Stopped);
    }
    SECTION("a precise sample can corroborate the estimate without a snapshot change")
    {
        const auto revision  = player_.snapshot().revision_;
        auto       confirmed = tick(context, 90002);
        confirmed.clock_     = clock_at(context, confirmed.clock_.sampledAt_, 0, 90002);
        REQUIRE(apply(confirmed).revision_ == revision);
        apply(app::PauseCommand{});
        const auto end = apply(app::PlaybackEnded{
            context, app::DrainedOutput{confirmed.clock_, 90000}
        });
        CHECK(end.atConfirmedEnd_);
        CHECK_FALSE(end.durationMeasured_); /* The terminal position contradicts an actual frame, not an estimate. */
        CHECK(end.positionMs_ == 90002);
    }
}

TEST_CASE_METHOD(PlayerClockFixture, "unbound drain does not publish a contradicted catalog hint",
                 "[application][clock]")
{
    const auto hint = GENERATE(std::optional<std::uint32_t>{}, std::optional<std::uint32_t>{90000},
                               std::optional<std::uint32_t>{90500}, std::optional<std::uint32_t>{91000});
    apply(app::LoadCommand{
        {domain::QueueItemId{domain::Uuid::random_v4()}, domain::TrackId{domain::Uuid::random_v4()}, hint},
        true
    });
    const auto context = player_.event_context();
    start(context, 89990);
    apply(app::PauseCommand{});
    const auto end = apply(app::PlaybackEnded{
        context, app::DrainedOutput{clock_at(context, time_.now(), 89990, 0), 90500}
    });
    REQUIRE(end.atConfirmedEnd_);
    CHECK_FALSE(end.source_);
    CHECK(end.positionMs_ == 90500);
    CHECK(end.durationMs_ == (hint == 90500 ? hint : std::nullopt));
    CHECK_FALSE(end.durationMeasured_);
    CHECK(apply(app::ResumeCommand{}).state_ == app::PlaybackState::Stopped);
}

TEST_CASE_METHOD(PlayerClockFixture, "release and EOF settle the same output regardless of delivery order",
                 "[application][clock]")
{
    const auto context = load(std::nullopt, false);
    start(context, 0);
    const auto last = tick(context, 89995);
    apply(last);
    const bool               measured = GENERATE(false, true);
    const app::PlaybackEnded eof{
        context, app::DrainedOutput{last.clock_, measured ? std::optional{90000U} : std::nullopt}
    };
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest_);
    const bool resume = GENERATE(false, true);
    if (resume)
    {
        REQUIRE(apply(app::ResumeCommand{}).state_ == app::PlaybackState::Buffering);
    }
    const auto                before = player_.snapshot();
    const app::PlaybackPaused release{context, *pause.pendingPauseRequest_, {eof.drain_}};
    if (GENERATE(false, true))
    {
        apply(release);
        apply(eof);
    }
    else
    {
        apply(eof);
        apply(release);
    }
    const auto settled = player_.snapshot();
    CHECK(settled.revision_ == before.revision_ + 1);
    CHECK_FALSE(settled.session_);
    CHECK_FALSE(settled.pendingPauseRequest_);
    CHECK(settled.durationMeasured_ == measured);
    CHECK(settled.durationMs_ == (measured ? std::optional{90000U} : std::nullopt));
    REQUIRE(settled.state_ == (resume ? app::PlaybackState::Stopped : app::PlaybackState::Paused));
    CHECK(settled.atConfirmedEnd_ == !resume);
    if (!resume)
    {
        CHECK(settled.positionMs_ == (measured ? 90000U : 89995U));
        CHECK(apply(app::ResumeCommand{}).state_ == app::PlaybackState::Stopped);
    }
    /* A delayed duplicate after explicit replay must never end the new output. */
    apply(app::PlayCommand{});
    const auto replay = player_.event_context();
    start(replay, 0);
    const auto revision = player_.snapshot().revision_;
    CHECK(apply(eof).revision_ == revision);
    CHECK(apply(release).revision_ == revision);
    CHECK(player_.snapshot().state_ == app::PlaybackState::Playing);
}

TEST_CASE_METHOD(PlayerClockFixture, "a drained estimate selects the same back step without a final periodic tick",
                 "[application][clock]")
{
    const auto ctx = load(10000);
    start(ctx, 0);
    audio::AudioClock clock{ctx.session_, ctx.generation_, 1000, 0, time_.now()};
    REQUIRE(clock.set_running(true, time_.now()));
    time_.advance_by(9900ms);
    REQUIRE(clock.observe({ctx.session_, ctx.generation_, 9900, {}, time_.now()}));
    REQUIRE(apply(app::PlaybackClockUpdated{ctx, clock.snapshot()}).positionMs_ == 9900);
    time_.advance_by(200ms);
    REQUIRE(clock.observe({ctx.session_, ctx.generation_, 10100, {}, time_.now()}));
    const app::PlaybackClockUpdated tick{ctx, clock.snapshot()};
    const bool                      tickFirst = GENERATE(false, true);
    if (tickFirst)
    {
        apply(tick);
    }
    const auto request = apply(app::PauseCommand{}).pendingPauseRequest_;
    REQUIRE(request);
    REQUIRE(clock.set_running(false, time_.now()));
    auto regressed        = clock.snapshot();
    regressed.positionMs_ = 9800; /* Still above the confirmed floor, but below an accepted display observation. */
    CHECK_FALSE(player_.handle(app::PlaybackEnded{ctx, app::DrainedOutput{regressed}}));
    CHECK(player_.snapshot().pendingPauseRequest_ == request);
    const auto               measured = GENERATE(std::optional<std::uint32_t>{}, std::optional{10000U});
    const app::PlaybackEnded eof{
        ctx, app::DrainedOutput{clock.snapshot(), measured}
    };
    const auto ended = GENERATE(false, true) ? apply(eof) : apply(app::PlaybackPaused{ctx, request, {eof.drain_}});
    CHECK(ended.atConfirmedEnd_);
    CHECK(ended.durationMs_ == measured);
    CHECK(ended.durationMeasured_ == measured.has_value());
    CHECK(ended.positionMs_ == measured.value_or(10100));
    CHECK(apply(tick).revision_ == ended.revision_);
    CHECK(apply(app::SeekByCommand{-10000}).positionMs_ == (measured ? 0 : 100));
}

TEST_CASE_METHOD(PlayerClockFixture, "explicitly seeking to the last sample of an unmeasured EOF reopens the source",
                 "[application][clock]")
{
    const auto hint    = GENERATE(std::optional<std::uint32_t>{}, std::optional<std::uint32_t>{88000});
    const auto context = load(hint);
    start(context, 0);
    const auto last = tick(context, 88000);
    apply(last);
    apply(app::PauseCommand{});
    const auto ended = apply(app::PlaybackEnded{context, app::DrainedOutput{last.clock_}});
    REQUIRE(ended.atConfirmedEnd_);
    REQUIRE(ended.positionMs_ == 88000);
    CHECK_FALSE(ended.durationMeasured_);
    CHECK(ended.durationMs_ == hint);
    const auto seek = apply(app::SeekCommand{88000});
    CHECK_FALSE(seek.atConfirmedEnd_);
    CHECK(seek.revision_ == ended.revision_ + 1);
    REQUIRE(apply(app::ResumeCommand{}).state_ == app::PlaybackState::Resolving);
    const auto next = player_.event_context();
    start(next, 88000);
    CHECK(apply(tick(next, 88500)).positionMs_ == 88500);
}

TEST_CASE_METHOD(PlayerClockFixture, "only a live pause receipt can settle a drain, and never a newer navigation",
                 "[application][clock]")
{
    const auto old         = load(std::nullopt);
    const auto actualStart = start(old, 0);
    apply(tick(old, 100));
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest_);
    const app::PlaybackEnded end{
        old, app::DrainedOutput{clock_at(old, time_.now(), 0, 100), 200}
    };
    auto receipt = app::PlaybackPaused{old, app::PauseRequestId{0}, {end.drain_}};
    CHECK(apply(receipt).revision_ == pause.revision_);
    CHECK(player_.snapshot().pendingPauseRequest_ == pause.pendingPauseRequest_);
    receipt.request_ = *pause.pendingPauseRequest_;
    /* A nonterminal release was already completed, then the user explicitly chose a different position. */
    apply(app::PlaybackPaused{
        old, *pause.pendingPauseRequest_, {app::ReleasedOutput{checkpoint_at(actualStart, time_.now(), 100)}}});
    const auto saved = apply(app::SeekCommand{50});
    CHECK(apply(receipt).revision_ == saved.revision_);
    CHECK(apply(end).revision_ == saved.revision_);
    CHECK_FALSE(player_.snapshot().atConfirmedEnd_);
    CHECK(apply(app::ResumeCommand{}).positionMs_ == 50);
    const auto next = player_.event_context();
    start(next, 50);
    CHECK(apply(tick(next, 80)).positionMs_ == 80);
}

TEST_CASE_METHOD(PlayerClockFixture, "pausing before output exists does not require a physical acknowledgement",
                 "[application][clock]")
{
    const auto context = load();
    if (GENERATE(false, true))
    {
        apply(app::BufferingStarted{context});
    }
    const auto paused = apply(app::PauseCommand{});
    CHECK_FALSE(paused.pendingPauseRequest_);
    const auto resumed = apply(app::ResumeCommand{});
    CHECK(resumed.generation_ == context.generation_);
    CHECK_FALSE(resumed.pendingPauseRequest_);
    CHECK(
        apply(app::PlaybackPaused{context, app::PauseRequestId{paused.revision_}, {app::ReleasedOutput{}}}).revision_ ==
        resumed.revision_);
    CHECK_FALSE(context.cancellation_.is_cancelled());
    start(context, 0);
    CHECK(apply(tick(context, 200)).positionMs_ == 200);
}

TEST_CASE_METHOD(PlayerClockFixture, "resuming a confirmed drained sequential source does not replay it",
                 "[application][clock]")
{
    const auto context = load(std::nullopt, false);
    start(context, 0);
    const auto last = tick(context, 88000);
    apply(last);
    apply(app::PauseCommand{});
    const bool measured = GENERATE(false, true);
    const auto end      = apply(app::PlaybackEnded{
        context, app::DrainedOutput{last.clock_, measured ? std::optional{90000U} : std::nullopt}
    });
    REQUIRE(end.state_ == app::PlaybackState::Paused);
    CHECK_FALSE(end.session_);
    CHECK(end.positionMs_ == (measured ? 90000U : 88000U));
    REQUIRE(end.atConfirmedEnd_);
    const auto resumed = GENERATE(false, true) ? apply(app::PlayCommand{}) : apply(app::ResumeCommand{});
    REQUIRE(resumed.state_ == app::PlaybackState::Stopped);
    CHECK_FALSE(resumed.session_);
    CHECK_FALSE(resumed.atConfirmedEnd_);
    CHECK(resumed.positionMs_ == 0);
    CHECK(apply(app::PlayCommand{}).state_ == app::PlaybackState::Resolving); /* A separate play is a replay. */
}

TEST_CASE_METHOD(PlayerClockFixture, "a device interruption is consumed once across a retained resume",
                 "[application][clock]")
{
    const auto                context     = load();
    const auto                actualStart = start(context, 0);
    const app::PlaybackPaused interrupted{
        context, std::nullopt, {app::RetainedOutput{}, app::DeviceInterruption{10, player_.snapshot().resumeEpoch_}}
    };
    const app::PlaybackPaused alsoInterrupted{
        context, std::nullopt, {app::RetainedOutput{}, app::DeviceInterruption{11, player_.snapshot().resumeEpoch_}}
    };
    const auto held = apply(interrupted);
    REQUIRE(held.state_ == app::PlaybackState::Paused);
    CHECK(apply(alsoInterrupted).revision_ == held.revision_); /* Consumed even with no snapshot change. */
    const auto resumed = apply(app::ResumeCommand{});
    REQUIRE(resumed.state_ == app::PlaybackState::Playing);
    CHECK(apply(interrupted).revision_ == resumed.revision_);
    CHECK(apply(alsoInterrupted).revision_ == resumed.revision_);
    CHECK(apply(app::PlaybackPaused{
                    context,
                    std::nullopt,
                    {app::ReleasedOutput{checkpoint_at(actualStart, time_.now(), 0)},
                               app::DeviceInterruption{9, player_.snapshot().resumeEpoch_}}
    })
              .revision_ == resumed.revision_);
    CHECK(player_.snapshot().state_ == app::PlaybackState::Playing);
    const auto request = apply(app::PauseCommand{});
    REQUIRE(request.pendingPauseRequest_);
    CHECK(apply(interrupted).pendingPauseRequest_ == request.pendingPauseRequest_);
    apply(app::ResumeCommand{});
    const auto fresh = apply(app::PlaybackPaused{
        context,
        std::nullopt,
        {app::ReleasedOutput{checkpoint_at(actualStart, time_.now(), 0)},
                   app::DeviceInterruption{12, player_.snapshot().resumeEpoch_}}
    });
    CHECK(fresh.state_ == app::PlaybackState::Paused);
    CHECK_FALSE(fresh.session_);
}

TEST_CASE_METHOD(PlayerClockFixture, "interruption sequences may restart with a new output generation",
                 "[application][clock]")
{
    const auto old = load();
    start(old, 0);
    apply(app::PlaybackPaused{
        old, std::nullopt, {app::RetainedOutput{}, app::DeviceInterruption{100, player_.snapshot().resumeEpoch_}}
    });
    apply(app::ResumeCommand{});
    const auto next    = apply(app::SeekCommand{200});
    const auto context = player_.event_context();
    CHECK(context.session_ == old.session_);
    CHECK(apply(app::PlaybackPaused{
                    old,
                    std::nullopt,
                    {app::ReleasedOutput{}, app::DeviceInterruption{101, player_.snapshot().resumeEpoch_}}
    })
              .revision_ == next.revision_);
    const auto held = apply(app::PlaybackPaused{
        context, std::nullopt, {app::RetainedOutput{}, app::DeviceInterruption{0, player_.snapshot().resumeEpoch_}}
    });
    CHECK(held.state_ == app::PlaybackState::Paused);
    CHECK(held.session_ == context.session_);
}

TEST_CASE_METHOD(PlayerClockFixture, "player validates clock event identity and freshness before advancing",
                 "[application][clock]")
{
    const auto old = load();
    start(old, 0);
    REQUIRE(apply(tick(old, 600)).positionMs_ == 600);
    const auto late    = tick(old, 650);
    const auto request = apply(app::SeekCommand{150});
    REQUIRE(request.state_ == app::PlaybackState::Seeking);
    const auto current = player_.event_context();
    expect_ignored(tick(current, 200));
    apply(app::BufferingStarted{current});
    REQUIRE(apply(seek_start(current, request, 150)).state_ == app::PlaybackState::Playing);
    expect_ignored(late);
    const auto valid           = tick(current, 200);
    auto       invalid         = valid;
    invalid.clock_.positionMs_ = 650;
    SECTION("old clock delivered with current context")
    {
        invalid.clock_.generation_ = old.generation_;
    }
    SECTION("wrong session inside payload")
    {
        invalid.clock_.session_ = domain::PlaybackSessionId{domain::Uuid::random_v4()};
    }
    SECTION("wrong operation")
    {
        invalid.context_.operation_ = old.operation_;
    }
    SECTION("expired context")
    {
        invalid.context_.deadline_ = time_.now();
    }
    SECTION("cancelled context")
    {
        domain::CancellationToken cancelled;
        cancelled.cancel();
        invalid.context_.cancellation_ = cancelled.observe();
    }
    SECTION("future sample cannot poison subsequent updates")
    {
        invalid.clock_.sampledAt_ += 10s;
    }
    SECTION("confirmed consumption cannot be ahead of the display")
    {
        invalid.clock_.confirmedPositionMs_ = 651;
    }
    expect_ignored(invalid);
    CHECK(player_.snapshot().positionMs_ == 150);
    REQUIRE(apply(valid).positionMs_ == 200); /* A rejected observation does not consume this timestamp. */
    const auto previousTrack = tick(current, 250);
    const auto next          = load();
    start(next, 0);
    expect_ignored(previousTrack);
    REQUIRE(apply(tick(next, 10)).positionMs_ == 10);
    REQUIRE(player_.handle(app::StopCommand{}));
    expect_ignored(tick(next, 30));
}
} /* namespace */
