#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.Test.MockAudioOutput;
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

struct NavigationFixture
{
    tone_ferry::test::VirtualClock time_;
    app::PlayerService             player_{[this] { return time_.now(); }};
    const domain::QueueItemId      item_{domain::Uuid::random_v4()};
    const domain::TrackId          track_{domain::Uuid::random_v4()};
    const domain::SourceId a_{domain::Uuid::random_v4()}, b_{domain::Uuid::random_v4()}, c_{domain::Uuid::random_v4()};

    app::PlaybackSnapshot apply(const auto& input)
    {
        const auto result = player_.handle(input);
        REQUIRE(result);
        return *result;
    }

    app::PlaybackStarted at_preview_frame(const app::PlaybackEventContext& ctx, const app::PlaybackSource& source,
                                          std::uint64_t firstFrame = 0, std::uint32_t rate = 1000,
                                          app::PlaybackStartEvidence evidence = {})
    {
        REQUIRE(source.edition_.previewEndMs_);
        const auto window = audio::PreviewFrameWindow::from_output(*source.edition_.previewEndMs_, rate, firstFrame);
        REQUIRE(window);
        app::PlaybackStarted start{ctx, time_.now(), window->start_position_ms(), source, evidence};
        start.previewWindow_ = window;
        return start;
    }

    app::PlaybackEventContext open(std::optional<std::uint32_t> duration = 90000, bool seekable = true)
    {
        apply(app::LoadCommand{
            {item_, track_, duration, app::PlaybackSource{a_, seekable}},
            true
        });
        const auto context = player_.event_context();
        apply(app::BufferingStarted{context});
        REQUIRE(apply(app::PlaybackStarted{context, time_.now(), 0}).state_ == app::PlaybackState::Playing);
        return context;
    }

    app::PlaybackSnapshot progress(const app::PlaybackEventContext& context, std::uint32_t ms)
    {
        time_.advance_by(50ms);
        return apply(app::PlaybackClockUpdated{
            context,
            {.session_    = context.session_,
              .generation_ = context.generation_,
              .sampleRate_ = 1000,
              .positionMs_ = ms,
              .sampledAt_  = time_.now()}
        });
    }

    app::SourceSwitchPrepared prepared(const app::PlaybackEventContext& context, domain::SourceId id, std::uint32_t ms)
    {
        /* This fixture supplies verified full single assets unless the test specifies a structured edition. */
        return {
            .context_                   = context,
            .track_                     = track_,
            .source_                    = {id, true},
            .startPositionMs_           = ms,
            .timelineAligned_           = true,
            .legacyWholeAssetsVerified_ = true
        };
    }

    static app::SourceSwitchPermit permit(const app::PlaybackSnapshot& snapshot)
    {
        REQUIRE(snapshot.pendingSourceSwitch_);
        REQUIRE(snapshot.pendingSourceSwitch_->verified_);
        return snapshot.pendingSourceSwitch_->verified_->permit_;
    }

    void release_before_start(const app::PlaybackEventContext& ctx)
    {
        apply(app::OutputControlReady{ctx});
        const auto pause = apply(app::PauseCommand{});
        REQUIRE(pause.pendingPauseRequest_);
        const auto released = apply(app::PlaybackPaused{ctx, pause.pendingPauseRequest_, {app::ReleasedOutput{}}});
        REQUIRE(released.state_ == app::PlaybackState::Paused);
        REQUIRE_FALSE(released.session_);
    }

    app::PlaybackEventContext save_before_first_frame(std::optional<app::PlaybackSource> hint,
                                                      std::optional<app::PlaybackSource> resolved)
    {
        apply(app::LoadCommand{
            {item_, track_, 180000, hint},
            true
        });
        const auto ctx = player_.event_context();
        if (resolved)
            apply(app::SourceResolved{ctx, *resolved});
        REQUIRE(apply(app::BufferingStarted{ctx}).canSeek_);
        apply(app::SeekCommand{5000, item_});
        release_before_start(player_.event_context());
        REQUIRE(apply(app::SeekCommand{8000, item_}).positionMs_ == 8000);
        apply(app::ResumeCommand{});
        return player_.event_context();
    }

    app::PlaybackSnapshot pause_at_end(std::uint32_t endMs)
    {
        apply(app::PauseCommand{});
        apply(app::SeekCommand{endMs, item_});
        return apply(app::PlaybackEnded{
            player_.event_context(), app::DrainedSeekEnd{a_, endMs, endMs}
        });
    }
};

TEST_CASE_METHOD(NavigationFixture, "slider and signed steps supersede seeks in player order",
                 "[application][navigation]")
{
    const auto initial = open();
    REQUIRE(progress(initial, 8000).positionMs_ == 8000);
    const auto staleDrag = apply(app::SeekCommand{20000, domain::QueueItemId{domain::Uuid::random_v4()}});
    CHECK(staleDrag.positionMs_ == 8000);
    CHECK(staleDrag.generation_ == initial.generation_);
    const auto drag = apply(app::SeekCommand{60000, item_});
    REQUIRE(drag.state_ == app::PlaybackState::Seeking);
    const auto oldSeek = player_.event_context();
    const auto forward = apply(app::SeekByCommand{10000});
    CHECK(forward.positionMs_ == 70000);
    CHECK(oldSeek.cancellation_.is_cancelled());
    const auto back = apply(app::SeekByCommand{-10000});
    CHECK(back.positionMs_ == 60000);
    CHECK(back.generation_ == drag.generation_ + 2);
    CHECK(back.session_ == initial.session_);
    CHECK(progress(oldSeek, 75000).revision_ == back.revision_);
    const auto end = apply(app::SeekByCommand{std::numeric_limits<std::int64_t>::max()});
    CHECK(end.positionMs_ == 90000);
    CHECK(end.currentItem_ == item_);
    CHECK(apply(app::SeekByCommand{10000}).revision_ == end.revision_);
    const auto begin = apply(app::SeekByCommand{std::numeric_limits<std::int64_t>::min()});
    CHECK(begin.positionMs_ == 0);
    CHECK(apply(app::SeekByCommand{0}).generation_ == begin.generation_);
}

TEST_CASE_METHOD(NavigationFixture, "seek permission comes from the source, not track duration",
                 "[application][navigation]")
{
    SECTION("known duration but non-seekable")
    {
        open(90000, false);
        const auto before = player_.snapshot();
        REQUIRE_FALSE(before.canSeek_);
        REQUIRE_FALSE(player_.handle(app::SeekCommand{300, item_}));
        REQUIRE_FALSE(player_.handle(app::SeekByCommand{10000}));
        CHECK(player_.snapshot().revision_ == before.revision_);
    }
    SECTION("unknown duration and seekable, including a released pipeline")
    {
        const auto                 old = open(std::nullopt, true);
        const app::PlaybackStarted started{old, time_.now(), 0};
        REQUIRE(player_.snapshot().canSeek_);
        apply(app::PlaybackPaused{
            old,
            std::nullopt,
            {app::ReleasedOutput{checkpoint_at(started, time_.now(), 0)},
                       app::DeviceInterruption{1, player_.snapshot().resumeEpoch_}}
        });
        const auto saved = apply(app::SeekCommand{3000, item_});
        const auto step  = apply(app::SeekByCommand{10000});
        CHECK(step.positionMs_ == 13000);
        CHECK(step.generation_ == saved.generation_);
        CHECK_FALSE(step.session_);
        CHECK(apply(app::SeekByCommand{std::numeric_limits<std::int64_t>::max()}).positionMs_ ==
              std::numeric_limits<std::uint32_t>::max());
    }
}

TEST_CASE_METHOD(NavigationFixture, "output binding can grant seek only after the source is known",
                 "[application][navigation]")
{
    apply(app::LoadCommand{
        {item_, track_, 90000},
        true
    });
    const auto context   = player_.event_context();
    const auto buffering = apply(app::BufferingStarted{context});
    CHECK_FALSE(buffering.source_);
    CHECK_FALSE(buffering.canSeek_);
    const auto started = apply(app::PlaybackStarted{
        context, time_.now(), 0, app::PlaybackSource{a_, true}
    });
    CHECK(started.source_ == a_);
    CHECK(started.canSeek_);
    REQUIRE(apply(app::SeekByCommand{10000}).positionMs_ == 10000);
}

TEST_CASE_METHOD(NavigationFixture, "manual source switch commits only the verified source and anchor",
                 "[application][navigation]")
{
    const auto old = open();
    progress(old, 30000);
    app::SwitchStartMode mode   = app::SwitchStartMode::FromCurrentPosition;
    std::uint32_t        target = 30000;
    SECTION("continue at the audible position")
    {
    }
    SECTION("explicitly restart from zero while paused")
    {
        apply(app::PauseCommand{});
        mode   = app::SwitchStartMode::FromStart;
        target = 0;
    }
    const auto intent    = player_.snapshot().intent_;
    const auto switching = apply(app::SwitchSourceCommand{item_, b_, mode});
    const auto next      = player_.event_context();
    CHECK(switching.state_ == app::PlaybackState::Switching);
    REQUIRE(switching.pendingSourceSwitch_);
    CHECK(switching.pendingSourceSwitch_->targetPositionMs_ == target);
    CHECK(switching.positionMs_ == 30000);
    CHECK(switching.source_ == a_);
    CHECK_FALSE(switching.canSeek_);
    CHECK(next.session_ == old.session_);
    CHECK(next.generation_ == old.generation_ + 1);
    CHECK(old.cancellation_.is_cancelled());
    CHECK(progress(old, 31000).revision_ == switching.revision_);
    CHECK(apply(app::BufferingStarted{next}).revision_ == switching.revision_);
    REQUIRE_FALSE(player_.handle(app::SeekByCommand{1000}));
    auto proof = prepared(next, b_, target);
    if (mode == app::SwitchStartMode::FromStart)
    {
        proof.source_.seekable_ = false;
        proof.timelineAligned_  = false;
    }
    const app::PlaybackStarted premature{next, time_.now(), target, proof.source_};
    REQUIRE_FALSE(player_.handle(premature));
    const auto buffering = apply(proof);
    CHECK(buffering.state_ == app::PlaybackState::Buffering);
    CHECK(buffering.source_ == a_);
    REQUIRE_FALSE(player_.handle(premature)); /* The clock did not tick, but this event has no permit. */
    REQUIRE_FALSE(player_.handle(app::PlaybackEnded{
        next, app::DrainedSeekEnd{b_, target, target}
    }));
    CHECK(player_.snapshot().revision_ == buffering.revision_);
    const auto again = apply(proof);
    CHECK(again.revision_ == buffering.revision_);
    CHECK(permit(again) == permit(buffering));
    const auto active = apply(app::PlaybackStarted{next, time_.now(), target, proof.source_, permit(buffering)});
    CHECK(active.source_ == b_);
    CHECK(active.track_ == track_);
    CHECK(active.currentItem_ == item_);
    CHECK(active.intent_ == intent);
    CHECK(active.state_ ==
          (intent == app::PlaybackIntent::Play ? app::PlaybackState::Playing : app::PlaybackState::Paused));
    CHECK(active.positionMs_ == target);
    CHECK(active.canSeek_ == proof.source_.seekable_);
    CHECK_FALSE(active.pendingSourceSwitch_);
}

TEST_CASE_METHOD(NavigationFixture, "resume cannot skip a pending source validation or its media anchor",
                 "[application][navigation]")
{
    const auto old = open();
    progress(old, 30000);
    apply(app::SwitchSourceCommand{item_, b_, app::SwitchStartMode::FromStart});
    const auto                 candidate = player_.event_context();
    const app::PlaybackStarted ready{
        candidate, time_.now(), 0, app::PlaybackSource{b_, true}
    };
    apply(app::PlaybackPaused{
        candidate, std::nullopt, {app::RetainedOutput{}, app::DeviceInterruption{1, player_.snapshot().resumeEpoch_}}
    });
    time_.advance_by(1ms);
    const auto whilePaused = time_.now();
    time_.advance_by(1ms);
    const auto waiting = apply(app::PlayCommand{});
    REQUIRE(waiting.state_ == app::PlaybackState::Buffering);
    REQUIRE_FALSE(player_.handle(ready));
    CHECK(player_.snapshot().revision_ == waiting.revision_);
    CHECK(player_.snapshot().positionMs_ == 30000);
    const auto verified = apply(prepared(candidate, b_, 0));
    REQUIRE_FALSE(player_.handle(ready)); /* Validation cannot legitimize an already produced start. */
    auto backdated      = ready;
    backdated.evidence_ = permit(verified);
    REQUIRE_FALSE(player_.handle(backdated)); /* Nor may the delivery thread relabel the old timestamp. */
    CHECK(player_.snapshot().revision_ == verified.revision_);
    CHECK(player_.snapshot().source_ == a_);
    const app::PlaybackStarted authorized{
        candidate, time_.now(), 0, app::PlaybackSource{b_, true},
           permit(verified)
    };
    time_.advance_by(10ms); /* Delivery time is not the boundary for a valid start. */
    const auto committed = apply(authorized);
    CHECK(committed.source_ == b_);
    CHECK(committed.positionMs_ == 0);
    CHECK(committed.state_ == app::PlaybackState::Playing);
    const auto late = apply(app::PlaybackClockUpdated{
        candidate,
        {.session_    = candidate.session_,
          .generation_ = candidate.generation_,
          .sampleRate_ = 1000,
          .positionMs_ = 900,
          .sampledAt_  = whilePaused}
    });
    CHECK(late.revision_ == committed.revision_);
    CHECK(progress(candidate, 100).positionMs_ == 100);
}

TEST_CASE_METHOD(NavigationFixture, "a late pause acknowledgement cannot undo resume during a switch",
                 "[application][navigation]")
{
    open();
    apply(app::SwitchSourceCommand{item_, b_, app::SwitchStartMode::FromStart});
    const auto                 candidate = player_.event_context();
    const auto                 proof     = prepared(candidate, b_, 0);
    const auto                 verified  = apply(proof);
    const app::PlaybackStarted ready{candidate, time_.now(), 0, proof.source_, permit(verified)};
    apply(app::OutputControlReady{candidate});
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest_);
    const app::PlaybackPaused ack{candidate, *pause.pendingPauseRequest_, {app::RetainedOutput{}}};
    time_.advance_by(1ms);
    const app::PlaybackClockUpdated duringPause{
        candidate,
        {.session_    = candidate.session_,
          .generation_ = candidate.generation_,
          .sampleRate_ = 1000,
          .positionMs_ = 900,
          .sampledAt_  = time_.now()}
    };
    time_.advance_by(1ms);
    const auto resumed = apply(app::ResumeCommand{});
    REQUIRE(resumed.pendingPauseRequest_ == pause.pendingPauseRequest_);
    const auto retained = apply(ack);
    CHECK(retained.intent_ == app::PlaybackIntent::Play);
    CHECK_FALSE(retained.pendingPauseRequest_);
    CHECK(retained.state_ == app::PlaybackState::Buffering);
    CHECK(apply(ack).revision_ == retained.revision_);
    const auto started = apply(ready);
    CHECK(started.source_ == b_);
    CHECK(started.state_ == app::PlaybackState::Playing);
    CHECK(apply(duringPause).revision_ == started.revision_);
    CHECK(progress(candidate, 100).positionMs_ == 100);
}

TEST_CASE_METHOD(NavigationFixture, "an explicit seek cannot succeed by reopening a sequential stream at zero",
                 "[application][navigation]")
{
    const auto old = open();
    progress(old, 30000);
    app::PlayerCommand command = app::SeekCommand{60000, item_};
    SECTION("absolute slider release")
    {
    }
    SECTION("relative step")
    {
        command = app::SeekByCommand{30000};
    }
    REQUIRE(apply(command).positionMs_ == 60000);
    const auto seek = player_.event_context();
    apply(app::BufferingStarted{seek});
    const auto failed = apply(app::PlaybackStarted{
        seek, time_.now(), 0, app::PlaybackSource{a_, false}
    });
    REQUIRE(failed.state_ == app::PlaybackState::Failed);
    REQUIRE(failed.error_);
    CHECK(failed.error_->code_ == domain::ErrorCode::Unsupported);
    CHECK(failed.error_->operation_ == seek.operation_);
    CHECK(failed.positionMs_ == 30000);
    CHECK(failed.source_ == a_);
    CHECK(seek.cancellation_.is_cancelled());
    CHECK(progress(seek, 60100).revision_ == failed.revision_);

    /* An explicit retry is an ordinary reopen, no longer a live seek. */
    apply(app::PlayCommand{});
    const auto retry = player_.event_context();
    CHECK_FALSE(apply(app::BufferingStarted{retry}).canSeek_);
    CHECK(apply(app::PlaybackStarted{retry, time_.now(), 0}).state_ == app::PlaybackState::Playing);
    CHECK(progress(retry, 100).positionMs_ == 100);
}

TEST_CASE_METHOD(NavigationFixture, "a seek to the drained end completes without a playable frame",
                 "[application][navigation]")
{
    std::optional<std::uint32_t> duration = 90000;
    app::PlayerCommand           command  = app::SeekByCommand{80000};
    SECTION("relative step clamped to the known end")
    {
    }
    SECTION("decoder confirms the absolute target on a track of unknown length")
    {
        duration.reset();
        command = app::SeekCommand{90000, item_};
    }
    const auto original = open(duration);
    progress(original, 30000);
    REQUIRE(apply(command).positionMs_ == 90000);
    const auto seek      = player_.event_context();
    const auto buffering = apply(app::BufferingStarted{seek});
    REQUIRE_FALSE(player_.handle(app::PlaybackEnded{
        seek, app::DrainedOutput{clock_at(seek, time_.now(), 90000, 0)}})); /* A bare EOF is not a seek result. */
    CHECK(player_.snapshot().revision_ == buffering.revision_);
    const app::PlaybackEnded eof{
        seek, app::DrainedSeekEnd{a_, 90000, 90000}
    };
    const auto finished = apply(eof);
    CHECK(finished.state_ == app::PlaybackState::Stopped);
    CHECK_FALSE(finished.session_);
    CHECK(finished.currentItem_ == item_);
    CHECK(finished.source_ == a_);
    CHECK(finished.positionMs_ == 0);
    CHECK_FALSE(finished.error_);
    CHECK(seek.cancellation_.is_cancelled());
    CHECK(apply(eof).revision_ == finished.revision_);
}

