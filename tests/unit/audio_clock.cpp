#include "toneferry/core/audio/audio_clock.hpp"

#include "mock_audio_output.hpp"
#include "virtual_clock.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <limits>
#include <stdexcept>

namespace {
using namespace std::chrono_literals;
using namespace toneferry::core;
using namespace toneferry::core::audio;
constexpr domain::PlaybackSessionId session{domain::Uuid{domain::Uuid::Bytes{}}};
constexpr domain::SteadyTimePoint   origin{};

TEST_CASE("audio clock follows consumed frames rather than writes or elapsed time", "[audio][clock]") {
    constexpr PcmFormat format{.sampleRate = 44100, .layout = ChannelLayout::Mono, .sampleType = SampleType::Signed16};
    audio::test::MockAudioOutput output{
        200, {100, 0}
    };
    REQUIRE(output.open({}, format) == format);
    REQUIRE(output.start());
    toneferry::test::VirtualClock time;
    AudioClock                    clock{session, 1, format.sampleRate, 1200, time.now()};
    CHECK(clock.snapshot().confirmedPositionMs == 1200);
    REQUIRE(clock.setRunning(true, time.now()));
    std::array<std::byte, 200 * format.bytesPerFrame()> bytes{};
    const auto                                          first = output.submitPcm({bytes, 200});
    const auto second = output.submitPcm({std::span{bytes}.subspan(100 * format.bytesPerFrame()), 100});
    REQUIRE(first.acceptedFrames == 100);
    REQUIRE(second.acceptedFrames == 0);
    const auto accepted = first.acceptedFrames + second.acceptedFrames;
    const auto capture  = [&] {
        const auto timing = output.queryTiming();
        REQUIRE(timing);
        return AudioClockSample{session, 1, accepted, *timing, time.now()};
    };
    time.advanceBy(5s);
    REQUIRE(clock.observe(capture()));
    CHECK(clock.snapshot().positionMs == 1200);
    REQUIRE(output.advanceFrames(45) == 45);
    time.advanceBy(1ms);
    REQUIRE(clock.observe(capture()));
    const auto audible = clock.snapshot();
    CHECK(audible.positionMs == 1201); /* Already consumed; do not subtract latency a second time. */
    CHECK(audible.confirmedPositionMs == audible.positionMs);
    CHECK(audible.renderedFrames == 45);
    CHECK(audible.queuedFrames == 55);
    CHECK(audible.latencyMs == 1);
    CHECK(audible.precise);
    CHECK(audible.sampledAt == time.now());

    REQUIRE(output.pause());
    REQUIRE(clock.setRunning(false, time.now()));
    time.advanceBy(1s);
    CHECK_FALSE(clock.observe(capture()));
    CHECK(clock.snapshot() == audible);
    time.advanceBy(1ms);
    const auto delayed = capture(); /* Captured while paused, first delivered after resume. */
    time.advanceBy(1s);
    REQUIRE(output.start());
    REQUIRE(clock.setRunning(true, time.now()));
    CHECK_FALSE(clock.observe(delayed));
    CHECK(clock.snapshot() == audible);
    REQUIRE(output.advanceFrames(55) == 55);
    time.advanceBy(1ms);
    REQUIRE(clock.observe(capture()));
    CHECK(clock.snapshot().positionMs == 1202);
}

TEST_CASE("audio clock estimates audible frames conservatively and never rewinds", "[audio][clock]") {
    AudioClock clock{session, 1, 44100, 0, origin};
    REQUIRE(clock.setRunning(true, origin));
    AudioClockSample sample{session, 1, 40, {.latencyMs = 1}, origin + 1ms};
    REQUIRE(clock.observe(sample)); /* A larger latency than the accepted prefix cannot underflow. */
    CHECK(clock.snapshot().renderedFrames == 0);
    sample.acceptedFrames  = 441;
    sample.sampledAt      += 1ms;
    REQUIRE(clock.observe(sample));
    CHECK(clock.snapshot().queuedFrames == 45); /* 1 ms = 44.1 frames, round queued frames up. */
    CHECK(clock.snapshot().renderedFrames == 396);
    CHECK(clock.snapshot().positionMs == 8);
    CHECK(clock.snapshot().confirmedPositionMs == 0);
    CHECK_FALSE(clock.snapshot().precise);
    CHECK_FALSE(clock.snapshot().exactFrameCount);
    CHECK(clock.snapshot().restartPositionMs() == 8);
    sample.timing.queuedFrames  = 300;
    sample.sampledAt           += 1ms;
    REQUIRE(clock.observe(sample));
    CHECK(clock.snapshot().renderedFrames == 141);
    CHECK(clock.snapshot().positionMs == 8); /* Increased backlog does not rewind the displayed position. */
    CHECK(clock.snapshot().restartPositionMs() == 3);
    sample.timing     = {.renderedFrames = 220, .queuedFrames = 221, .precise = true};
    sample.sampledAt += 1ms;
    REQUIRE(clock.observe(sample));
    CHECK_FALSE(clock.snapshot().precise);            /* Still holding an earlier estimate. */
    CHECK(clock.snapshot().confirmedPositionMs == 4); /* Exact 220 frames at 44100 Hz, independent of the held 8 ms. */
    CHECK(clock.snapshot().exactFrameCount);
    CHECK(clock.snapshot().restartPositionMs() == 4);
    sample.timing     = {.renderedFrames = 441, .precise = true};
    sample.sampledAt += 1ms;
    REQUIRE(clock.observe(sample));
    CHECK(clock.snapshot().precise);
    CHECK(clock.snapshot().positionMs == 10);
    CHECK(clock.snapshot().confirmedPositionMs == 10);
    /* Latency jitter cannot undo frames already confirmed by an exact counter. */
    sample.acceptedFrames += 10;
    sample.timing          = {.latencyMs = 100};
    sample.sampledAt      += 1ms;
    REQUIRE(clock.observe(sample));
    CHECK(clock.snapshot().renderedFrames == 441);
    CHECK(clock.snapshot().queuedFrames == 10);
    CHECK(clock.snapshot().confirmedPositionMs == 10);
    CHECK(clock.snapshot().restartPositionMs() == 10);
}

TEST_CASE("seek clock rejects old pipeline samples and preserves its anchor while buffering", "[audio][clock]") {
    AudioClock       clock{session, 2, 1000, 500, origin};
    AudioClockSample current{
        session, 2, 30, {.renderedFrames = 20, .queuedFrames = 10, .precise = true},
           origin + 2ms
    };
    CHECK_FALSE(clock.observe(current));
    REQUIRE(clock.setRunning(true, origin + 1ms));
    const auto initial = clock.snapshot();
    auto       stale   = current;
    SECTION("seek supersedes the old generation") { stale.generation = 1; }
    SECTION("another session cannot update this clock") {
        stale.session = domain::PlaybackSessionId{domain::Uuid::randomV4()};
    }
    SECTION("sample at the initial start timestamp is rejected") { stale.sampledAt = origin + 1ms; }
    SECTION("inconsistent backend counters") { stale.timing.renderedFrames = 21; }
    CHECK_FALSE(clock.observe(stale));
    CHECK(clock.snapshot() == initial);
    REQUIRE(clock.observe(current));
    const auto confirmed = clock.snapshot();
    CHECK(confirmed.positionMs == 520);
    CHECK(confirmed.generation == 2);
    CHECK(confirmed.session == session);
    CHECK_FALSE(clock.observe(current)); /* Duplicate observation. */
    CHECK_FALSE(clock.setRunning(false, origin));
    auto regressed       = current;
    regressed.sampledAt += 1ms;
    --regressed.timing.renderedFrames;
    ++regressed.timing.queuedFrames;
    CHECK_FALSE(clock.observe(regressed));
    --current.acceptedFrames;
    --current.timing.queuedFrames; /* Still internally consistent, but the submitted counter moved backwards. */
    current.sampledAt += 1ms;
    CHECK_FALSE(clock.observe(current));
    CHECK(clock.snapshot() == confirmed);
}

TEST_CASE("audio clock dates the zero-frame anchor once at physical start", "[audio][clock]") {
    AudioClock clock{session, 1, 1000, 500, origin};
    auto       anchor = clock.snapshot();
    CHECK(anchor.restartPositionMs() == 500);
    REQUIRE(clock.setRunning(false, origin + 1ms));
    CHECK_FALSE(clock.setRunning(true, origin));
    CHECK(clock.snapshot() == anchor);
    const auto startedAt = origin + 2ms;
    anchor.sampledAt     = startedAt;
    REQUIRE(clock.setRunning(true, startedAt));
    CHECK(clock.snapshot() == anchor);
    REQUIRE(clock.setRunning(false, origin + 3ms));
    REQUIRE(clock.setRunning(true, origin + 4ms));
    CHECK_FALSE(clock.observe({session, 1, 0, {}, origin + 4ms}));
    CHECK(clock.snapshot() == anchor);
}

TEST_CASE("audio clock bounds media milliseconds without overflowing frame counters", "[audio][clock]") {
    constexpr auto maxMs     = std::numeric_limits<std::uint32_t>::max();
    constexpr auto maxFrames = std::numeric_limits<std::uint64_t>::max();
    REQUIRE_THROWS_AS((AudioClock{session, 1, 0, 0, origin}), std::invalid_argument);
    AudioClock clock{session, 1, maxMs, maxMs - 1, origin};
    REQUIRE(clock.setRunning(true, origin));
    const OutputTiming consumed{.renderedFrames = maxFrames, .precise = true};
    REQUIRE(clock.observe({session, 1, maxFrames, consumed, origin + 1ms}));
    CHECK(clock.snapshot().positionMs == maxMs);
    CHECK(clock.snapshot().confirmedPositionMs == maxMs);
    CHECK(clock.snapshot().restartPositionMs() == maxMs);
}
} /* namespace */
