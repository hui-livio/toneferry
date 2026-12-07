#include <catch2/catch_test_macros.hpp>

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.Test.MockAudioOutput;
import ToneFerry.Test.VirtualClock;

namespace
{
using namespace std::chrono_literals;
using namespace tone_ferry::core;
using namespace tone_ferry::core::audio;
constexpr domain::PlaybackSessionId kSession{domain::Uuid{domain::Uuid::Bytes{}}};
constexpr domain::SteadyTimePoint   kOrigin{};

TEST_CASE("audio clock follows consumed frames rather than writes or elapsed time", "[audio][clock]")
{
    constexpr PcmFormat kFormat{
        .sampleRate_ = 44100, .layout_ = ChannelLayout::Mono, .sampleType_ = SampleType::Signed16};
    audio::test::MockAudioOutput output{
        200, {100, 0}
    };
    REQUIRE(output.open({}, kFormat) == kFormat);
    REQUIRE(output.start());
    tone_ferry::test::VirtualClock time;
    AudioClock                     clock{kSession, 1, kFormat.sampleRate_, 1200, time.now()};
    CHECK(clock.snapshot().confirmedPositionMs_ == 1200);
    REQUIRE(clock.set_running(true, time.now()));
    std::array<std::byte, 200 * kFormat.bytes_per_frame()> bytes{};
    const auto                                             first = output.submit_pcm({bytes, 200});
    const auto second = output.submit_pcm({std::span{bytes}.subspan(100 * kFormat.bytes_per_frame()), 100});
    REQUIRE(first.acceptedFrames_ == 100);
    REQUIRE(second.acceptedFrames_ == 0);
    const auto accepted = first.acceptedFrames_ + second.acceptedFrames_;
    const auto capture  = [&] {
        const auto timing = output.query_timing();
        REQUIRE(timing);
        return AudioClockSample{kSession, 1, accepted, *timing, time.now()};
    };
    time.advance_by(5s);
    REQUIRE(clock.observe(capture()));
    CHECK(clock.snapshot().positionMs_ == 1200);
    REQUIRE(output.advance_frames(45) == 45);
    time.advance_by(1ms);
    REQUIRE(clock.observe(capture()));
    const auto audible = clock.snapshot();
    CHECK(audible.positionMs_ == 1201); /* Already consumed; do not subtract latency a second time. */
    CHECK(audible.confirmedPositionMs_ == audible.positionMs_);
    CHECK(audible.renderedFrames_ == 45);
    CHECK(audible.queuedFrames_ == 55);
    CHECK(audible.latencyMs_ == 1);
    CHECK(audible.precise_);
    CHECK(audible.sampledAt_ == time.now());

    REQUIRE(output.pause());
    REQUIRE(clock.set_running(false, time.now()));
    time.advance_by(1s);
    CHECK_FALSE(clock.observe(capture()));
    CHECK(clock.snapshot() == audible);
    time.advance_by(1ms);
    const auto delayed = capture(); /* Captured while paused, first delivered after resume. */
    time.advance_by(1s);
    REQUIRE(output.start());
    REQUIRE(clock.set_running(true, time.now()));
    CHECK_FALSE(clock.observe(delayed));
    CHECK(clock.snapshot() == audible);
    REQUIRE(output.advance_frames(55) == 55);
    time.advance_by(1ms);
    REQUIRE(clock.observe(capture()));
    CHECK(clock.snapshot().positionMs_ == 1202);
}

TEST_CASE("audio clock estimates audible frames conservatively and never rewinds", "[audio][clock]")
{
    AudioClock clock{kSession, 1, 44100, 0, kOrigin};
    REQUIRE(clock.set_running(true, kOrigin));
    AudioClockSample sample{kSession, 1, 40, {.latencyMs_ = 1}, kOrigin + 1ms};
    REQUIRE(clock.observe(sample)); /* A larger latency than the accepted prefix cannot underflow. */
    CHECK(clock.snapshot().renderedFrames_ == 0);
    sample.acceptedFrames_  = 441;
    sample.sampledAt_      += 1ms;
    REQUIRE(clock.observe(sample));
    CHECK(clock.snapshot().queuedFrames_ == 45); /* 1 ms = 44.1 frames, round queued frames up. */
    CHECK(clock.snapshot().renderedFrames_ == 396);
    CHECK(clock.snapshot().positionMs_ == 8);
    CHECK(clock.snapshot().confirmedPositionMs_ == 0);
    CHECK_FALSE(clock.snapshot().precise_);
    CHECK_FALSE(clock.snapshot().exactFrameCount_);
    CHECK(clock.snapshot().restart_position_ms() == 8);
    sample.timing_.queuedFrames_  = 300;
    sample.sampledAt_            += 1ms;
    REQUIRE(clock.observe(sample));
    CHECK(clock.snapshot().renderedFrames_ == 141);
    CHECK(clock.snapshot().positionMs_ == 8); /* Increased backlog does not rewind the displayed position. */
    CHECK(clock.snapshot().restart_position_ms() == 3);
    sample.timing_     = {.renderedFrames_ = 220, .queuedFrames_ = 221, .precise_ = true};
    sample.sampledAt_ += 1ms;
    REQUIRE(clock.observe(sample));
    CHECK_FALSE(clock.snapshot().precise_);            /* Still holding an earlier estimate. */
    CHECK(clock.snapshot().confirmedPositionMs_ == 4); /* Exact 220 frames at 44100 Hz, independent of the held 8 ms. */
    CHECK(clock.snapshot().exactFrameCount_);
    CHECK(clock.snapshot().restart_position_ms() == 4);
    sample.timing_     = {.renderedFrames_ = 441, .precise_ = true};
    sample.sampledAt_ += 1ms;
    REQUIRE(clock.observe(sample));
    CHECK(clock.snapshot().precise_);
    CHECK(clock.snapshot().positionMs_ == 10);
    CHECK(clock.snapshot().confirmedPositionMs_ == 10);
    /* Latency jitter cannot undo frames already confirmed by an exact counter. */
    sample.acceptedFrames_ += 10;
    sample.timing_          = {.latencyMs_ = 100};
    sample.sampledAt_      += 1ms;
    REQUIRE(clock.observe(sample));
    CHECK(clock.snapshot().renderedFrames_ == 441);
    CHECK(clock.snapshot().queuedFrames_ == 10);
    CHECK(clock.snapshot().confirmedPositionMs_ == 10);
    CHECK(clock.snapshot().restart_position_ms() == 10);
}

TEST_CASE("seek clock rejects old pipeline samples and preserves its anchor while buffering", "[audio][clock]")
{
    AudioClock       clock{kSession, 2, 1000, 500, kOrigin};
    AudioClockSample current{
        kSession, 2, 30, {.renderedFrames_ = 20, .queuedFrames_ = 10, .precise_ = true},
           kOrigin + 2ms
    };
    CHECK_FALSE(clock.observe(current));
    REQUIRE(clock.set_running(true, kOrigin + 1ms));
    const auto initial = clock.snapshot();
    auto       stale   = current;
    SECTION("seek supersedes the old generation")
    {
        stale.generation_ = 1;
    }
    SECTION("another session cannot update this clock")
    {
        stale.session_ = domain::PlaybackSessionId{domain::Uuid::random_v4()};
    }
    SECTION("sample at the initial start timestamp is rejected")
    {
        stale.sampledAt_ = kOrigin + 1ms;
    }
    SECTION("inconsistent backend counters")
    {
        stale.timing_.renderedFrames_ = 21;
    }
    CHECK_FALSE(clock.observe(stale));
    CHECK(clock.snapshot() == initial);
    REQUIRE(clock.observe(current));
    const auto confirmed = clock.snapshot();
    CHECK(confirmed.positionMs_ == 520);
    CHECK(confirmed.generation_ == 2);
    CHECK(confirmed.session_ == kSession);
    CHECK_FALSE(clock.observe(current)); /* Duplicate observation. */
    CHECK_FALSE(clock.set_running(false, kOrigin));
    auto regressed        = current;
    regressed.sampledAt_ += 1ms;
    --regressed.timing_.renderedFrames_;
    ++regressed.timing_.queuedFrames_;
    CHECK_FALSE(clock.observe(regressed));
    --current.acceptedFrames_;
    --current.timing_.queuedFrames_; /* Still internally consistent, but the submitted counter moved backwards. */
    current.sampledAt_ += 1ms;
    CHECK_FALSE(clock.observe(current));
    CHECK(clock.snapshot() == confirmed);
}

TEST_CASE("audio clock dates the zero-frame anchor once at physical start", "[audio][clock]")
{
    AudioClock clock{kSession, 1, 1000, 500, kOrigin};
    auto       anchor = clock.snapshot();
    CHECK(anchor.restart_position_ms() == 500);
    REQUIRE(clock.set_running(false, kOrigin + 1ms));
    CHECK_FALSE(clock.set_running(true, kOrigin));
    CHECK(clock.snapshot() == anchor);
    const auto startedAt = kOrigin + 2ms;
    anchor.sampledAt_    = startedAt;
    REQUIRE(clock.set_running(true, startedAt));
    CHECK(clock.snapshot() == anchor);
    REQUIRE(clock.set_running(false, kOrigin + 3ms));
    REQUIRE(clock.set_running(true, kOrigin + 4ms));
    CHECK_FALSE(clock.observe({kSession, 1, 0, {}, kOrigin + 4ms}));
    CHECK(clock.snapshot() == anchor);
}

TEST_CASE("audio clock bounds media milliseconds without overflowing frame counters", "[audio][clock]")
{
    constexpr auto kMaxMs     = std::numeric_limits<std::uint32_t>::max();
    constexpr auto kMaxFrames = std::numeric_limits<std::uint64_t>::max();
    REQUIRE_THROWS_AS((AudioClock{kSession, 1, 0, 0, kOrigin}), std::invalid_argument);
    AudioClock clock{kSession, 1, kMaxMs, kMaxMs - 1, kOrigin};
    REQUIRE(clock.set_running(true, kOrigin));
    const OutputTiming consumed{.renderedFrames_ = kMaxFrames, .precise_ = true};
    REQUIRE(clock.observe({kSession, 1, kMaxFrames, consumed, kOrigin + 1ms}));
    CHECK(clock.snapshot().positionMs_ == kMaxMs);
    CHECK(clock.snapshot().confirmedPositionMs_ == kMaxMs);
    CHECK(clock.snapshot().restart_position_ms() == kMaxMs);
}
} /* namespace */