TEST_CASE_METHOD(NavigationFixture, "an actual start and EOF survive reordering with the buffering phase",
                 "[application][navigation]")
{
    open(std::nullopt);
    const auto                 seeking = apply(app::SeekCommand{5000, item_});
    const auto                 ctx     = player_.event_context();
    const app::PlaybackStarted started{
        ctx, time_.now(), 5005, app::PlaybackSource{a_, true},
           app::SeekLanding{5000}
    };
    const app::BufferingStarted phase{ctx};
    audio::AudioClock           clock{ctx.session_, ctx.generation_, 1000, started.startPositionMs_, time_.now()};
    REQUIRE(clock.set_running(true, time_.now()));
    time_.advance_by(45ms);
    REQUIRE(clock.observe({
        ctx.session_, ctx.generation_, 45, {.renderedFrames_ = 45, .precise_ = true},
           time_.now()
    }));
    const app::PlaybackEnded eof{
        ctx, app::DrainedOutput{clock.snapshot(), 5050, started.reference()}
    };
    SECTION("start before phase, drain after phase")
    {
        const auto early = apply(started);
        CHECK(early.state_ == app::PlaybackState::Seeking);
        CHECK(early.revision_ == seeking.revision_);
        CHECK(early.positionMs_ == 5000);
        CHECK(apply(started).revision_ == seeking.revision_);
        auto conflicting = started;
        ++conflicting.startPositionMs_;
        REQUIRE_FALSE(player_.handle(conflicting));
        const auto ready = apply(phase);
        REQUIRE(ready.state_ == app::PlaybackState::Playing);
        CHECK(ready.positionMs_ == 5005);
        CHECK(apply(phase).revision_ == ready.revision_);
        apply(eof);
    }
    SECTION("both output facts arrive before the phase")
    {
        if (GENERATE(false, true))
        {
            CHECK(apply(eof).revision_ == seeking.revision_);
            apply(started);
        }
        else
        {
            CHECK(apply(started).revision_ == seeking.revision_);
            apply(eof);
        }
        CHECK(player_.snapshot().revision_ == seeking.revision_ + 1);
        CHECK(apply(phase).revision_ == seeking.revision_ + 1); /* No intermediate Playing or need for a late phase. */
    }
    SECTION("terminal evidence survives the originating deadline without admitting stale phase work")
    {
        auto lateStart               = started;
        lateStart.context_.deadline_ = started.startedAt_ + 1ms; /* The start was recorded on time. */
        auto lateEnd                 = eof;
        lateEnd.context_             = lateStart.context_;
        CHECK(apply(app::BufferingStarted{lateStart.context_}).revision_ == seeking.revision_);
        if (GENERATE(false, true))
        {
            CHECK(apply(lateStart).revision_ == seeking.revision_);
            apply(lateEnd);
        }
        else
        {
            CHECK(apply(lateEnd).revision_ == seeking.revision_);
            apply(lateStart);
        }
        CHECK(player_.snapshot().revision_ == seeking.revision_ + 1);
    }
    const auto ended = player_.snapshot();
    CHECK(ended.state_ == app::PlaybackState::Stopped);
    CHECK(ended.durationMs_ == 5050);
    CHECK_FALSE(ended.session_);
    CHECK(apply(eof).revision_ == ended.revision_);
}

TEST_CASE_METHOD(NavigationFixture, "a staged start is local to its attempt and respects a subsequent pause",
                 "[application][navigation]")
{
    open(std::nullopt);
    const auto                 seek = apply(app::SeekCommand{5000, item_});
    const auto                 ctx  = player_.event_context();
    const app::PlaybackStarted start{
        ctx, time_.now(), 5005, app::PlaybackSource{a_, true},
           app::SeekLanding{5000}
    };
    CHECK(apply(start).revision_ == seek.revision_);
    time_.advance_by(40ms);
    CHECK(apply(app::PlaybackClockUpdated{ctx, clock_at(ctx, time_.now(), 5005, 40)}).revision_ == seek.revision_);
    SECTION("pause while waiting for buffering")
    {
        const auto pause = apply(app::PauseCommand{});
        REQUIRE(pause.pendingPauseRequest_);
        if (GENERATE(false, true))
        {
            const auto ready = apply(app::BufferingStarted{ctx});
            CHECK(ready.state_ == app::PlaybackState::Paused);
            CHECK(ready.pendingPauseRequest_ == pause.pendingPauseRequest_);
        }
        const auto saved = apply(app::PlaybackPaused{
            ctx, *pause.pendingPauseRequest_, {app::ReleasedOutput{checkpoint_at(start, time_.now(), 40)}}});
        CHECK_FALSE(saved.session_);
        CHECK(saved.positionMs_ == 5045);
        CHECK(apply(app::ResumeCommand{}).positionMs_ == 5045);
    }
    SECTION("a newer seek invalidates the staged start and checkpoint")
    {
        const auto replacement = apply(app::SeekCommand{6000, item_});
        const auto next        = player_.event_context();
        REQUIRE(next.generation_ != ctx.generation_);
        CHECK(apply(app::BufferingStarted{ctx}).revision_ == replacement.revision_);
        CHECK(apply(start).revision_ == replacement.revision_);
        CHECK(apply(app::BufferingStarted{next}).state_ == app::PlaybackState::Buffering);
        CHECK(apply(app::PlaybackStarted{
                        next, time_.now(), 6002, app::PlaybackSource{a_, true},
                           app::SeekLanding{6000}
        })
                  .positionMs_ == 6002);
    }
}

TEST_CASE_METHOD(NavigationFixture, "a verified landing drives navigation and the first playing snapshot",
                 "[application][navigation]")
{
    const auto hint = GENERATE(5500U, 90000U);
    progress(open(hint), hint == 5500 ? 500U : 30000U);
    apply(app::SeekCommand{5000, item_});
    const auto                  ctx = player_.event_context();
    const app::BufferingStarted phase{ctx};
    const bool                  phaseFirst = GENERATE(false, true);
    if (phaseFirst)
    {
        apply(phase);
    }
    apply(app::PlaybackStarted{
        ctx, time_.now(), 5005, app::PlaybackSource{a_, true},
           app::SeekLanding{5000}
    });
    time_.advance_by(1s);
    apply(app::PlaybackClockUpdated{ctx, clock_at(ctx, time_.now(), 5005, 1000)});
    CHECK(player_.snapshot().durationMs_ == (hint == 5500 ? std::nullopt : std::optional{hint}));
    if (!phaseFirst)
    {
        REQUIRE(player_.snapshot().state_ == app::PlaybackState::Seeking);
        CHECK(player_.snapshot().positionMs_ == 5000);
    }
    SECTION("publish and then step")
    {
        const auto ready = apply(phase);
        CHECK(ready.state_ == app::PlaybackState::Playing);
        CHECK(ready.positionMs_ == 6005);
        CHECK(apply(app::SeekByCommand{100}).positionMs_ == 6105);
    }
    SECTION("step before phase delivery")
    {
        CHECK(apply(app::SeekByCommand{100}).positionMs_ == 6105);
    }
    SECTION("a disproven catalog hint cannot clip the next drag")
    {
        CHECK(apply(app::SeekCommand{6500, item_}).positionMs_ == 6500);
    }
    SECTION("switch from the audible position after a retained pause")
    {
        const auto pause = apply(app::PauseCommand{});
        REQUIRE(pause.pendingPauseRequest_);
        apply(app::PlaybackPaused{ctx, pause.pendingPauseRequest_, {app::RetainedOutput{}}});
        const auto candidate = apply(app::SwitchSourceCommand{item_, b_, app::SwitchStartMode::FromCurrentPosition});
        REQUIRE(candidate.pendingSourceSwitch_);
        CHECK(candidate.pendingSourceSwitch_->targetPositionMs_ == 6005);
        CHECK(candidate.positionMs_ == 6005);
    }
}

TEST_CASE_METHOD(NavigationFixture, "navigation uses the physical seek capability of a staged same-source reopen",
                 "[application][navigation]")
{
    const auto                 old = open();
    const app::PlaybackStarted original{old, time_.now(), 0};
    apply(app::PlaybackPaused{
        old,
        std::nullopt,
        {app::ReleasedOutput{checkpoint_at(original, time_.now(), 0)},
                   app::DeviceInterruption{1, app::ResumeEpoch{0}}}
    });
    apply(app::ResumeCommand{});
    const auto ctx = player_.event_context();
    apply(app::OutputControlReady{ctx});
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest_);
    REQUIRE(apply(app::PlaybackPaused{ctx, pause.pendingPauseRequest_, {app::RetainedOutput{}}}).canSeek_);
    const auto staged = apply(app::PlaybackStarted{
        ctx, time_.now(), 0, app::PlaybackSource{a_, false}
    });
    CHECK_FALSE(staged.canSeek_);
    CHECK_FALSE(player_.handle(app::SeekByCommand{100}));
    CHECK_FALSE(player_.handle(app::SeekCommand{200, item_}));
    CHECK(player_.snapshot().revision_ == staged.revision_);
}

TEST_CASE_METHOD(NavigationFixture, "a navigation drain arriving before the start cannot validate its own binding",
                 "[application][navigation]")
{
    constexpr std::uint32_t kTarget = 30000, kEnd = 30100;
    progress(open(std::nullopt), kTarget);
    const bool switching = GENERATE(false, true);
    if (switching)
    {
        apply(app::SwitchSourceCommand{item_, b_, app::SwitchStartMode::FromCurrentPosition});
    }
    else
    {
        apply(app::SeekCommand{kTarget, item_});
    }
    const auto ctx         = player_.event_context();
    const auto beforeGrant = time_.now();
    time_.advance_by(1ms);
    const app::PlaybackSource  binding{switching ? b_ : a_, true};
    app::PlaybackStartEvidence evidence = app::SeekLanding{kTarget};
    if (switching)
    {
        evidence = permit(apply(prepared(ctx, b_, kTarget)));
    }
    else
    {
        apply(app::BufferingStarted{ctx});
    }
    const app::PlaybackStarted started{ctx, time_.now(), kTarget, binding, evidence};
    apply(app::OutputControlReady{ctx});
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest_);
    const auto report = [&](std::optional<app::OutputStartRef> ref) {
        return player_.handle(app::PlaybackEnded{
            ctx, app::DrainedOutput{clock_at(ctx, time_.now(), kTarget, 0), kEnd, ref}
        });
    };
    REQUIRE_FALSE(report(std::nullopt));
    REQUIRE_FALSE(report(app::OutputStartRef{time_.now() + 1ms, evidence}));
    if (switching)
    {
        REQUIRE_FALSE(report(app::OutputStartRef{beforeGrant, evidence}));
        REQUIRE_FALSE(report(app::OutputStartRef{time_.now(), app::SourceSwitchPermit{domain::Uuid::random_v4()}}));
    }
    else
    {
        REQUIRE_FALSE(report(app::OutputStartRef{time_.now(), app::SeekLanding{kTarget - 1}}));
    }
    const app::PlaybackDrain drain =
        app::DrainedOutput{clock_at(ctx, time_.now(), kTarget, 0), kEnd, started.reference()};
    CHECK(apply(app::PlaybackPaused{ctx, *pause.pendingPauseRequest_, {drain}}).revision_ == pause.revision_);
    REQUIRE(report(started.reference())); /* A matching duplicate does not consume the pause request either. */
    REQUIRE_FALSE(player_.handle(app::PlaybackEnded{
        ctx, app::DrainedOutput{clock_at(ctx, time_.now(), kTarget, 0), kEnd + 1, started.reference()}
    }));
    CHECK(player_.snapshot().revision_ == pause.revision_);
    CHECK(player_.snapshot().pendingPauseRequest_ == pause.pendingPauseRequest_);
    CHECK(player_.snapshot().source_ == a_);
    SECTION("the validated start settles the deferred result once")
    {
        const auto settled = apply(started);
        CHECK(settled.revision_ == pause.revision_ + 1);
        CHECK(settled.source_ == binding.id_);
        CHECK(settled.atConfirmedEnd_);
        CHECK(settled.durationMeasured_);
        CHECK(settled.durationMs_ == kEnd);
        CHECK(settled.positionMs_ == kEnd);
        CHECK_FALSE(settled.session_);
        CHECK(apply(app::PlaybackEnded{ctx, drain}).revision_ == settled.revision_);
    }
    SECTION("a matching reference does not excuse the wrong actual source")
    {
        auto wrong        = started;
        wrong.source_     = app::PlaybackSource{c_, true};
        const auto failed = apply(wrong);
        CHECK(failed.state_ == app::PlaybackState::Failed);
        CHECK(failed.source_ == a_);
        CHECK_FALSE(failed.atConfirmedEnd_);
        CHECK_FALSE(failed.durationMeasured_);
        CHECK(apply(started).revision_ == failed.revision_);
    }
    SECTION("a reference for another start cannot end the actual output")
    {
        time_.advance_by(1ms);
        auto actual       = started;
        actual.startedAt_ = time_.now();
        const auto bound  = apply(actual);
        REQUIRE(bound.source_ == binding.id_);
        CHECK(bound.pipelineRetained_);
        CHECK_FALSE(bound.atConfirmedEnd_);
        CHECK_FALSE(report(started.reference()));
        REQUIRE(report(actual.reference()));
        CHECK(player_.snapshot().atConfirmedEnd_);
    }
}

TEST_CASE_METHOD(NavigationFixture, "a paused seek can save drained EOF without starting the clock",
                 "[application][navigation]")
{
    const auto old = open();
    progress(old, 30000);
    apply(app::SeekCommand{90000, item_});
    const auto seek = player_.event_context();
    apply(app::OutputControlReady{seek});
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest_);
    const bool acknowledgeBeforeEOF = GENERATE(false, true);
    if (acknowledgeBeforeEOF)
    {
        apply(app::PlaybackPaused{seek, *pause.pendingPauseRequest_, {app::RetainedOutput{}}});
    }
    const app::DrainedSeekEnd evidence{a_, 90000, 90000};
    const auto                paused = apply(app::PlaybackEnded{seek, evidence});
    REQUIRE(paused.state_ == app::PlaybackState::Paused);
    CHECK(paused.intent_ == app::PlaybackIntent::Pause);
    CHECK(paused.positionMs_ == 90000);
    CHECK_FALSE(paused.session_);
    CHECK_FALSE(paused.pipelineRetained_);
    CHECK_FALSE(paused.pendingPauseRequest_);
    CHECK(paused.atConfirmedEnd_);
    CHECK(seek.cancellation_.is_cancelled());
    CHECK(apply(app::PlaybackStarted{seek, time_.now(), 90000}).revision_ == paused.revision_);
    SECTION("resume at the saved end")
    {
        const auto completed = apply(app::ResumeCommand{});
        CHECK(completed.state_ == app::PlaybackState::Stopped);
        CHECK_FALSE(completed.session_);
        CHECK_FALSE(completed.atConfirmedEnd_);
    }
    SECTION("step back from the end before resuming")
    {
        const auto back = apply(app::SeekByCommand{-10000});
        CHECK(back.positionMs_ == 80000);
        CHECK_FALSE(back.atConfirmedEnd_);
        CHECK(apply(app::ResumeCommand{}).positionMs_ == 80000);
        const auto reopen = player_.event_context();
        const auto ready  = apply(app::BufferingStarted{reopen});
        CHECK(apply(app::PlaybackEnded{seek, evidence}).revision_ == ready.revision_);
        CHECK(apply(app::PlaybackStarted{reopen, time_.now(), 80000}).state_ == app::PlaybackState::Playing);
    }
}

TEST_CASE_METHOD(NavigationFixture, "a verified candidate can complete a switch at drained EOF",
                 "[application][navigation]")
{
    open(std::nullopt);
    REQUIRE(pause_at_end(90000).durationMs_ == 90000);
    apply(app::SwitchSourceCommand{item_, b_, app::SwitchStartMode::FromCurrentPosition});
    const auto candidate   = player_.event_context();
    const auto beforeGrant = time_.now();
    time_.advance_by(1ms);
    const auto grant = apply(prepared(candidate, b_, 90000));
    REQUIRE(grant.source_ == a_);
    /* A terminal pause receipt is subject to exactly the same permit/target checks as standalone EOF. */
    const auto ready = apply(app::OutputControlReady{candidate});
    REQUIRE(ready.pendingPauseRequest_);
    const bool byReceipt = GENERATE(false, true);
    const auto deliver   = [&](const app::DrainedSeekEnd& evidence) -> app::PlayerResult {
        const app::PlaybackEnded eof{candidate, evidence};
        return byReceipt ? player_.handle(app::PlaybackPaused{candidate, *ready.pendingPauseRequest_, {eof.drain_}})
                         : player_.handle(eof);
    };
    app::DrainedSeekEnd landing{b_, 90000, 90000};
    REQUIRE_FALSE(deliver(landing));
    landing.switchConfirmation_ =
        app::SwitchDrainConfirmation{app::SourceSwitchPermit{domain::Uuid::random_v4()}, time_.now()};
    REQUIRE_FALSE(deliver(landing));
    landing.switchConfirmation_ = app::SwitchDrainConfirmation{permit(grant), beforeGrant};
    REQUIRE_FALSE(deliver(landing));
    landing.switchConfirmation_->confirmedAt_ = time_.now() + 1ms;
    REQUIRE_FALSE(deliver(landing));
    CHECK(player_.snapshot().revision_ == ready.revision_);
    CHECK(player_.snapshot().pendingPauseRequest_ == ready.pendingPauseRequest_);

    landing.switchConfirmation_->confirmedAt_ = time_.now();
    const bool resume                         = GENERATE(false, true);
    if (resume)
    {
        apply(app::ResumeCommand{});
    }
    time_.advance_by(5ms); /* Valid evidence may be delayed in the queue. */
    SECTION("matching candidate, target and measured end")
    {
    }
    SECTION("authorized but the decoder reports a different bound source")
    {
        landing.source_   = c_;
        const auto result = deliver(landing);
        REQUIRE(result);
        const auto& failed = *result;
        REQUIRE(failed.state_ == app::PlaybackState::Failed);
        REQUIRE(failed.error_);
        CHECK(failed.error_->code_ == domain::ErrorCode::ResolveFailed);
        CHECK(failed.source_ == a_);
        CHECK(failed.durationMs_ == 90000);
        return;
    }
    const auto result = deliver(landing);
    REQUIRE(result);
    const auto& end = *result;
    CHECK(end.source_ == b_);
    CHECK_FALSE(end.pendingSourceSwitch_);
    CHECK(end.state_ == (resume ? app::PlaybackState::Stopped : app::PlaybackState::Paused));
    CHECK(end.positionMs_ == (resume ? 0U : 90000U));
    CHECK(end.durationMs_ == 90000);
    CHECK(end.durationMeasured_);
    CHECK_FALSE(end.pipelineRetained_);
    CHECK_FALSE(end.session_);
    CHECK(apply(app::PlaybackEnded{candidate, landing}).revision_ == end.revision_);
}

TEST_CASE_METHOD(NavigationFixture, "a staged switch cannot overwrite the committed source's EOF",
                 "[application][navigation]")
{
    const auto original = open(90000, false);
    progress(original, 89995);
    apply(app::PauseCommand{});
    REQUIRE(apply(app::PlaybackEnded{
                      original, app::DrainedOutput{clock_at(original, time_.now(), 0, 90000), 90000}
    })
                .atConfirmedEnd_);
    apply(app::SwitchSourceCommand{item_, b_, app::SwitchStartMode::FromCurrentPosition});
    const auto candidate = player_.event_context();
    const auto grant     = apply(prepared(candidate, b_, 90000));
    const auto output    = apply(app::OutputControlReady{candidate});
    REQUIRE(output.pendingPauseRequest_);
    CHECK(output.atConfirmedEnd_);
    SECTION("a device release discards the candidate, not A's EOF")
    {
        const auto held = apply(app::PlaybackPaused{
            candidate,
            std::nullopt,
            {app::ReleasedOutput{}, app::DeviceInterruption{1, player_.snapshot().resumeEpoch_}}
        });
        REQUIRE(held.state_ == app::PlaybackState::Paused);
        CHECK(held.source_ == a_);
        CHECK_FALSE(held.pendingSourceSwitch_);
        CHECK_FALSE(held.session_);
        CHECK(held.positionMs_ == 90000);
        CHECK(held.durationMeasured_);
        REQUIRE(held.atConfirmedEnd_);
        const auto resume = apply(app::ResumeCommand{});
        CHECK(resume.state_ == app::PlaybackState::Stopped);
        CHECK_FALSE(resume.session_);
        CHECK(apply(app::PlaybackStarted{
                        candidate, time_.now(), 90000, app::PlaybackSource{b_, true},
                           permit(grant)
        })
                  .revision_ == resume.revision_);
    }
    SECTION("a user release suspends B; resume must not consume A's EOF")
    {
        const auto suspended =
            apply(app::PlaybackPaused{candidate, *output.pendingPauseRequest_, {app::ReleasedOutput{}}});
        REQUIRE(suspended.pendingSourceSwitch_);
        CHECK(suspended.atConfirmedEnd_);
        REQUIRE(apply(app::ResumeCommand{}).state_ == app::PlaybackState::Switching);
        const auto reopened = player_.event_context();
        const auto fresh    = apply(prepared(reopened, b_, 90000));
        const auto started  = apply(app::PlaybackStarted{
            reopened, time_.now(), 90000, app::PlaybackSource{b_, true},
               permit(fresh)
        });
        CHECK(started.source_ == b_);
        CHECK_FALSE(started.atConfirmedEnd_);
        CHECK(started.state_ == app::PlaybackState::Playing);
    }
    SECTION("a candidate's terminal failure does not change the binding or its capability")
    {
        const app::PlaybackFailure failure{
            .error_          = {.code_        = domain::ErrorCode::ResolveFailed,
                                .messageKey_  = "test.candidate_failed",
                                .source_      = a_,
                                .safeDetails_ = {}},
            .sourceSeekable_ = true
        };
        /* Even an error mentioning A is evidence from the candidate's uncommitted attempt. */
        const auto failed = apply(app::PlaybackPaused{candidate, *output.pendingPauseRequest_, {failure}});
        REQUIRE(failed.state_ == app::PlaybackState::Failed);
        CHECK(failed.atConfirmedEnd_);
        CHECK(failed.source_ == a_);
        CHECK_FALSE(failed.pendingSourceSwitch_);
        REQUIRE(apply(app::PlayCommand{}).state_ ==
                app::PlaybackState::Resolving); /* Explicit retry, not a plain resume. */
        CHECK_FALSE(apply(app::BufferingStarted{player_.event_context()}).canSeek_);
    }
}

TEST_CASE_METHOD(NavigationFixture, "a measured source end bounds subsequent navigation", "[application][navigation]")
{
    open(std::nullopt);
    const auto end = pause_at_end(90000);
    REQUIRE(end.positionMs_ == 90000);
    CHECK(end.durationMs_ == 90000);
    REQUIRE(end.durationMeasured_);
    CHECK(apply(app::SeekByCommand{10000}).revision_ == end.revision_);
    CHECK(apply(app::SeekCommand{150000, item_}).revision_ == end.revision_);
    SECTION("clamping a seek to the same saved end does not discard confirmed EOF")
    {
        CHECK(apply(app::ResumeCommand{}).state_ == app::PlaybackState::Stopped);
    }
    SECTION("reopening the same source preserves its measured bound for late clock samples")
    {
        apply(app::SeekByCommand{-5});
        apply(app::ResumeCommand{});
        const auto reopened = player_.event_context();
        apply(app::BufferingStarted{reopened});
        apply(app::PlaybackStarted{
            reopened, time_.now(), 89995, app::PlaybackSource{a_, true}
        });
        const auto capped = progress(reopened, 90500);
        CHECK(capped.state_ == app::PlaybackState::Playing);
        CHECK(capped.positionMs_ == 90000);
        CHECK(capped.durationMs_ == 90000);
        CHECK(capped.durationMeasured_);
        CHECK_FALSE(capped.atConfirmedEnd_); /* Reaching the bound is not a drain notification. */
    }
    SECTION("a shorter seek landing cannot override an already measured end")
    {
        apply(app::SeekCommand{80000, item_});
        apply(app::ResumeCommand{});
        const auto failed = apply(app::PlaybackEnded{
            player_.event_context(), app::DrainedSeekEnd{a_, 80000, 80000}
        });
        CHECK(failed.state_ == app::PlaybackState::Failed);
        CHECK(failed.durationMeasured_);
        CHECK(failed.durationMs_ == 90000);
    }
    SECTION("confirmed frames past the measured end fail and retry at that bound in either delivery order")
    {
        apply(app::SeekCommand{80000, item_});
        apply(app::ResumeCommand{});
        const auto reopen = player_.event_context();
        apply(app::BufferingStarted{reopen});
        const app::PlaybackStarted started{reopen, time_.now(), 80000};
        apply(started);
        time_.advance_by(11s);
        const app::PlaybackClockUpdated tick{reopen, clock_at(reopen, time_.now(), 80000, 10001)};
        const auto                      pause = apply(app::PauseCommand{});
        REQUIRE(pause.pendingPauseRequest_);
        if (GENERATE(false, true))
        {
            CHECK(apply(tick).positionMs_ == pause.positionMs_);
        }
        const app::OutputCheckpoint checkpoint{started, tick.clock_};
        SECTION("drained")
        {
            apply(app::PlaybackEnded{reopen, app::DrainedOutput{tick.clock_}});
        }
        SECTION("released")
        {
            apply(app::PlaybackPaused{reopen, pause.pendingPauseRequest_, {app::ReleasedOutput{checkpoint}}});
        }
        SECTION("failed")
        {
            apply(app::PlaybackFailed{
                reopen,
                {.error_      = {.code_        = domain::ErrorCode::AudioDeviceUnavailable,
                                 .messageKey_  = "test.device_lost",
                                 .safeDetails_ = {}},
                  .checkpoint_ = checkpoint}
            });
        }
        const auto failed = player_.snapshot();
        CHECK(failed.state_ == app::PlaybackState::Failed);
        REQUIRE(failed.error_);
        CHECK(failed.error_->messageKey_ == "player.conflicting_source_end");
        CHECK(failed.source_ == a_);
        CHECK(failed.durationMs_ == 90000);
        CHECK(failed.durationMeasured_);
        CHECK(failed.positionMs_ == 90000);
        CHECK_FALSE(failed.atConfirmedEnd_);
        CHECK(apply(tick).revision_ == failed.revision_);
        const auto retry = apply(app::PlayCommand{});
        CHECK(retry.state_ == app::PlaybackState::Resolving);
        CHECK(retry.positionMs_ == 90000);
        CHECK(retry.generation_ != reopen.generation_);
    }
    SECTION("a drain after actual start cannot replace the same measured end either")
    {
        apply(app::SeekCommand{80000, item_});
        apply(app::ResumeCommand{});
        const auto reopen = player_.event_context();
        apply(app::BufferingStarted{reopen});
        apply(app::PlaybackStarted{reopen, time_.now(), 80000});
        const auto pause = apply(app::PauseCommand{});
        REQUIRE(pause.pendingPauseRequest_);
        const auto               endMs = GENERATE(80000U, 95000U);
        const app::PlaybackEnded eof{
            reopen, app::DrainedOutput{clock_at(reopen, time_.now(), 80000, 0), endMs}
        };
        const auto failed = GENERATE(false, true)
                                ? apply(eof)
                                : apply(app::PlaybackPaused{reopen, *pause.pendingPauseRequest_, {eof.drain_}});
        CHECK(failed.state_ == app::PlaybackState::Failed);
        CHECK(failed.durationMs_ == 90000);
        CHECK(failed.durationMeasured_);
        CHECK(failed.source_ == a_);
        CHECK_FALSE(failed.atConfirmedEnd_);
    }
    SECTION("source A's observed end is not source B's duration")
    {
        apply(app::SwitchSourceCommand{item_, b_, app::SwitchStartMode::FromStart});
        const auto context = player_.event_context();
        const auto proof   = prepared(context, b_, 0);
        const auto staged  = apply(proof);
        CHECK(staged.durationMs_ == 90000);
        const auto bound = apply(app::PlaybackStarted{context, time_.now(), 0, proof.source_, permit(staged)});
        REQUIRE(bound.source_ == b_);
        CHECK_FALSE(bound.durationMs_);
        CHECK_FALSE(bound.durationMeasured_);
        REQUIRE(apply(app::SeekByCommand{120000}).positionMs_ == 120000);
        CHECK(apply(app::PlaybackEnded{
                        player_.event_context(), app::DrainedSeekEnd{b_, 120000, 120000}
        })
                  .durationMs_ == 120000);
    }
}

TEST_CASE_METHOD(NavigationFixture, "a release after actual start preserves the new binding in either delivery order",
                 "[application][navigation]")
{
    progress(open(), 30000);
    const bool switching = GENERATE(false, true);
    if (switching)
    {
        apply(app::SwitchSourceCommand{item_, b_, app::SwitchStartMode::FromStart});
    }
    else
    {
        apply(app::SeekCommand{5000, item_});
    }
    const auto                 ctx   = player_.event_context();
    app::PlaybackStartEvidence proof = app::SeekLanding{5000};
    if (switching)
    {
        proof = permit(apply(prepared(ctx, b_, 0)));
    }
    apply(app::OutputControlReady{ctx});
    const app::PlaybackSource  binding{switching ? b_ : a_, true};
    const app::PlaybackStarted started{ctx, time_.now(), switching ? 0U : 5005U, binding, proof};
    const auto                 pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest_);
    const bool resume = GENERATE(false, true);
    if (resume)
    {
        apply(app::ResumeCommand{});
    }
    const app::PlaybackPaused release{
        ctx, *pause.pendingPauseRequest_, {app::ReleasedOutput{checkpoint_at(started, time_.now(), 0)}}};
    if (GENERATE(false, true))
    {
        apply(app::BufferingStarted{ctx});
        apply(started);
    }
    else if (!switching)
    {
        /* Remember the physical start, but do not announce playback before buffering is ready. */
        const auto before = player_.snapshot();
        CHECK(apply(started).revision_ == before.revision_);
        CHECK(player_.snapshot().state_ == app::PlaybackState::Seeking);
    }
    const auto before  = player_.snapshot();
    const auto settled = apply(release);
    CHECK(settled.revision_ == before.revision_ + 1);
    CHECK(settled.state_ == (resume ? app::PlaybackState::Resolving : app::PlaybackState::Paused));
    CHECK(settled.source_ == binding.id_);
    CHECK(settled.positionMs_ == started.startPositionMs_);
    CHECK_FALSE(settled.pendingSourceSwitch_);
    CHECK(settled.session_.has_value() == resume);
    CHECK(settled.session_ != ctx.session_);
    CHECK(ctx.cancellation_.is_cancelled());
    CHECK_FALSE(settled.pendingPauseRequest_);
    CHECK(apply(app::BufferingStarted{ctx}).revision_ == settled.revision_);
    CHECK(apply(started).revision_ == settled.revision_);
    CHECK(apply(release).revision_ == settled.revision_);
    if (!resume)
    {
        CHECK(apply(app::ResumeCommand{}).state_ == app::PlaybackState::Resolving);
    }
}

TEST_CASE_METHOD(NavigationFixture, "failure after a switched output starts retries the source that actually played",
                 "[application][navigation]")
{
    progress(open(), 30000);
    apply(app::SwitchSourceCommand{item_, b_, app::SwitchStartMode::FromStart});
    const auto                 ctx   = player_.event_context();
    const auto                 grant = permit(apply(prepared(ctx, b_, 0)));
    const app::PlaybackStarted started{
        ctx, time_.now(), 0, app::PlaybackSource{b_, true},
           grant
    };
    apply(app::OutputControlReady{ctx});
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest_);
    if (GENERATE(false, true))
    {
        apply(started);
    }
    const app::PlaybackFailure failure{
        .error_          = {.code_        = domain::ErrorCode::DecodeFailed,
                            .messageKey_  = "test.truncated",
                            .source_      = b_,
                            .safeDetails_ = {}},
        .sourceSeekable_ = false,
        .checkpoint_     = checkpoint_at(started, time_.now(), 0)
    };
    const app::PlaybackFailed fatal{ctx, failure};
    const app::PlaybackPaused receipt{ctx, *pause.pendingPauseRequest_, {failure}};
    const auto                before      = player_.snapshot();
    auto                      invalid     = failure;
    invalid.checkpoint_->start_.evidence_ = app::SourceSwitchPermit{domain::Uuid::random_v4()};
    REQUIRE_FALSE(player_.handle(app::PlaybackFailed{ctx, invalid}));
    REQUIRE_FALSE(player_.handle(app::PlaybackPaused{ctx, *pause.pendingPauseRequest_, {invalid}}));
    CHECK(player_.snapshot().pendingPauseRequest_ == before.pendingPauseRequest_);
    CHECK(player_.snapshot().revision_ == before.revision_);
    const auto failed = GENERATE(false, true) ? apply(fatal) : apply(receipt);
    CHECK(failed.state_ == app::PlaybackState::Failed);
    CHECK(failed.intent_ == app::PlaybackIntent::Pause);
    CHECK(failed.revision_ == before.revision_ + 1);
    CHECK(failed.source_ == b_);
    CHECK(failed.positionMs_ == 0);
    REQUIRE(failed.error_);
    CHECK(failed.error_->messageKey_ == "test.truncated");
    CHECK(apply(receipt).revision_ == failed.revision_);
    CHECK(apply(fatal).revision_ == failed.revision_);
    const auto retry = apply(app::PlayCommand{});
    CHECK(retry.source_ == b_);
    CHECK(retry.positionMs_ == 0);
    const auto reopening = apply(app::BufferingStarted{player_.event_context()});
    CHECK_FALSE(reopening.canSeek_);
    CHECK(apply(started).revision_ == reopening.revision_);
}

TEST_CASE_METHOD(NavigationFixture, "teardown cannot substitute an unverified start or rewind an installed anchor",
                 "[application][navigation]")
{
    const auto old = open();
    apply(app::SwitchSourceCommand{item_, b_, app::SwitchStartMode::FromStart});
    const auto                 ctx   = player_.event_context();
    const auto                 grant = permit(apply(prepared(ctx, b_, 0)));
    const app::PlaybackStarted started{
        ctx, time_.now(), 0, app::PlaybackSource{b_, true},
           grant
    };
    audio::AudioClock clock{ctx.session_, ctx.generation_, 1000, started.startPositionMs_, time_.now()};
    REQUIRE(clock.set_running(true, time_.now()));
    apply(app::OutputControlReady{ctx});
    auto invalid = started;
    SECTION("a start from another operation cannot complete the receipt")
    {
        invalid.context_ = old;
    }
    SECTION("a start was stamped in the future")
    {
        invalid.startedAt_ += 1ms;
    }
    SECTION("the permit was not issued for this candidate")
    {
        invalid.evidence_ = app::SourceSwitchPermit{domain::Uuid::random_v4()};
    }
    SECTION("even an already installed anchor must match all copied fields")
    {
        apply(started);
        time_.advance_by(500ms);
        REQUIRE(clock.observe({ctx.session_, ctx.generation_, 500, {}, time_.now()}));
        REQUIRE(apply(app::PlaybackClockUpdated{ctx, clock.snapshot()}).positionMs_ == 500);
        REQUIRE(clock.snapshot().confirmedPositionMs_ == 0);
        invalid.source_ = app::PlaybackSource{a_, true};
    }
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest_);
    REQUIRE_FALSE(player_.handle(app::PlaybackPaused{
        ctx, *pause.pendingPauseRequest_, {app::ReleasedOutput{checkpoint_at(invalid, time_.now(), 0)}}}));
    CHECK(player_.snapshot().revision_ == pause.revision_);
    CHECK(player_.snapshot().pendingPauseRequest_ == pause.pendingPauseRequest_);
    const auto released = apply(app::PlaybackPaused{
        ctx, pause.pendingPauseRequest_, {app::ReleasedOutput{app::OutputCheckpoint{started, clock.snapshot()}}}});
    CHECK(released.source_ == b_);
    CHECK(released.positionMs_ == (pause.source_ == b_ ? 500U : 0U));
    CHECK_FALSE(released.session_);
}

TEST_CASE_METHOD(NavigationFixture, "release while resuming rebuilds the requested navigation, not the old pipeline",
                 "[application][navigation]")
{
    progress(open(), 30000);
    const bool switching = GENERATE(false, true);
    if (switching)
    {
        apply(app::SwitchSourceCommand{item_, b_, app::SwitchStartMode::FromCurrentPosition});
    }
    else
    {
        apply(app::SeekCommand{60000, item_});
    }
    const auto                             old = player_.event_context();
    std::optional<app::SourceSwitchPermit> oldPermit;
    if (switching)
    {
        oldPermit = permit(apply(prepared(old, b_, 30000)));
    }
    apply(app::OutputControlReady{old});
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest_);
    const app::PlaybackPaused release{old, *pause.pendingPauseRequest_, {app::ReleasedOutput{}}};
    if (GENERATE(false, true))
    {
        const auto held = apply(release);
        REQUIRE_FALSE(held.session_);
        REQUIRE(held.state_ == app::PlaybackState::Paused);
        CHECK(held.positionMs_ == (switching ? 30000 : 60000));
        if (switching)
        {
            REQUIRE(held.pendingSourceSwitch_);
            CHECK_FALSE(held.pendingSourceSwitch_->verified_);
        }
        CHECK(apply(app::OutputControlReady{old}).revision_ == held.revision_);
        apply(app::ResumeCommand{});
    }
    else
    {
        apply(app::ResumeCommand{});
        if (GENERATE(false, true))
        {
            /* The device was lost before this resume reached the audio owner. */
            const app::DeviceInterruption interrupted{1, pause.resumeEpoch_};
            apply(app::PlaybackPaused{
                old, std::nullopt, {app::ReleasedOutput{}, interrupted}
            });
        }
        else
        {
            apply(release);
        }
    }
    const auto restarting = player_.snapshot();
    CHECK(restarting.session_ != old.session_);
    CHECK(old.cancellation_.is_cancelled());
    CHECK(restarting.intent_ == app::PlaybackIntent::Play);
    const auto next = player_.event_context();
    if (switching)
    {
        REQUIRE(restarting.state_ == app::PlaybackState::Switching);
        REQUIRE(restarting.pendingSourceSwitch_);
        CHECK_FALSE(restarting.pendingSourceSwitch_->verified_);
        CHECK(restarting.pendingSourceSwitch_->targetPositionMs_ == 30000);
        const auto proof  = prepared(next, b_, 30000);
        const auto staged = apply(proof);
        REQUIRE_FALSE(player_.handle(app::PlaybackStarted{next, time_.now(), 30000, proof.source_, *oldPermit}));
        CHECK(apply(app::PlaybackStarted{next, time_.now(), 30000, proof.source_, permit(staged)}).source_ == b_);
    }
    else
    {
        CHECK(restarting.state_ == app::PlaybackState::Seeking);
        CHECK(restarting.positionMs_ == 60000);
        apply(app::BufferingStarted{next});
        CHECK(apply(app::PlaybackStarted{
                        next, time_.now(), 60005, app::PlaybackSource{a_, true},
                           app::SeekLanding{60000}
        })
                  .positionMs_ == 60005);
    }
    CHECK(player_.snapshot().state_ == app::PlaybackState::Playing);
}

TEST_CASE_METHOD(NavigationFixture, "a suspended switch retains no authority over a subsequent command",
                 "[application][navigation]")
{
    progress(open(), 30000);
    apply(app::SwitchSourceCommand{item_, b_, app::SwitchStartMode::FromCurrentPosition});
    const auto                 old   = player_.event_context();
    const auto                 proof = prepared(old, b_, 30000);
    const app::PlaybackStarted stale{old, time_.now(), 30000, proof.source_, permit(apply(proof))};
    apply(app::OutputControlReady{old});
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest_);
    const auto suspended = apply(app::PlaybackPaused{old, *pause.pendingPauseRequest_, {app::ReleasedOutput{}}});
    REQUIRE(suspended.pendingSourceSwitch_);
    SECTION("stop cancels the selection")
    {
        REQUIRE_FALSE(apply(app::StopCommand{}).pendingSourceSwitch_);
        CHECK(apply(app::PlayCommand{}).state_ == app::PlaybackState::Resolving);
        CHECK(player_.snapshot().positionMs_ == 0);
    }
    SECTION("loading another item clears the old target")
    {
        const auto replacement = domain::QueueItemId{domain::Uuid::random_v4()};
        const auto loaded      = apply(app::LoadCommand{
            {replacement, track_, 50000, app::PlaybackSource{c_, true}},
            true
        });
        CHECK(loaded.currentItem_ == replacement);
        CHECK_FALSE(loaded.pendingSourceSwitch_);
        CHECK(loaded.source_ == c_);
    }
    SECTION("selecting C requires C's own preparation")
    {
        const auto retry = apply(app::SwitchSourceCommand{item_, c_, app::SwitchStartMode::FromCurrentPosition});
        REQUIRE(retry.pendingSourceSwitch_);
        CHECK(retry.pendingSourceSwitch_->target_ == c_);
        CHECK_FALSE(retry.pendingSourceSwitch_->verified_);
    }
    const auto revision = player_.snapshot().revision_;
    CHECK(apply(stale).revision_ == revision);
    CHECK(apply(app::OutputControlReady{old}).revision_ == revision);
}

TEST_CASE_METHOD(NavigationFixture, "a switched anchor beyond catalog metadata is never moved backwards",
                 "[application][navigation]")
{
    const auto original = open(90000);
    apply(app::PauseCommand{});
    REQUIRE(apply(app::PlaybackEnded{
                      original, app::DrainedOutput{clock_at(original, time_.now(), 0, 91000), 91000}
    })
                .durationMs_ == 91000);
    apply(app::SeekCommand{90500, item_});
    apply(app::SwitchSourceCommand{item_, b_, app::SwitchStartMode::FromCurrentPosition});
    const auto next   = player_.event_context();
    const auto grant  = apply(prepared(next, b_, 90500));
    const auto active = apply(app::PlaybackStarted{
        next, time_.now(), 90500, app::PlaybackSource{b_, true},
           permit(grant)
    });
    CHECK(active.source_ == b_);
    CHECK(active.positionMs_ == 90500);
    CHECK_FALSE(active.durationMs_); /* No duration is known for B; neither A's end nor the disproven hint applies. */
    REQUIRE(active.pendingPauseRequest_);
    apply(app::PlaybackPaused{next, *active.pendingPauseRequest_, {app::RetainedOutput{}}});
    apply(app::ResumeCommand{});
    REQUIRE(progress(next, 90600).positionMs_ == 90600);
    const auto another = apply(app::SwitchSourceCommand{item_, c_, app::SwitchStartMode::FromCurrentPosition});
    REQUIRE(another.pendingSourceSwitch_);
    CHECK(another.pendingSourceSwitch_->targetPositionMs_ == 90600);
}

TEST_CASE_METHOD(NavigationFixture, "a clock passing the catalog hint carries its real position to the next source",
                 "[application][navigation]")
{
    const auto old = open(90000);
    progress(old, 89995);
    apply(app::SwitchSourceCommand{item_, b_, app::SwitchStartMode::FromCurrentPosition});
    const auto next  = player_.event_context();
    const auto proof = prepared(next, b_, 89995);
    const auto grant = permit(apply(proof));
    REQUIRE(apply(app::PlaybackStarted{next, time_.now(), 89995, proof.source_, grant}).durationMs_ == 90000);
    CHECK(progress(old, 100000).durationMs_ == 90000); /* A stale sample cannot discard B's hint. */
    const auto later = progress(next, 90500);
    CHECK_FALSE(later.durationMs_);
    CHECK_FALSE(later.durationMeasured_);
    CHECK(later.positionMs_ == 90500);
    const auto switching = apply(app::SwitchSourceCommand{item_, c_, app::SwitchStartMode::FromCurrentPosition});
    REQUIRE(switching.pendingSourceSwitch_);
    CHECK(switching.pendingSourceSwitch_->targetPositionMs_ == 90500);
}

TEST_CASE_METHOD(NavigationFixture, "a candidate's confirmed end is independent of the committed source's end",
                 "[application][navigation]")
{
    open(std::nullopt);
    REQUIRE(pause_at_end(90000).durationMs_ == 90000);
    apply(app::SeekByCommand{-10});
    apply(app::SwitchSourceCommand{item_, b_, app::SwitchStartMode::FromCurrentPosition});
    const auto next  = player_.event_context();
    const auto grant = apply(prepared(next, b_, 89990));
    REQUIRE(grant.durationMs_ == 90000);
    const auto end = apply(app::PlaybackEnded{
        next, app::DrainedSeekEnd{b_, 89990, 89990, app::SwitchDrainConfirmation{permit(grant), time_.now()}}
    });
    REQUIRE(end.state_ == app::PlaybackState::Paused);
    CHECK(end.source_ == b_);
    CHECK(end.durationMs_ == 89990);
    CHECK(end.positionMs_ == 89990);
}

TEST_CASE_METHOD(NavigationFixture, "only a current source-bound seek to the actual end can complete without a frame",
                 "[application][navigation]")
{
    const auto old = open();
    progress(old, 30000);
    apply(app::SeekCommand{90000, item_});
    const auto          seek = player_.event_context();
    app::DrainedSeekEnd report{a_, 90000, 90000};
    SECTION("stale report after retargeting the seek")
    {
        const auto next = apply(app::SeekCommand{60000, item_});
        CHECK(apply(app::PlaybackEnded{seek, report}).revision_ == next.revision_);
        CHECK(player_.snapshot().state_ == app::PlaybackState::Seeking);
        return;
    }
    SECTION("different source")
    {
        report.source_ = b_;
    }
    SECTION("different target")
    {
        report.targetPositionMs_ = 60000;
    }
    SECTION("stream ended before the requested position")
    {
        report.endPositionMs_ = 60000;
    }
    const auto failed = apply(app::PlaybackEnded{player_.event_context(), report});
    REQUIRE(failed.state_ == app::PlaybackState::Failed);
    REQUIRE(failed.error_);
    CHECK(failed.error_->code_ == domain::ErrorCode::DecodeFailed);
    CHECK(failed.positionMs_ == 30000);
    CHECK(failed.source_ == a_);
}

TEST_CASE_METHOD(NavigationFixture, "a reported nonseekable source stays nonseekable on retry",
                 "[application][navigation]")
{
    const auto original = open();
    progress(original, 30000);
    apply(app::SeekCommand{60000, item_});
    const auto seek = player_.event_context();
    apply(app::BufferingStarted{seek});
    app::PlaybackFailed event{seek,
                              {.error_ = {.code_        = domain::ErrorCode::Unsupported,
                                          .messageKey_  = "test.seek_unsupported",
                                          .source_      = a_,
                                          .operation_   = seek.operation_,
                                          .safeDetails_ = {}}}};
    event.failure_.sourceSeekable_ = GENERATE(std::optional<bool>{false}, std::optional<bool>{});
    const auto failed              = apply(event);
    REQUIRE(failed.state_ == app::PlaybackState::Failed);
    CHECK(failed.positionMs_ == 30000);
    apply(app::PlayCommand{});
    const auto retry = player_.event_context();
    CHECK_FALSE(apply(app::BufferingStarted{retry}).canSeek_);
    REQUIRE_FALSE(player_.handle(app::SeekCommand{60000, item_}));
    SECTION("no new capability in the output binding")
    {
        CHECK_FALSE(apply(app::PlaybackStarted{retry, time_.now(), 0}).canSeek_);
        CHECK_FALSE(player_.handle(app::SeekByCommand{10000}));
    }
    SECTION("only a fresh binding can re-enable seeking")
    {
        const auto playing = apply(app::PlaybackStarted{
            retry, time_.now(), 0, app::PlaybackSource{a_, true}
        });
        REQUIRE(playing.canSeek_);
        CHECK(apply(event).revision_ == playing.revision_); /* The old failure cannot revoke it again. */
        CHECK(apply(app::SeekByCommand{10000}).state_ == app::PlaybackState::Seeking);
    }
}

TEST_CASE_METHOD(NavigationFixture, "unrelated failures do not revoke the committed source's seek capability",
                 "[application][navigation]")
{
    open();
    apply(app::SeekCommand{60000, item_});
    const auto          seek = player_.event_context();
    app::PlaybackFailed event{seek,
                              {.error_ = {.code_        = domain::ErrorCode::Unsupported,
                                          .messageKey_  = "test.unsupported",
                                          .source_      = a_,
                                          .safeDetails_ = {}}}};
    SECTION("the decoder explicitly confirms the source is still seekable")
    {
        event.failure_.sourceSeekable_ = true;
    }
    SECTION("non-capability error on the same source")
    {
        event.failure_.error_.code_ = domain::ErrorCode::DecodeFailed;
    }
    SECTION("capability loss is not for this source")
    {
        event.failure_.error_.source_  = b_;
        event.failure_.sourceSeekable_ = false;
    }
    SECTION("unsupported but no source is identified")
    {
        event.failure_.error_.source_.reset();
    }
    SECTION("even a same-ID switch candidate is not the committed binding")
    {
        apply(app::PlaybackPaused{
            seek, std::nullopt, {app::RetainedOutput{}, app::DeviceInterruption{1, player_.snapshot().resumeEpoch_}}
        });
        apply(app::SwitchSourceCommand{item_, a_, app::SwitchStartMode::FromStart});
        event.context_                 = player_.event_context();
        event.failure_.sourceSeekable_ = false;
    }
    REQUIRE(apply(event).state_ == app::PlaybackState::Failed);
    apply(app::PlayCommand{});
    CHECK(apply(app::BufferingStarted{player_.event_context()}).canSeek_);
}

TEST_CASE_METHOD(NavigationFixture, "a seek landing must confirm the bounded target on the actual source",
                 "[application][navigation]")
{
    const auto old = open();
    progress(old, 30000);
    REQUIRE(apply(app::SeekByCommand{80000}).positionMs_ == 90000);
    const auto current = player_.event_context();
    apply(app::BufferingStarted{current});
    app::PlaybackStarted landing{
        current, time_.now(), 90005, app::PlaybackSource{a_, true},
           app::SeekLanding{90000}
    };
    SECTION("the first playable frame can disprove an unmeasured catalog end")
    {
        const auto accepted = apply(landing);
        CHECK(accepted.state_ == app::PlaybackState::Playing);
        CHECK(accepted.positionMs_ == 90005);
        CHECK_FALSE(accepted.durationMs_);
        return;
    }
    SECTION("a matching number alone is not a decoder seek result")
    {
        landing.startPositionMs_ = 90000;
        landing.evidence_        = std::monostate{};
    }
    SECTION("the decoder landed a different request")
    {
        landing.evidence_ = app::SeekLanding{80000};
    }
    SECTION("the output is not source-bound")
    {
        landing.source_.reset();
    }
    SECTION("the output is bound to a different source")
    {
        landing.source_->id_ = b_;
    }
    SECTION("the decoder did not discard pre-target frames")
    {
        landing.startPositionMs_ = 0;
    }
    const auto failed = apply(landing);
    REQUIRE(failed.state_ == app::PlaybackState::Failed);
    REQUIRE(failed.error_);
    CHECK(failed.error_->code_ == domain::ErrorCode::DecodeFailed);
    CHECK(failed.source_ == a_);
    CHECK(failed.positionMs_ == 30000);
}

TEST_CASE_METHOD(NavigationFixture, "a released pause saves a position without demanding a live seek on resume",
                 "[application][navigation]")
{
    const auto old = open();
    progress(old, 30000);
    apply(app::SeekCommand{60000, item_});
    const auto seek = player_.event_context();
    apply(app::BufferingStarted{seek});
    apply(app::OutputControlReady{seek});
    const auto pause = apply(app::PauseCommand{});
    REQUIRE(pause.pendingPauseRequest_);
    const auto released = apply(app::PlaybackPaused{seek, *pause.pendingPauseRequest_, {app::ReleasedOutput{}}});
    CHECK_FALSE(released.session_);
    CHECK(released.positionMs_ == 60000); /* The unfinished drag survives unless explicitly superseded below. */
    CHECK(apply(app::SeekCommand{10000, item_}).positionMs_ == 10000);
    CHECK(apply(app::ResumeCommand{}).positionMs_ == 10000);
    const auto next      = player_.event_context();
    const auto buffering = apply(app::BufferingStarted{next});
    CHECK(apply(app::PlaybackStarted{
                    seek, time_.now(), 60005, app::PlaybackSource{a_, true},
                       app::SeekLanding{60000}
    })
              .revision_ == buffering.revision_);
    const auto reopened = apply(app::PlaybackStarted{
        next, time_.now(), 0, app::PlaybackSource{a_, false}
    });
    CHECK(reopened.state_ == app::PlaybackState::Playing);
    CHECK_FALSE(reopened.canSeek_);
    CHECK(reopened.positionMs_ == 0);
    CHECK(progress(next, 100).positionMs_ == 100);
}

TEST_CASE_METHOD(NavigationFixture, "failed or superseded candidates never replace the committed source",
                 "[application][navigation]")
{
    const auto old = open();
    progress(old, 30000);
    apply(app::SwitchSourceCommand{item_, b_, app::SwitchStartMode::FromCurrentPosition});
    const auto rejected  = player_.event_context();
    const auto oldPermit = permit(apply(prepared(rejected, b_, 30000)));
    apply(app::SwitchSourceCommand{item_, c_, app::SwitchStartMode::FromCurrentPosition});
    const auto current = player_.event_context();
    const auto before  = player_.snapshot();
    CHECK(apply(prepared(rejected, b_, 30000)).revision_ == before.revision_);
    CHECK(apply(app::PlaybackStarted{
                    rejected, time_.now(), 30000, app::PlaybackSource{b_, true},
                       oldPermit
    })
              .revision_ == before.revision_);
    auto proof = prepared(current, c_, 30000);
    SECTION("different source")
    {
        proof.source_.id_ = b_;
    }
    SECTION("different track")
    {
        proof.track_ = domain::TrackId{domain::Uuid::random_v4()};
    }
    SECTION("cannot seek")
    {
        proof.source_.seekable_ = false;
    }
    SECTION("no timeline verification")
    {
        proof.timelineAligned_ = false;
    }
    SECTION("would silently start from zero")
    {
        proof.startPositionMs_ = 0;
    }
    SECTION("actual start differs after validation")
    {
        const auto grant = permit(apply(proof));
        apply(app::PlaybackStarted{current, time_.now(), 0, proof.source_, grant});
    }
    SECTION("actual start has no source binding")
    {
        const auto grant = permit(apply(proof));
        apply(app::PlaybackStarted{current, time_.now(), 30000, std::nullopt, grant});
    }
    SECTION("actual output source differs from the validated source")
    {
        const auto verified = apply(proof);
        REQUIRE_FALSE(player_.handle(app::PlaybackStarted{current, time_.now(), 30000, proof.source_, oldPermit}));
        REQUIRE(player_.snapshot().revision_ == verified.revision_);
        apply(app::PlaybackStarted{
            current, time_.now(), 30000, app::PlaybackSource{b_, true},
               permit(verified)
        });
    }
    if (player_.snapshot().state_ != app::PlaybackState::Failed)
    {
        apply(proof);
    }
    const auto failed = player_.snapshot();
    REQUIRE(failed.state_ == app::PlaybackState::Failed);
    REQUIRE(failed.error_);
    CHECK(failed.error_->code_ == domain::ErrorCode::ResolveFailed);
    CHECK(failed.source_ == a_);
    CHECK(failed.positionMs_ == 30000);
    CHECK_FALSE(failed.pendingSourceSwitch_);
    CHECK(current.cancellation_.is_cancelled());
    CHECK(progress(current, 0).revision_ == failed.revision_);
}

TEST_CASE_METHOD(NavigationFixture, "rapid slider releases retain only the final generation",
                 "[application][navigation]")
{
    open();
    apply(app::PauseCommand{});
    apply(app::SeekCommand{20000, item_});
    const auto first = player_.event_context();
    const auto last  = apply(app::SeekCommand{5000, item_});
    CHECK(last.intent_ == app::PlaybackIntent::Pause);
    const auto current = player_.event_context();
    REQUIRE(first.cancellation_.is_cancelled());
    CHECK(apply(app::BufferingStarted{first}).revision_ == last.revision_);
    CHECK(apply(app::PlaybackStarted{first, time_.now(), 20000}).revision_ == last.revision_);
    apply(app::BufferingStarted{current});
    const auto ready = apply(app::PlaybackStarted{
        current, time_.now(), 5005, app::PlaybackSource{a_, true},
           app::SeekLanding{5000}
    });
    CHECK(ready.state_ == app::PlaybackState::Paused);
    CHECK(ready.positionMs_ == 5005);
}

TEST_CASE_METHOD(NavigationFixture, "switch retry uses confirmed position rather than an unsuccessful seek",
                 "[application][navigation]")
{
    const auto old = open();
    progress(old, 8000);
    REQUIRE(apply(app::SeekCommand{30000, item_}).positionMs_ == 30000);
    const auto failed = apply(app::PlaybackFailed{player_.event_context(),
                                                  {.error_ = {.code_        = domain::ErrorCode::DecodeFailed,
                                                              .messageKey_  = "test.decode_failed",
                                                              .safeDetails_ = {}}}});
    CHECK(failed.positionMs_ == 8000);
    const auto switchAttempt = apply(app::SwitchSourceCommand{item_, b_, app::SwitchStartMode::FromCurrentPosition});
    REQUIRE(switchAttempt.pendingSourceSwitch_);
    CHECK(switchAttempt.pendingSourceSwitch_->targetPositionMs_ == 8000);
    CHECK(switchAttempt.intent_ == app::PlaybackIntent::Play);
    const auto current  = player_.event_context();
    const auto verified = apply(prepared(current, b_, 8000));
    CHECK(verified.source_ == a_);
    SECTION("stop invalidates the staged candidate")
    {
        apply(app::StopCommand{});
    }
    SECTION("releasing an unconfirmed pipeline keeps the original source")
    {
        apply(app::PlaybackPaused{
            current,
            std::nullopt,
            {app::ReleasedOutput{}, app::DeviceInterruption{1, player_.snapshot().resumeEpoch_}}
        });
    }
    const auto discarded = player_.snapshot();
    CHECK_FALSE(discarded.pendingSourceSwitch_);
    CHECK(discarded.source_ == a_);
    CHECK(apply(app::PlaybackStarted{
                    current, time_.now(), 8000, app::PlaybackSource{b_, true},
                       permit(verified)
    })
              .revision_ == discarded.revision_);
}

TEST_CASE_METHOD(NavigationFixture, "SELECT-03 exact variant participates in navigation identity and output proof",
                 "[application][navigation]")
{
    open();
    const domain::VariantId        x{domain::Uuid::random_v4()}, y{domain::Uuid::random_v4()};
    const app::SwitchSourceCommand first{item_, a_, app::SwitchStartMode::FromStart, x};
    const auto                     selecting = apply(first);
    const auto                     stale     = player_.event_context();
    auto                           old       = prepared(stale, a_, 0);
    old.source_.edition_                     = {.variant_ = x, .extent_ = domain::MediaExtent::FullTrack};
    const auto oldPermit                     = permit(apply(old));
    CHECK(apply(first).generation_ == selecting.generation_);
    const auto next = apply(app::SwitchSourceCommand{item_, a_, app::SwitchStartMode::FromStart, y});
    REQUIRE(next.generation_ > selecting.generation_);
    REQUIRE(next.pendingSourceSwitch_->exactVariant_ == y);
    CHECK(apply(old).revision_ == next.revision_);
    CHECK(apply(app::PlaybackStarted{stale, time_.now(), 0, old.source_, oldPermit}).revision_ == next.revision_);
    auto proof             = prepared(player_.event_context(), a_, 0);
    proof.source_.edition_ = {.variant_ = y, .extent_ = domain::MediaExtent::FullTrack};
    SECTION("supplied preview cannot satisfy the locked full variant")
    {
        proof.source_.edition_.extent_ = domain::MediaExtent::Preview;
        CHECK(apply(proof).state_ == app::PlaybackState::Failed);
    }
    SECTION("prepare cannot authorize the other variant")
    {
        proof.source_.edition_.variant_ = x;
        CHECK(apply(proof).state_ == app::PlaybackState::Failed);
    }
    SECTION("actual binding is published only after matching start")
    {
        const auto ready = apply(proof);
        REQUIRE(ready.activeBinding_);
        CHECK_FALSE(ready.activeBinding_->edition_.variant_);
        const auto binding = apply(app::PlaybackStarted{proof.context_, time_.now(), 0, proof.source_, permit(ready)});
        CHECK(binding.activeBinding_ == proof.source_);
    }
    SECTION("matching permit cannot substitute other media")
    {
        const auto grant = permit(apply(proof));
        CHECK(apply(app::PlaybackStarted{proof.context_, time_.now(), 0, old.source_, grant}).state_ ==
              app::PlaybackState::Failed);
    }
}

TEST_CASE_METHOD(NavigationFixture, "SELECT-04 full recording does not inherit same-source preview end",
                 "[application][navigation]")
{
    const domain::VariantId id{domain::Uuid::random_v4()};
    app::PlaybackSource     preview{
        a_, true, {id, domain::MediaExtent::Preview}
    };
    preview.edition_.previewEndMs_ = 30000;
    apply(app::LoadCommand{
        {item_, track_, 180000, preview},
        true
    });
    const auto first = player_.event_context();
    apply(app::BufferingStarted{first});
    apply(at_preview_frame(first, preview));
    apply(app::PauseCommand{});
    apply(app::SeekCommand{30000, item_});
    const auto end = apply(app::PlaybackEnded{
        player_.event_context(), app::DrainedSeekEnd{a_, 30000, 30000, std::nullopt, preview.edition_}
    });
    REQUIRE(end.durationMeasured_);
    REQUIRE(end.durationMs_ == 30000);
    apply(app::SwitchSourceCommand{item_, a_, app::SwitchStartMode::FromStart, id});
    const auto ctx        = player_.event_context();
    auto       full       = prepared(ctx, a_, 0);
    full.source_.edition_ = {id, domain::MediaExtent::FullTrack};
    const auto grant      = permit(apply(full));
    const auto started    = apply(app::PlaybackStarted{ctx, time_.now(), 0, full.source_, grant});
    REQUIRE(started.activeBinding_ == full.source_);
    CHECK_FALSE(started.durationMeasured_);
    CHECK_FALSE(started.atConfirmedEnd_);
    time_.advance_by(180s);
    const auto finished = apply(app::PlaybackEnded{
        ctx, app::DrainedOutput{clock_at(ctx, time_.now(), 0, 180000), 180000}
    });
    CHECK(finished.state_ == app::PlaybackState::Paused);
    CHECK(finished.durationMeasured_);
    CHECK(finished.durationMs_ == 180000);
}

TEST_CASE_METHOD(NavigationFixture, "only the verified media revision keeps its measured EOF",
                 "[application][navigation]")
{
    const domain::VariantId      variant{domain::Uuid::random_v4()};
    const domain::MediaVersionId version{domain::Uuid::random_v4()};
    app::PlaybackSource          binding{
        a_, true, {variant, domain::MediaExtent::FullTrack, version}
    };
    apply(app::LoadCommand{
        {item_, track_, std::nullopt, binding},
        true, variant
    });
    auto ctx = player_.event_context();
    apply(app::BufferingStarted{ctx});
    apply(app::PlaybackStarted{ctx, time_.now(), 0, binding});
    apply(app::PauseCommand{});
    apply(app::SeekCommand{30000, item_});
    REQUIRE(apply(app::PlaybackEnded{
                      player_.event_context(), app::DrainedSeekEnd{a_, 30000, 30000, std::nullopt, binding.edition_}
    })
                .durationMeasured_);
    apply(app::SwitchSourceCommand{item_, a_, app::SwitchStartMode::FromStart, variant});
    ctx                = player_.event_context();
    auto proof         = prepared(ctx, a_, 0);
    proof.source_      = binding;
    const bool changed = GENERATE(false, true);
    if (changed)
        proof.source_.edition_.version_ = domain::MediaVersionId{domain::Uuid::random_v4()};
    proof.source_.seekable_ = false;
    const auto grant        = permit(apply(proof));
    const auto committed    = apply(app::PlaybackStarted{ctx, time_.now(), 0, proof.source_, grant});
    CHECK(committed.durationMeasured_ == !changed);
    CHECK(committed.durationMs_.has_value() == !changed);
}

TEST_CASE_METHOD(NavigationFixture, "exact initial load rejects substitution without replacing the playing item",
                 "[application][navigation]")
{
    open();
    const auto              initial = player_.snapshot();
    const domain::VariantId id{domain::Uuid::random_v4()};
    app::PlaybackSource     binding{
        b_, true, {id, domain::MediaExtent::Preview}
    };
    REQUIRE_FALSE(player_.handle(app::LoadCommand{
        {item_, track_, 180000, binding},
        true, id
    }));
    CHECK(player_.snapshot().revision_ == initial.revision_);
    binding.edition_.extent_ = domain::MediaExtent::FullTrack;
    apply(app::LoadCommand{
        {item_, track_, 180000, binding},
        true, id
    });
    const auto ctx = player_.event_context();
    apply(app::BufferingStarted{ctx});
    REQUIRE_FALSE(player_.handle(app::PlaybackStarted{ctx, time_.now(), 0}));
    CHECK_FALSE(player_.snapshot().activeBinding_);
    CHECK(apply(app::PlaybackStarted{ctx, time_.now(), 0, binding}).activeBinding_ == binding);
}

TEST_CASE_METHOD(NavigationFixture, "source-only resolution enriches metadata but confirmed output cannot substitute",
                 "[application][navigation]")
{
    const domain::VariantId x{domain::Uuid::random_v4()};
    app::PlaybackSource     full{
        a_, true, {x, domain::MediaExtent::FullTrack},
          domain::MediaQuality::Lossless
    };
    apply(app::LoadCommand{
        {item_, track_, 180000, app::PlaybackSource{a_, true}},
        true
    });
    const auto ctx = player_.event_context();
    apply(app::BufferingStarted{ctx});
    SECTION("direct confirmed start")
    {
        CHECK(apply(app::PlaybackStarted{ctx, time_.now(), 0, full}).activeBinding_ == full);
    }
    SECTION("resolution is not a committed start")
    {
        auto other = full;
        other.id_  = b_;
        REQUIRE_FALSE(player_.handle(app::SourceResolved{ctx, other}));
        CHECK_FALSE(apply(app::SourceResolved{ctx, full}).activeBinding_);
        auto wrong              = full;
        wrong.edition_.variant_ = domain::VariantId{domain::Uuid::random_v4()};
        REQUIRE_FALSE(player_.handle(app::PlaybackStarted{ctx, time_.now(), 0, wrong}));
        CHECK(apply(app::PlaybackStarted{ctx, time_.now(), 0, full}).activeBinding_ == full);
    }
    SECTION("stop and play rechecks the selected source not its old preview edition")
    {
        auto preview             = full;
        preview.edition_.extent_ = domain::MediaExtent::Preview;
        CHECK(apply(app::PlaybackStarted{ctx, time_.now(), 0, preview}).activeBinding_ == preview);
        apply(app::StopCommand{});
        apply(app::PlayCommand{});
        auto next = player_.event_context();
        apply(app::SourceResolved{next, full});
        apply(app::BufferingStarted{next});
        CHECK(apply(app::PlaybackStarted{next, time_.now(), 0, full}).activeBinding_ == full);
    }
}

TEST_CASE_METHOD(NavigationFixture, "a preview never borrows the catalog duration for seek",
                 "[application][navigation]")
{
    app::PlaybackSource clip{
        a_, true, {std::nullopt, domain::MediaExtent::Preview}
    };
    const bool known = GENERATE(false, true);
    if (known)
        clip.edition_.previewEndMs_ = 30000;
    auto loaded = apply(app::LoadCommand{
        {item_, track_, 180000, clip},
        true
    });
    REQUIRE(loaded.durationMs_ == clip.edition_.previewEndMs_);
    auto ctx = player_.event_context();
    apply(app::BufferingStarted{ctx});
    auto playing = apply(known ? at_preview_frame(ctx, clip) : app::PlaybackStarted{ctx, time_.now(), 0, clip});
    CHECK(playing.canSeek_ == known);
    if (known)
    {
        CHECK(apply(app::SeekCommand{120000, item_}).positionMs_ == 30000);
    }
    else
    {
        CHECK_FALSE(player_.handle(app::SeekCommand{120000, item_}));
    }
}

TEST_CASE_METHOD(NavigationFixture, "locked variant stays locked when replay rechecks entitlements",
                 "[application][navigation]")
{
    const domain::VariantId x{domain::Uuid::random_v4()};
    app::PlaybackSource     full{
        a_, true, {x, domain::MediaExtent::FullTrack}
    };
    apply(app::LoadCommand{
        {item_, track_, 180000, app::PlaybackSource{a_, true}},
        true, x
    });
    auto ctx = player_.event_context();
    apply(app::SourceResolved{ctx, full});
    apply(app::BufferingStarted{ctx});
    apply(app::PlaybackStarted{ctx, time_.now(), 0, full});
    apply(app::StopCommand{});
    apply(app::PlayCommand{});
    auto replay             = player_.event_context();
    auto wrong              = full;
    wrong.edition_.variant_ = domain::VariantId{domain::Uuid::random_v4()};
    REQUIRE_FALSE(player_.handle(app::SourceResolved{replay, wrong}));
    REQUIRE_FALSE(player_.handle(app::PlaybackStarted{replay, time_.now(), 0, wrong}));
    apply(app::SourceResolved{replay, full});
    apply(app::BufferingStarted{replay});
    CHECK(apply(app::PlaybackStarted{replay, time_.now(), 0, full}).activeBinding_ == full);
}

TEST_CASE_METHOD(NavigationFixture, "an exact load rejects known conflicts but resolves incomplete catalog hints",
                 "[application][navigation][binding]")
{
    const domain::VariantId x{domain::Uuid::random_v4()}, y{domain::Uuid::random_v4()};
    app::PlaybackSource     hint{
        a_, true, {x, domain::MediaExtent::Unknown}
    };
    const app::PlaybackSource full{
        a_, true, {x, domain::MediaExtent::FullTrack, domain::MediaVersionId{domain::Uuid::random_v4()}}
    };
    SECTION("known variant, unknown extent")
    {
    }
    SECTION("known extent, no variant key yet")
    {
        hint.edition_ = {.extent_ = domain::MediaExtent::FullTrack};
    }
    SECTION("different known variant, unknown extent")
    {
        hint.edition_.variant_ = y;
        REQUIRE_FALSE(player_.handle(app::LoadCommand{
            {item_, track_, 180000, hint},
            true, x
        }));
        CHECK(player_.snapshot().state_ == app::PlaybackState::Idle);
        return;
    }
    const auto loaded = apply(app::LoadCommand{
        {item_, track_, 180000, hint},
        true, x
    });
    REQUIRE_FALSE(loaded.activeBinding_);
    const auto ctx = player_.event_context();
    apply(app::BufferingStarted{ctx});
    REQUIRE_FALSE(player_.handle(app::PlaybackStarted{ctx, time_.now(), 0, hint}));
    auto wrong              = full;
    wrong.edition_.variant_ = y;
    REQUIRE_FALSE(player_.handle(app::SourceResolved{ctx, wrong}));
    wrong                  = full;
    wrong.edition_.extent_ = domain::MediaExtent::Preview;
    REQUIRE_FALSE(player_.handle(app::SourceResolved{ctx, wrong}));
    const auto resolved = apply(app::SourceResolved{ctx, full});
    REQUIRE_FALSE(resolved.activeBinding_);
    wrong = full;
    wrong.edition_.version_.reset();
    REQUIRE_FALSE(player_.handle(app::PlaybackStarted{ctx, time_.now(), 0, wrong}));
    CHECK(apply(app::PlaybackStarted{ctx, time_.now(), 0, full}).activeBinding_ == full);
}

TEST_CASE_METHOD(NavigationFixture, "a frameless restored end commits only the resolution for this attempt",
                 "[application][navigation][binding]")
{
    const app::PlaybackSource hint{a_, true};
    const app::PlaybackSource verified{
        a_,
        true,
        {domain::VariantId{domain::Uuid::random_v4()}, domain::MediaExtent::FullTrack},
        domain::MediaQuality::Lossless
    };
    apply(app::LoadCommand{
        {item_, track_, 180000, hint},
        true
    });
    const auto first = player_.event_context();
    apply(app::BufferingStarted{first});
    const bool savedWhileReleased = GENERATE(true, false);
    if (savedWhileReleased)
        release_before_start(first);
    const auto positioned = apply(app::SeekCommand{30000, item_});
    REQUIRE(positioned.positionMs_ == 30000);
    if (savedWhileReleased)
        apply(app::ResumeCommand{});
    const auto reopened = player_.event_context();
    const auto resolved = apply(app::SourceResolved{reopened, verified});
    REQUIRE_FALSE(resolved.activeBinding_);
    apply(app::PauseCommand{});
    const bool matchesResolution = GENERATE(true, false);
    const auto ended             = apply(app::PlaybackEnded{
        reopened,
        app::DrainedSeekEnd{a_, 30000, 30000, std::nullopt, matchesResolution ? verified.edition_ : hint.edition_}
    });
    if (matchesResolution)
    {
        CHECK(ended.state_ == app::PlaybackState::Paused);
        CHECK(ended.activeBinding_ == verified);
        CHECK(ended.durationMeasured_);
        CHECK(ended.durationMs_ == 30000);
        CHECK(ended.atConfirmedEnd_);
    }
    else
    {
        CHECK(ended.state_ == app::PlaybackState::Failed);
        REQUIRE(ended.error_);
        CHECK(ended.error_->code_ == domain::ErrorCode::DecodeFailed);
        CHECK_FALSE(ended.activeBinding_);
        CHECK_FALSE(ended.atConfirmedEnd_);
        CHECK_FALSE(ended.durationMeasured_);
    }
}

TEST_CASE_METHOD(NavigationFixture, "resolution refusing an explicit seek cannot subsequently confirm a frameless end",
                 "[application][navigation][binding]")
{
    open();
    apply(app::SeekCommand{30000, item_});
    const auto seek   = player_.event_context();
    const auto failed = apply(app::SourceResolved{
        seek, app::PlaybackSource{a_, false}
    });
    REQUIRE(failed.state_ == app::PlaybackState::Failed);
    REQUIRE(failed.error_);
    CHECK(failed.error_->code_ == domain::ErrorCode::Unsupported);
    const auto late = apply(app::PlaybackEnded{
        seek, app::DrainedSeekEnd{a_, 30000, 30000}
    });
    CHECK(late.revision_ == failed.revision_);
    CHECK_FALSE(late.atConfirmedEnd_);
}

TEST_CASE_METHOD(NavigationFixture, "a pre-start release drops the unpublished resolution across generations",
                 "[application][navigation][binding]")
{
    const app::PlaybackSource preview{
        a_, true, {domain::VariantId{domain::Uuid::random_v4()}, domain::MediaExtent::Preview, std::nullopt, 30000}
    };
    const app::PlaybackSource full{
        a_, true, {domain::VariantId{domain::Uuid::random_v4()}, domain::MediaExtent::FullTrack}
    };
    apply(app::LoadCommand{
        {item_, track_, 180000, app::PlaybackSource{a_, true}},
        true
    });
    SECTION("no committed media")
    {
    }
    SECTION("a fresh replay must not inherit an even older committed edition")
    {
        const auto first = player_.event_context();
        apply(app::BufferingStarted{first});
        apply(at_preview_frame(first, preview));
        apply(app::StopCommand{});
        apply(app::PlayCommand{});
    }
    const auto old       = player_.event_context();
    const auto resolving = apply(app::SourceResolved{old, preview});
    release_before_start(old);
    if (!resolving.activeBinding_)
    {
        CHECK(resolving.durationMs_ == 30000);
        CHECK(player_.snapshot().durationMs_ == 180000); /* The uncommitted preview limit died with its input. */
    }
    apply(app::ResumeCommand{});
    const auto current = player_.event_context();
    REQUIRE(current.generation_ > old.generation_);
    CHECK(old.cancellation_.is_cancelled());
    const auto reopened = player_.snapshot();
    CHECK(apply(app::SourceResolved{old, preview}).revision_ == reopened.revision_);
    auto other = full;
    other.id_  = b_;
    REQUIRE_FALSE(player_.handle(app::SourceResolved{current, other}));
    CHECK(apply(app::SourceResolved{current, full}).activeBinding_ == resolving.activeBinding_);
    apply(app::BufferingStarted{current});
    REQUIRE_FALSE(player_.handle(at_preview_frame(current, preview)));
    CHECK(apply(app::PlaybackStarted{current, time_.now(), 0, full}).activeBinding_ == full);
}

TEST_CASE_METHOD(NavigationFixture, "a pre-start release retains the exact choice but not the old version",
                 "[application][navigation][binding]")
{
    const domain::VariantId   x{domain::Uuid::random_v4()};
    const app::PlaybackSource oldMedia{
        a_, true, {x, domain::MediaExtent::FullTrack, domain::MediaVersionId{domain::Uuid::random_v4()}}
    };
    apply(app::LoadCommand{
        {item_, track_, 180000, app::PlaybackSource{a_, true}},
        true, x
    });
    const auto old = player_.event_context();
    apply(app::SourceResolved{old, oldMedia});
    release_before_start(old);
    apply(app::ResumeCommand{});
    const auto current      = player_.event_context();
    auto       wrong        = oldMedia;
    wrong.edition_.variant_ = domain::VariantId{domain::Uuid::random_v4()};
    REQUIRE_FALSE(player_.handle(app::SourceResolved{current, wrong}));
    auto newMedia              = oldMedia;
    newMedia.edition_.version_ = domain::MediaVersionId{domain::Uuid::random_v4()};
    apply(app::SourceResolved{current, newMedia});
    apply(app::BufferingStarted{current});
    REQUIRE_FALSE(player_.handle(app::PlaybackStarted{current, time_.now(), 0, oldMedia}));
    const auto playing = apply(app::PlaybackStarted{current, time_.now(), 0, newMedia});
    CHECK(playing.activeBinding_ == newMedia);
}

TEST_CASE_METHOD(NavigationFixture, "a seek before first output pins the timeline being displayed",
                 "[application][navigation][boundary]")
{
    const app::PlaybackSource full{
        a_,
        true,
        {domain::VariantId{domain::Uuid::random_v4()}, domain::MediaExtent::FullTrack},
        domain::MediaQuality::Lossless
    };
    const app::PlaybackSource preview{
        a_, true, {domain::VariantId{domain::Uuid::random_v4()}, domain::MediaExtent::Preview, std::nullopt, 30000}
    };
    const auto hint = GENERATE(false, true) ? full : app::PlaybackSource{a_, true};
    apply(app::LoadCommand{
        {item_, track_, 180000, hint},
        true
    });
    const auto first         = player_.event_context();
    const auto initialBuffer = apply(app::BufferingStarted{first});
    if (hint.edition_.variant_)
        CHECK_FALSE(initialBuffer.canSeek_); /* The catalogue is not a verified timeline. */
    apply(app::SourceResolved{first, full});
    REQUIRE(apply(app::BufferingStarted{first}).canSeek_);
    REQUIRE(apply(app::SeekCommand{5000, item_}).state_ == app::PlaybackState::Seeking);
    if (GENERATE(false, true))
    {
        /* Releasing before the landing must keep the outstanding user seek, not just its number. */
        release_before_start(player_.event_context());
        apply(app::ResumeCommand{});
    }
    if (GENERATE(false, true))
    {
        apply(app::BufferingStarted{player_.event_context()});
        REQUIRE(apply(app::SeekByCommand{1000}).positionMs_ == 6000);
    }
    const auto target = player_.snapshot().positionMs_;
    const auto seek   = player_.event_context();
    REQUIRE_FALSE(player_.handle(app::SourceResolved{seek, preview}));
    SECTION("valid full-track landing")
    {
        apply(app::SourceResolved{seek, full});
        apply(app::BufferingStarted{seek});
        const auto active = apply(app::PlaybackStarted{seek, time_.now(), target, full, app::SeekLanding{target}});
        CHECK(active.activeBinding_ == full);
        CHECK(active.positionMs_ == target);
    }
    SECTION("wrong frameless EOF does not bind or publish a duration")
    {
        const auto failed = apply(app::PlaybackEnded{
            seek, app::DrainedSeekEnd{a_, target, target, std::nullopt, preview.edition_}
        });
        CHECK(failed.state_ == app::PlaybackState::Failed);
        CHECK_FALSE(failed.activeBinding_);
        CHECK_FALSE(failed.durationMeasured_);
    }
    SECTION("combined start and landing cannot select another edition either")
    {
        const auto failed = apply(at_preview_frame(seek, preview, target, 1000, app::SeekLanding{target}));
        CHECK(failed.state_ == app::PlaybackState::Failed);
        CHECK_FALSE(failed.activeBinding_);
    }
}

TEST_CASE_METHOD(NavigationFixture, "a saved pre-start position retains its edition across a failed recovery",
                 "[application][navigation][boundary]")
{
    const app::PlaybackSource full{
        a_, true, {domain::VariantId{domain::Uuid::random_v4()}, domain::MediaExtent::FullTrack}
    };
    const app::PlaybackSource preview{
        a_, true, {domain::VariantId{domain::Uuid::random_v4()}, domain::MediaExtent::Preview}
    };
    auto ctx = save_before_first_frame(app::PlaybackSource{a_, true}, full);
    apply(app::SourceResolved{ctx, full});
    if (GENERATE(false, true))
    {
        apply(app::BufferingStarted{ctx});
        apply(app::SeekCommand{9000, item_}); /* Abandon this target, not the saved 8 s position. */
        ctx = player_.event_context();
    }
    if (GENERATE(false, true))
    {
        apply(app::PlaybackPaused{
            ctx, std::nullopt, {app::ReleasedOutput{}, app::DeviceInterruption{1, app::ResumeEpoch{0}}}
        });
    }
    else
    {
        apply(app::PlaybackFailed{ctx,
                                  {.error_ = {.code_        = domain::ErrorCode::StreamOpenFailed,
                                              .messageKey_  = "test.open_failed",
                                              .source_      = a_,
                                              .safeDetails_ = {}}}});
    }
    REQUIRE_FALSE(player_.snapshot().activeBinding_);
    REQUIRE(apply(app::PlayCommand{}).positionMs_ == 8000);
    ctx = player_.event_context();
    SECTION("neither a resolution nor a combined start may substitute another edition")
    {
        REQUIRE_FALSE(player_.handle(app::SourceResolved{ctx, preview}));
        apply(app::BufferingStarted{ctx});
        REQUIRE_FALSE(player_.handle(app::PlaybackStarted{ctx, time_.now(), 8000, preview}));
        REQUIRE_FALSE(player_.handle(app::PlaybackStarted{ctx, time_.now(), 8000}));
        apply(app::SourceResolved{ctx, full});
        CHECK(apply(app::PlaybackStarted{ctx, time_.now(), 8000, full}).activeBinding_ == full);
    }
    SECTION("a frameless end must prove the saved edition too")
    {
        apply(app::PauseCommand{});
        const bool matches = GENERATE(false, true);
        const auto end     = apply(app::PlaybackEnded{
            ctx, app::DrainedSeekEnd{a_, 8000, 8000, std::nullopt, matches ? full.edition_ : domain::MediaEdition{}}
        });
        CHECK(end.atConfirmedEnd_ == matches);
        CHECK(end.durationMeasured_ == matches);
        CHECK(end.activeBinding_.has_value() == matches);
    }
    SECTION("stop discards both position and edition")
    {
        apply(app::StopCommand{});
        REQUIRE(apply(app::PlayCommand{}).positionMs_ == 0);
        ctx = player_.event_context();
        apply(app::BufferingStarted{ctx});
        CHECK(apply(app::PlaybackStarted{ctx, time_.now(), 0, preview}).activeBinding_ == preview);
    }
}

TEST_CASE_METHOD(NavigationFixture, "a durable position belongs to the same freshly authorized timeline after restart",
                 "[application][navigation][checkpoint]")
{
    const domain::VariantId      variant{domain::Uuid::random_v4()};
    const domain::MediaVersionId version{domain::Uuid::random_v4()};
    app::PlaybackSource          media{
        a_, true, {variant, domain::MediaExtent::FullTrack, version}
    };
    const app::PlaybackItem current{item_, track_, 180000};
    SECTION("no stable version cannot export a nonzero position")
    {
        media.edition_.version_.reset();
        save_before_first_frame(std::nullopt, media);
        CHECK_FALSE(player_.saved_position());
        return;
    }
    SECTION("a whole recording")
    {
    }
    SECTION("a versioned clip")
    {
        media.edition_.extent_       = domain::MediaExtent::Preview;
        media.edition_.previewEndMs_ = 30000;
    }
    auto ctx = save_before_first_frame(std::nullopt, media);
    apply(app::SourceResolved{ctx, media});
    apply(app::BufferingStarted{ctx});
    REQUIRE(apply(app::SeekCommand{9000, item_}).positionMs_ == 9000);
    const auto saved = player_.saved_position();
    REQUIRE(saved);
    const auto restore = [&](const app::PlaybackItem& itemToRestore, const app::PlaybackSource& authorized) {
        app::PlayerService fresh{[this] { return time_.now(); }};
        if (fresh.handle(app::RestoreItemCommand{itemToRestore, saved}))
        {
            REQUIRE(fresh.handle(app::PlayCommand{}));
            const auto ctx = fresh.event_context();
            REQUIRE(fresh.handle(app::SourceResolved{ctx, authorized}));
            return fresh.restore_seek_target(ctx);
        }
        return std::optional<app::RestoreSeekTarget>{};
    };
    const auto target = restore(current, media);
    REQUIRE(target);
    CHECK(target->positionMs_ == 8000); /* Never persist the still-unconfirmed seek. */
    auto changed = media;
    changed.id_  = b_;
    CHECK_FALSE(restore(current, changed));
    changed                   = media;
    changed.edition_.version_ = domain::MediaVersionId{domain::Uuid::random_v4()};
    CHECK_FALSE(restore(current, changed));
    changed                   = media;
    changed.edition_.variant_ = domain::VariantId{domain::Uuid::random_v4()};
    CHECK_FALSE(restore(current, changed));
    changed                  = media;
    changed.edition_.extent_ = media.edition_.extent_ == domain::MediaExtent::FullTrack
                                   ? domain::MediaExtent::Preview
                                   : domain::MediaExtent::FullTrack;
    changed.edition_.previewEndMs_ =
        changed.edition_.extent_ == domain::MediaExtent::Preview ? std::optional{30000U} : std::nullopt;
    CHECK_FALSE(restore(current, changed));
    changed           = media;
    changed.seekable_ = false;
    CHECK_FALSE(restore(current, changed));
    auto other       = current;
    other.queueItem_ = domain::QueueItemId{domain::Uuid::random_v4()};
    CHECK_FALSE(restore(other, media));
    apply(app::StopCommand{});
    CHECK_FALSE(player_.saved_position());
}

TEST_CASE_METHOD(NavigationFixture, "an automatic seek refusal revokes the actual saved source before first output",
                 "[application][navigation][checkpoint]")
{
    app::PlaybackSource full{
        a_, true, {domain::VariantId{domain::Uuid::random_v4()}, domain::MediaExtent::FullTrack}
    };
    auto ctx = save_before_first_frame(std::nullopt, full);
    apply(app::SourceResolved{ctx, full});
    apply(app::BufferingStarted{ctx});
    apply(app::SeekCommand{9000, item_});
    ctx               = player_.event_context();
    full.seekable_    = false;
    const auto failed = GENERATE(false, true) ? apply(app::SourceResolved{ctx, full})
                                              : apply(app::PlaybackStarted{ctx, time_.now(), 0, full});
    REQUIRE(failed.error_);
    CHECK(failed.error_->code_ == domain::ErrorCode::Unsupported);
    CHECK(failed.error_->source_ == a_);
    CHECK_FALSE(failed.activeBinding_);
    REQUIRE(apply(app::PlayCommand{}).positionMs_ == 8000);
    ctx = player_.event_context();
    CHECK_FALSE(apply(app::BufferingStarted{ctx}).canSeek_);
    REQUIRE_FALSE(player_.handle(app::SeekCommand{9000, item_}));
    full.seekable_ = true;
    CHECK(apply(app::SourceResolved{ctx, full}).canSeek_);
}

TEST_CASE_METHOD(NavigationFixture, "drag and step are bounded by the physical first frame's edition",
                 "[application][navigation][checkpoint]")
{
    const app::PlaybackSource full{
        a_, true, {domain::VariantId{domain::Uuid::random_v4()}, domain::MediaExtent::FullTrack}
    };
    const app::PlaybackSource clip{
        a_, true, {domain::VariantId{domain::Uuid::random_v4()}, domain::MediaExtent::Preview, std::nullopt, 30000}
    };
    const bool playFull = GENERATE(false, true);
    apply(app::LoadCommand{
        {item_, track_, 180000, playFull ? clip : full},
        true
    });
    const auto ctx = player_.event_context();
    apply(app::OutputControlReady{ctx});
    auto pause = apply(app::PauseCommand{});
    apply(app::PlaybackPaused{ctx, pause.pendingPauseRequest_, {app::RetainedOutput{}}});
    if (GENERATE(false, true))
        apply(app::BufferingStarted{ctx});
    REQUIRE(apply(playFull ? app::PlaybackStarted{ctx, time_.now(), 0, full} : at_preview_frame(ctx, clip)).canSeek_);
    const auto seek = GENERATE(false, true) ? apply(app::SeekByCommand{60000}) : apply(app::SeekCommand{60000, item_});
    CHECK(seek.positionMs_ == (playFull ? 60000U : 30000U));
    CHECK(seek.durationMs_ == (playFull ? 180000U : 30000U));
}

TEST_CASE_METHOD(NavigationFixture, "cross-source continuation can use a verified pre-start checkpoint but not a hint",
                 "[application][navigation][checkpoint]")
{
    const app::PlaybackSource full{
        a_, true, {domain::VariantId{domain::Uuid::random_v4()}, domain::MediaExtent::FullTrack}
    };
    const app::PlaybackSource clip{
        a_, true, {domain::VariantId{domain::Uuid::random_v4()}, domain::MediaExtent::Preview, std::nullopt, 30000}
    };
    std::optional<app::PlaybackSource> origin = full;
    auto                               target = full;
    target.id_                                = b_;
    bool aligned = true, allowed = false;
    SECTION("confirmed whole recording and freshly verified aligned candidate")
    {
        allowed = true;
    }
    SECTION("the saved position belongs to a preview")
    {
        origin = clip;
    }
    SECTION("the saved position came only from a catalogue hint")
    {
        origin.reset();
    }
    SECTION("the candidate is only a preview")
    {
        target.edition_ = clip.edition_;
    }
    SECTION("the candidate did not verify alignment")
    {
        aligned = false;
    }
    SECTION("the candidate cannot seek")
    {
        target.seekable_ = false;
    }
    const auto ctx    = save_before_first_frame(app::PlaybackSource{a_, true}, origin);
    const auto failed = apply(app::PlaybackFailed{ctx,
                                                  {.error_ = {.code_        = domain::ErrorCode::StreamOpenFailed,
                                                              .messageKey_  = "test.open_failed",
                                                              .source_      = a_,
                                                              .safeDetails_ = {}}}});
    REQUIRE_FALSE(failed.activeBinding_);
    const auto switching = apply(app::SwitchSourceCommand{item_, b_, app::SwitchStartMode::FromCurrentPosition});
    REQUIRE(switching.pendingSourceSwitch_);
    REQUIRE(switching.pendingSourceSwitch_->targetPositionMs_ == 8000);
    const auto next        = player_.event_context();
    auto       proof       = prepared(next, b_, 8000);
    proof.source_          = target;
    proof.timelineAligned_ = aligned;
    const auto ready       = apply(proof);
    REQUIRE_FALSE(ready.activeBinding_);
    if (allowed)
    {
        const auto playing = apply(app::PlaybackStarted{next, time_.now(), 8000, target, permit(ready)});
        CHECK(playing.activeBinding_ == target);
        CHECK(playing.positionMs_ == 8000);
    }
    else
    {
        CHECK(ready.state_ == app::PlaybackState::Failed);
        CHECK_FALSE(ready.pendingSourceSwitch_);
        CHECK(ready.positionMs_ == 8000);
    }
}

TEST_CASE_METHOD(NavigationFixture, "a preview overrun is terminal only when consumption is confirmed",
                 "[application][navigation][boundary]")
{
    const app::PlaybackSource clip{
        a_, true, {domain::VariantId{domain::Uuid::random_v4()}, domain::MediaExtent::Preview, std::nullopt, 30000}
    };
    apply(app::LoadCommand{
        {item_, track_, 180000, app::PlaybackSource{a_, true}},
        true
    });
    const auto ctx    = player_.event_context();
    const bool staged = GENERATE(false, true);
    if (!staged)
        apply(app::BufferingStarted{ctx});
    const auto              anchor = GENERATE(0U, 5000U);
    constexpr std::uint32_t kRate  = 48000;
    const auto              start  = at_preview_frame(ctx, clip, audio::complete_pcm_frames(anchor, kRate), kRate);
    apply(start);
    const auto exactClock = [&](std::uint32_t mediaMs) {
        auto clock            = clock_at(ctx, time_.now(), anchor, mediaMs - anchor);
        clock.sampleRate_     = kRate;
        clock.renderedFrames_ = audio::complete_pcm_frames(mediaMs - anchor, kRate);
        return clock;
    };
    time_.advance_by(45s);
    auto estimate                 = exactClock(45000);
    estimate.confirmedPositionMs_ = 29000;
    estimate.precise_             = false;
    estimate.exactFrameCount_     = false;
    const auto projected          = apply(app::PlaybackClockUpdated{ctx, estimate});
    CHECK_FALSE(projected.error_);
    CHECK(projected.positionMs_ <= 30000);
    CHECK_FALSE(ctx.cancellation_.is_cancelled());
    time_.advance_by(1ms);
    const auto atEnd = apply(app::PlaybackClockUpdated{ctx, exactClock(30000)});
    CHECK_FALSE(atEnd.error_);
    CHECK_FALSE(atEnd.atConfirmedEnd_);
    time_.advance_by(1ms);
    auto over = exactClock(45000);
    SECTION("confirmed milliseconds")
    {
    }
    SECTION("one exact frame past the end even though milliseconds round down")
    {
        over = exactClock(30000);
        ++over.renderedFrames_;
    }
    const app::PlaybackClockUpdated tick{ctx, over};
    const app::PlaybackEnded        final{
        ctx, app::DrainedOutput{over, std::nullopt, start.reference()}
    };
    const auto failed = GENERATE(false, true) ? apply(tick) : apply(final);
    REQUIRE(failed.state_ == app::PlaybackState::Failed);
    REQUIRE(failed.error_);
    CHECK(failed.error_->source_ == a_);
    CHECK(failed.error_->code_ == domain::ErrorCode::DecodeFailed);
    CHECK(failed.error_->messageKey_ == "player.preview_limit_exceeded");
    CHECK(failed.activeBinding_ == clip);
    CHECK(failed.positionMs_ == 30000);
    CHECK_FALSE(failed.atConfirmedEnd_);
    CHECK_FALSE(failed.pipelineRetained_);
    CHECK(ctx.cancellation_.is_cancelled());
    CHECK(apply(app::BufferingStarted{ctx}).revision_ == failed.revision_);
}

TEST_CASE_METHOD(NavigationFixture, "preview clock uses the pump's exact submillisecond frame window",
                 "[application][audio][boundary]")
{
    const app::PlaybackSource clip{
        a_, true, {.extent_ = domain::MediaExtent::Preview, .previewEndMs_ = 1}
    };
    const audio::PcmFormat       format{44100, audio::ChannelLayout::Mono, audio::SampleType::Signed16};
    audio::PcmRingBuffer         ring{format, 6};
    audio::test::MockAudioOutput device{6, {}};
    REQUIRE(device.open({}, format) == format);
    const audio::OutputPump pump{ring, device, clip.edition_, 41};
    REQUIRE(pump.preview_window());
    REQUIRE(pump.preview_window()->frame_count() == 3);
    apply(app::LoadCommand{
        {item_, track_, 180000, clip},
        true
    });
    const auto ctx = player_.event_context();
    apply(app::BufferingStarted{ctx});
    app::PlaybackStarted start{ctx, time_.now(), 0, clip};
    REQUIRE_FALSE(player_.handle(start)); /* Bounded output cannot fall back to rounded milliseconds. */
    start.previewWindow_       = pump.preview_window();
    auto wrongWindow           = start;
    wrongWindow.previewWindow_ = audio::PreviewFrameWindow::from_output(2, format.sampleRate_, 41);
    REQUIRE_FALSE(player_.handle(wrongWindow));
    REQUIRE(apply(start).state_ == app::PlaybackState::Playing);
    wrongWindow.previewWindow_ = audio::PreviewFrameWindow::from_output(1, format.sampleRate_, 40);
    REQUIRE_FALSE(player_.handle(wrongWindow)); /* Same millisecond, different physical start. */
    audio::AudioClock clock{ctx.session_, ctx.generation_, format.sampleRate_, start.startPositionMs_, time_.now()};
    REQUIRE(clock.set_running(true, time_.now()));
    auto sample = [&](std::uint64_t frames, bool exact) {
        time_.advance_by(1ms);
        REQUIRE(clock.observe({
            ctx.session_,
            ctx.generation_,
            6,
            {.renderedFrames_ = frames, .queuedFrames_ = 6 - frames, .precise_ = exact},
            time_.now()
        }));
        return clock.snapshot();
    };
    CHECK(apply(app::PlaybackClockUpdated{ctx, sample(5, false)}).state_ == app::PlaybackState::Playing);
    CHECK(apply(app::PlaybackClockUpdated{ctx, sample(3, true)}).state_ == app::PlaybackState::Playing);
    auto over = sample(4, true);
    if (GENERATE(false, true))
    {
        over = sample(5, false); /* Only this later estimate reaches PlayerService; do not lose the exact 4. */
        REQUIRE_FALSE(over.exactFrameCount_);
    }
    REQUIRE(over.confirmedPositionMs_ == 0);
    auto wrongRate        = over;
    wrongRate.sampleRate_ = 48000;
    CHECK(apply(app::PlaybackClockUpdated{ctx, wrongRate}).state_ == app::PlaybackState::Playing);
    REQUIRE_FALSE(player_.handle(app::PlaybackEnded{ctx, app::DrainedOutput{wrongRate}}));
    SECTION("periodic device observation")
    {
        apply(app::PlaybackClockUpdated{ctx, over});
    }
    SECTION("final drain")
    {
        apply(app::PlaybackEnded{
            ctx, app::DrainedOutput{over, std::nullopt, start.reference()}
        });
    }
    SECTION("release checkpoint")
    {
        apply(app::PlaybackPaused{
            ctx,
            std::nullopt,
            {app::ReleasedOutput{app::OutputCheckpoint{start, over}},
                       app::DeviceInterruption{1, app::ResumeEpoch{0}}}
        });
    }
    REQUIRE(player_.snapshot().state_ == app::PlaybackState::Failed);
    REQUIRE(player_.snapshot().error_);
    CHECK(player_.snapshot().error_->messageKey_ == "player.preview_limit_exceeded");
    CHECK(ctx.cancellation_.is_cancelled());
}

TEST_CASE_METHOD(NavigationFixture, "unclassified variant hints load but cannot resolve or start output",
                 "[application][navigation][boundary]")
{
    const app::PlaybackSource hint{
        a_, true, {domain::VariantId{domain::Uuid::random_v4()}, domain::MediaExtent::Unknown}
    };
    const auto source = GENERATE(false, true) ? std::optional{hint} : std::nullopt;
    apply(app::LoadCommand{
        {item_, track_, 180000, source},
        true
    });
    const auto ctx = player_.event_context();
    REQUIRE_FALSE(player_.handle(app::SourceResolved{ctx, hint}));
    apply(app::BufferingStarted{ctx});
    REQUIRE_FALSE(player_.handle(app::PlaybackStarted{ctx, time_.now(), 0, hint}));
    REQUIRE_FALSE(player_.snapshot().activeBinding_);
    auto confirmed             = hint;
    confirmed.edition_.extent_ = GENERATE(domain::MediaExtent::FullTrack, domain::MediaExtent::Preview);
    apply(app::SourceResolved{ctx, confirmed});
    CHECK(apply(app::PlaybackStarted{ctx, time_.now(), 0, confirmed}).activeBinding_ == confirmed);
}

TEST_CASE_METHOD(NavigationFixture, "switch permits require a classified variant even from the beginning",
                 "[application][navigation][boundary]")
{
    const app::PlaybackSource origin{
        a_, true, {domain::VariantId{domain::Uuid::random_v4()}, domain::MediaExtent::FullTrack}
    };
    apply(app::LoadCommand{
        {item_, track_, 180000, origin},
        true
    });
    const auto ctx = player_.event_context();
    apply(app::BufferingStarted{ctx});
    apply(app::PlaybackStarted{ctx, time_.now(), 0, origin});
    progress(ctx, 5000);
    const auto mode      = GENERATE(app::SwitchStartMode::FromStart, app::SwitchStartMode::FromCurrentPosition);
    const auto switching = apply(app::SwitchSourceCommand{item_, b_, mode});
    auto       proof     = prepared(player_.event_context(), b_, switching.pendingSourceSwitch_->targetPositionMs_);
    proof.source_.edition_.variant_ = domain::VariantId{domain::Uuid::random_v4()};
    proof.source_.edition_.extent_ =
        GENERATE(domain::MediaExtent::Unknown, domain::MediaExtent::Preview, domain::MediaExtent::FullTrack);
    const auto result = apply(proof);
    if (proof.source_.edition_.extent_ == domain::MediaExtent::Unknown ||
        (mode == app::SwitchStartMode::FromCurrentPosition &&
         proof.source_.edition_.extent_ == domain::MediaExtent::Preview))
    {
        CHECK(result.state_ == app::PlaybackState::Failed);
        CHECK_FALSE(result.pendingSourceSwitch_);
        CHECK(result.activeBinding_ == origin);
    }
    else
    {
        REQUIRE(result.pendingSourceSwitch_);
        CHECK(result.pendingSourceSwitch_->verified_.has_value());
    }
}

TEST_CASE_METHOD(NavigationFixture, "legacy continuation needs explicit full-asset evidence",
                 "[application][navigation][boundary]")
{
    progress(open(), 5000);
    const auto request  = apply(app::SwitchSourceCommand{item_, b_, app::SwitchStartMode::FromCurrentPosition});
    auto       proof    = prepared(player_.event_context(), b_, request.pendingSourceSwitch_->targetPositionMs_);
    const bool verified = GENERATE(false, true);
    proof.legacyWholeAssetsVerified_ = verified;
    const auto ready                 = apply(proof);
    if (verified)
    {
        REQUIRE(ready.pendingSourceSwitch_);
        CHECK(ready.pendingSourceSwitch_->verified_);
    }
    else
    {
        CHECK(ready.state_ == app::PlaybackState::Failed);
        CHECK_FALSE(ready.pendingSourceSwitch_);
        CHECK(ready.source_ == a_);
    }
}

TEST_CASE_METHOD(NavigationFixture, "legacy start and frameless EOF do not promote catalogue quality",
                 "[application][navigation][boundary]")
{
    const app::PlaybackSource hint{a_, true, {}, domain::MediaQuality::Lossless};
    apply(app::LoadCommand{
        {item_, track_, 180000, hint},
        true
    });
    const auto ctx = player_.event_context();
    apply(app::BufferingStarted{ctx});
    SECTION("start without media metadata")
    {
        apply(app::PlaybackStarted{ctx, time_.now(), 0});
    }
    SECTION("EOF without media metadata")
    {
        release_before_start(ctx);
        apply(app::SeekCommand{30000, item_});
        apply(app::ResumeCommand{});
        const auto reopen = player_.event_context();
        apply(app::PauseCommand{});
        apply(app::PlaybackEnded{
            reopen, app::DrainedSeekEnd{a_, 30000, 30000}
        });
    }
    SECTION("trusted resolution and matching start still report the actual quality")
    {
        apply(app::SourceResolved{ctx, hint});
        const auto started = apply(app::PlaybackStarted{ctx, time_.now(), 0, hint});
        CHECK(started.activeBinding_ == hint);
        return;
    }
    const auto snapshot = player_.snapshot();
    REQUIRE(snapshot.activeBinding_);
    CHECK(snapshot.activeBinding_->id_ == a_);
    CHECK(snapshot.activeBinding_->quality_ == domain::MediaQuality::Unknown);
    CHECK(snapshot.activeBinding_->edition_.extent_ == domain::MediaExtent::Unknown);
}

TEST_CASE_METHOD(NavigationFixture, "an ordered queue stays idle until play or next selects an available item",
                 "[application][navigation][queue]")
{
    const app::PlaybackItem unavailable{item_, track_, std::nullopt};
    const app::PlaybackItem first{domain::QueueItemId{domain::Uuid::random_v4()}, track_, std::nullopt};
    player_.set_queue({
        {unavailable, true },
        {first,       false}
    });
    CHECK(player_.snapshot().state_ == app::PlaybackState::Idle);
    CHECK_FALSE(player_.snapshot().currentItem_);
    CHECK_FALSE(player_.snapshot().session_);
    CHECK(player_.snapshot().canGoNext_);
    CHECK(player_.snapshot().canPlay_);
    CHECK_FALSE(player_.snapshot().canGoPrevious_);
    CHECK_FALSE(player_.handle(app::PreviousCommand{}));
    SECTION("next selects silently")
    {
        const auto selected{apply(app::NextCommand{})};
        CHECK(selected.currentItem_ == first.queueItem_);
        CHECK(selected.state_ == app::PlaybackState::Stopped);
        CHECK_FALSE(selected.session_);
    }
    SECTION("play starts the first eligible item")
    {
        const auto selected{apply(app::PlayCommand{})};
        CHECK(selected.currentItem_ == first.queueItem_);
        CHECK(selected.state_ == app::PlaybackState::Resolving);
        CHECK(selected.session_);
    }
}

TEST_CASE_METHOD(NavigationFixture, "previous uses the three-second boundary and ignores stale output after selection",
                 "[application][navigation][queue]")
{
    const app::PlaybackItem first{
        item_, track_, 90000, app::PlaybackSource{a_, true}
    };
    const app::PlaybackItem second{
        domain::QueueItemId{domain::Uuid::random_v4()},
        track_, 90000, app::PlaybackSource{b_, true}
    };
    player_.set_queue({
        {first,  false},
        {second, false}
    });
    apply(app::LoadCommand{second, true});
    const auto context{player_.event_context()};
    apply(app::BufferingStarted{context});
    apply(app::PlaybackStarted{
        context, time_.now(), 0, app::PlaybackSource{b_, true}
    });
    SECTION("at or before three seconds go to the first item even while paused")
    {
        const auto position{GENERATE(2999U, 3000U)};
        const bool paused{GENERATE(false, true)};
        CAPTURE(position, paused);
        progress(context, position);
        if (paused)
            apply(app::PauseCommand{});
        CHECK(player_.navigation_target(true) == item_);
        const auto previous{apply(app::PreviousCommand{})};
        CHECK(previous.currentItem_ == item_);
        CHECK(previous.state_ == (paused ? app::PlaybackState::Paused : app::PlaybackState::Resolving));
        CHECK(previous.session_.has_value() == !paused);
        CHECK(previous.session_ != context.session_);
        CHECK(apply(app::PlaybackStopped{context}).revision_ == previous.revision_);
    }
    SECTION("past three seconds keep the same item and seek to zero")
    {
        progress(context, 3001);
        CHECK(player_.navigation_target(true) == second.queueItem_);
        const auto previous{apply(app::PreviousCommand{})};
        CHECK(previous.state_ == app::PlaybackState::Seeking);
        CHECK(previous.currentItem_ == second.queueItem_);
        CHECK(previous.positionMs_ == 0);
    }
}

TEST_CASE_METHOD(NavigationFixture, "RAL-QUEUE-01 previous at zero wraps only in repeat all",
                 "[application][navigation][queue]")
{
    const auto              repeat{GENERATE(domain::RepeatMode::Off, domain::RepeatMode::One, domain::RepeatMode::All)};
    const app::PlaybackItem first{
        item_, track_, 90'000, app::PlaybackSource{a_, true}
    };
    const app::PlaybackItem last{domain::QueueItemId{domain::Uuid::random_v4()}, track_, 90'000};
    player_.set_queue(
        {
            {first, false},
            {last,  false}
    },
        {.repeat_ = repeat});
    open();
    const bool wrap{repeat == domain::RepeatMode::All};
    const auto expected{wrap ? last.queueItem_ : item_};
    REQUIRE(player_.navigation_target(true) == expected);
    const auto previous{apply(app::PreviousCommand{})};
    CHECK(previous.currentItem_ == expected);
    CHECK(previous.positionMs_ == 0);
    CHECK(previous.intent_ == app::PlaybackIntent::Play);
}

TEST_CASE_METHOD(NavigationFixture, "removing the current item skips unavailable rows and never starts a fallback tail",
                 "[application][navigation][queue]")
{
    const app::PlaybackItem first{item_, track_, std::nullopt};
    const app::PlaybackItem unavailable{domain::QueueItemId{domain::Uuid::random_v4()}, track_, std::nullopt};
    const app::PlaybackItem last{domain::QueueItemId{domain::Uuid::random_v4()}, track_, std::nullopt};
    player_.set_queue({
        {first,       false},
        {unavailable, true },
        {last,        false}
    });
    apply(app::LoadCommand{first, true});
    CHECK(player_.current_after_remove(item_, item_) == last.queueItem_);
    const auto advanced{apply(app::RemoveQueueItemCommand{item_})};
    CHECK(advanced.currentItem_ == last.queueItem_);
    CHECK(advanced.state_ == app::PlaybackState::Resolving);
    CHECK_FALSE(advanced.canGoNext_);
    const auto ended{apply(app::RemoveQueueItemCommand{last.queueItem_})};
    CHECK(ended.currentItem_ == unavailable.queueItem_);
    CHECK(ended.state_ == app::PlaybackState::Stopped);
    CHECK_FALSE(ended.session_);
    const auto empty{apply(app::RemoveQueueItemCommand{unavailable.queueItem_})};
    CHECK(empty.state_ == app::PlaybackState::Idle);
    CHECK_FALSE(empty.currentItem_);
    CHECK_FALSE(empty.activeBinding_);
    CHECK_FALSE(empty.session_);
}

TEST_CASE_METHOD(NavigationFixture, "EOF plans a successor without selecting or opening it before authorization",
                 "[application][navigation][queue]")
{
    const app::PlaybackItem first{item_, track_, 90'000};
    const app::PlaybackItem last{domain::QueueItemId{domain::Uuid::random_v4()}, track_, std::nullopt};
    player_.set_queue({
        {first, false},
        {last,  false}
    });
    const auto outgoing{open(first.durationMs_)};
    REQUIRE(player_.snapshot().durationMs_ == 90'000);
    /* en: RAL-PLAY-03 crosses the catalog hint without draining. Only the output owner can end A.
       zh_CN: RAL-PLAY-03 在长曲分支越过目录提示时尚未排空，只有输出所有者能确认 A 曲结束。 */
    const auto endMs{GENERATE(89'000U, 90'000U, 91'000U)};
    CAPTURE(endMs);
    time_.advance_by(std::chrono::milliseconds{endMs - 1});
    const auto before{apply(app::PlaybackClockUpdated{outgoing, clock_at(outgoing, time_.now(), 0, endMs - 1)})};
    REQUIRE(before.state_ == app::PlaybackState::Playing);
    REQUIRE(before.positionMs_ == endMs - 1);
    CHECK_FALSE(before.atConfirmedEnd_);
    time_.advance_by(1ms);
    const auto drained{
        app::DrainedOutput{clock_at(outgoing, time_.now(), 0, endMs), endMs}
    };
    const auto pause{GENERATE(false, true)};
    if (pause)
        apply(app::PauseCommand{});
    const auto ended{apply(app::PlaybackEnded{outgoing, drained})};
    CHECK(ended.currentItem_ == item_);
    CHECK_FALSE(ended.session_);
    CHECK(ended.durationMeasured_);
    CHECK(ended.durationMs_ == endMs);
    if (pause)
    {
        CHECK(ended.state_ == app::PlaybackState::Paused);
        CHECK(ended.atConfirmedEnd_);
        CHECK(ended.positionMs_ == endMs);
        const auto resumed{apply(app::ResumeCommand{})};
        CHECK(resumed.state_ == app::PlaybackState::Ended);
        CHECK_FALSE(resumed.session_);
    }
    else
        CHECK(ended.state_ == app::PlaybackState::Ended);
    REQUIRE(player_.navigation_target() == last.queueItem_);
    const auto started{player_.select_queued_item(last.queueItem_)};
    REQUIRE(started);
    CHECK(started->currentItem_ == last.queueItem_);
    CHECK(started->state_ == app::PlaybackState::Resolving);
    CHECK(apply(app::PlaybackEnded{outgoing, drained}).revision_ == started->revision_);
    const auto current{player_.event_context()};
    apply(app::BufferingStarted{current});
    const auto playing{apply(app::PlaybackStarted{current, time_.now(), 0})};
    REQUIRE(playing.state_ == app::PlaybackState::Playing);
    const auto late{apply(app::PlaybackEnded{outgoing, drained})};
    CHECK(late.revision_ == playing.revision_);
    CHECK(late.currentItem_ == last.queueItem_);
    CHECK(late.session_ == current.session_);
    CHECK(late.state_ == app::PlaybackState::Playing);
}

} /* namespace */

TEST_CASE_METHOD(NavigationFixture, "PLAYER-03 manual and natural navigation use the committed playback order",
                 "[application][navigation][queue][q2]")
{
    const auto              repeat{GENERATE(domain::RepeatMode::Off, domain::RepeatMode::All, domain::RepeatMode::One)};
    const bool              shuffle{GENERATE(false, true)};
    const app::PlaybackItem a{item_, track_, std::nullopt};
    const app::PlaybackItem b{domain::QueueItemId{domain::Uuid::random_v4()}, track_, std::nullopt};
    const app::PlaybackItem skip{domain::QueueItemId{domain::Uuid::random_v4()}, track_, std::nullopt};
    player_.set_queue(
        {
            {a,    false, 2},
            {skip, true,  1},
            {b,    false, 0}
    },
        {.repeat_ = repeat, .shuffle_ = shuffle, .volume_ = 0.25F, .muted_ = true});
    const auto first{shuffle ? b.queueItem_ : a.queueItem_};
    const auto last{shuffle ? a.queueItem_ : b.queueItem_};
    CHECK_FALSE(player_.natural_target());
    REQUIRE(apply(app::NextCommand{}).currentItem_ == first);
    CHECK(player_.snapshot().volume_ == 0.25F);
    CHECK(player_.snapshot().muted_);
    CHECK(player_.navigation_target(true) == (repeat == domain::RepeatMode::All ? last : first));
    CHECK(player_.natural_target() == (repeat == domain::RepeatMode::One ? first : last));
    REQUIRE(apply(app::NextCommand{}).currentItem_ == last);
    CHECK(player_.navigation_target(true) == first);
    CHECK(player_.snapshot().canGoNext_ == (repeat == domain::RepeatMode::All));
    CHECK(player_.natural_target() == (repeat == domain::RepeatMode::One   ? std::optional{last}
                                       : repeat == domain::RepeatMode::All ? std::optional{first}
                                                                           : std::nullopt));
}

TEST_CASE("AUDIO-11 zero volume and mute are independent and unmute restores only on transition",
          "[application][queue][q2]")
{
    domain::PlaybackOptions options{};
    const auto              apply = [&](domain::PlaybackOptionsPatch patch) {
        auto changed = domain::apply_playback_options(options, patch);
        REQUIRE(changed);
        options = *changed;
    };
    apply({.volume_ = 0.0F});
    apply({.muted_ = false});
    CHECK(options.volume_ == 0.0F);
    CHECK_FALSE(options.muted_);
    apply({.muted_ = true});
    CHECK(options.volume_ == 0.0F);
    CHECK(options.muted_);
    apply({.muted_ = false});
    CHECK(options.volume_ == 0.5F);
    apply({.muted_ = true});
    apply({.volume_ = 0.75F});
    CHECK_FALSE(options.muted_);
    apply({.volume_ = 0.0F});
    CHECK(options.lastNonzeroVolume_ == 0.75F);
    for (const float invalid :
         {-0.1F, 1.1F, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()})
    {
        const auto rejected = domain::apply_playback_options(options, {.volume_ = invalid});
        REQUIRE_FALSE(rejected);
        CHECK(rejected.error().code_ == domain::ErrorCode::InvalidArgument);
    }
}

TEST_CASE_METHOD(NavigationFixture, "RAL-RACE-01 first frame respects queue selection",
                 "[application][navigation][queue]")
{
    const bool late{GENERATE(false, true)};
    CAPTURE(late);
    const app::PlaybackItem first{
        item_, track_, 90000, app::PlaybackSource{a_, true}
    };
    const app::PlaybackItem second{
        domain::QueueItemId{domain::Uuid::random_v4()},
        domain::TrackId{domain::Uuid::random_v4()},
        90000,
        app::PlaybackSource{b_, true}
    };
    player_.set_queue({
        {first,  false},
        {second, false}
    });
    apply(app::LoadCommand{first, true});
    const auto old{player_.event_context()};
    apply(app::BufferingStarted{old});
    const app::PlaybackStarted frame{
        old, time_.now(), 0, app::PlaybackSource{a_, true}
    };
    if (!late)
        REQUIRE(apply(frame).state_ == app::PlaybackState::Playing);
    const auto selected{apply(app::NextCommand{})};
    REQUIRE(selected.currentItem_ == second.queueItem_);
    REQUIRE(selected.generation_ > old.generation_);
    REQUIRE(old.cancellation_.is_cancelled());
    if (late)
        CHECK(apply(frame).revision_ == selected.revision_);
    const auto current{player_.event_context()};
    apply(app::BufferingStarted{current});
    const auto playing{
        apply(app::PlaybackStarted{current, time_.now(), 0, app::PlaybackSource{b_, true}}
        )
    };
    CHECK(playing.currentItem_ == second.queueItem_);
    CHECK(playing.state_ == app::PlaybackState::Playing);
}

TEST_CASE_METHOD(NavigationFixture, "RAL-RACE-03 the latest accepted seek owns the landing",
                 "[application][navigation]")
{
    open(180000);
    const auto order{GENERATE(0, 1, 2)};
    CAPTURE(order);
    const app::PlaybackSource source{a_, true};
    REQUIRE(apply(app::SeekCommand{10000, item_}).state_ == app::PlaybackState::Seeking);
    const auto old{player_.event_context()};
    apply(app::BufferingStarted{old});
    const app::PlaybackStarted landing{old, time_.now(), 10000, source, app::SeekLanding{10000}};
    if (order == 0)
        REQUIRE(apply(landing).state_ == app::PlaybackState::Playing);
    const auto next{apply(app::SeekCommand{60000, item_})};
    REQUIRE(next.state_ == app::PlaybackState::Seeking);
    REQUIRE(next.positionMs_ == 60000);
    REQUIRE(next.generation_ > old.generation_);
    if (order == 1)
        CHECK(apply(landing).revision_ == next.revision_);
    apply(app::BufferingStarted{player_.event_context()});
    const auto landed{
        apply(app::PlaybackStarted{player_.event_context(), time_.now(), 60000, source, app::SeekLanding{60000}})};
    REQUIRE(landed.state_ == app::PlaybackState::Playing);
    if (order == 2)
        CHECK(apply(landing).revision_ == landed.revision_);
    CHECK(player_.snapshot().positionMs_ == 60000);
}

TEST_CASE_METHOD(NavigationFixture, "RAL-RACE-04 manual next and drained EOF respect delivery order",
                 "[application][navigation][queue]")
{
    const bool manualFirst{GENERATE(false, true)};
    CAPTURE(manualFirst);
    const app::PlaybackItem a{item_, track_, 90000};
    const app::PlaybackItem b{domain::QueueItemId{domain::Uuid::random_v4()}, track_, 90000};
    const app::PlaybackItem c{domain::QueueItemId{domain::Uuid::random_v4()}, track_, 90000};
    player_.set_queue({
        {a, false},
        {b, false},
        {c, false}
    });
    const auto old{open()};
    time_.advance_by(90s);
    const app::PlaybackEnded eof{
        old, app::DrainedOutput{clock_at(old, time_.now(), 0, 90000), 90000}
    };
    if (manualFirst)
        REQUIRE(apply(app::NextCommand{}).currentItem_ == b.queueItem_);
    else
    {
        REQUIRE(apply(eof).state_ == app::PlaybackState::Ended);
        const auto target{player_.natural_target()};
        REQUIRE(target == b.queueItem_);
        REQUIRE(player_.select_queued_item(*target));
    }
    const auto selected{player_.snapshot()};
    REQUIRE(selected.currentItem_ == b.queueItem_);
    CHECK(apply(eof).revision_ == selected.revision_);
    if (!manualFirst)
        REQUIRE(apply(app::NextCommand{}).currentItem_ == c.queueItem_);
    const auto finalState{player_.snapshot()};
    CHECK(finalState.currentItem_ == (manualFirst ? b.queueItem_ : c.queueItem_));
    CHECK(apply(eof).revision_ == finalState.revision_);
}
