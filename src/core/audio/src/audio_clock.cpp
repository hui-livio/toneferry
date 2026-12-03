#include "toneferry/core/audio/audio_clock.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace toneferry::core::audio {
namespace {

std::uint32_t mediaPosition(std::uint32_t anchor, std::uint32_t rate, std::uint64_t frames) noexcept {
    constexpr auto maxMs = std::numeric_limits<std::uint32_t>::max();
    // Test the representable range before multiplying a 64-bit frame counter by 1000.
    if (frames > static_cast<std::uint64_t>(maxMs - anchor) * rate / 1000) {
        return maxMs;
    }
    return anchor + static_cast<std::uint32_t>(frames * 1000 / rate);
}

}  // namespace

AudioClock::AudioClock(domain::PlaybackSessionId session, domain::PlaybackGeneration generation,
                       std::uint32_t sampleRate, std::uint32_t startPositionMs, domain::SteadyTimePoint createdAt)
    : startPositionMs_(startPositionMs), snapshot_{.session    = session,
                                                   .generation = generation,
                                                   .sampleRate = sampleRate,
                                                   .positionMs = startPositionMs,
                                                   .sampledAt  = createdAt},
      lastControl_(createdAt) {
    if (sampleRate == 0) {
        throw std::invalid_argument("audio clock requires a nonzero sample rate");
    }
}

bool AudioClock::setRunning(bool running, domain::SteadyTimePoint at) noexcept {
    if (at < lastControl_ || at < snapshot_.sampledAt) {
        return false;
    }
    running_     = running;
    lastControl_ = at;
    return true;
}

bool AudioClock::observe(const AudioClockSample& sample) noexcept {
    if (!running_ || sample.session != snapshot_.session || sample.generation != snapshot_.generation ||
        sample.sampledAt <= lastControl_ || sample.sampledAt <= snapshot_.sampledAt ||
        sample.acceptedFrames < acceptedFrames_ ||
        sample.timing.queuedFrames > sample.acceptedFrames - confirmedFrames_) {
        return false;
    }
    auto queued   = sample.timing.queuedFrames;
    auto rendered = sample.timing.renderedFrames;
    if (sample.timing.precise) {
        if (rendered != sample.acceptedFrames - queued) {
            return false;
        }
        confirmedFrames_ = rendered;
    } else {
        const auto latencyFrames =
            (static_cast<std::uint64_t>(sample.timing.latencyMs) * snapshot_.sampleRate + 999) / 1000;
        queued   = std::min(sample.acceptedFrames - confirmedFrames_, std::max(queued, latencyFrames));
        rendered = sample.acceptedFrames - queued;
    }
    const auto position      = mediaPosition(startPositionMs_, snapshot_.sampleRate, rendered);
    snapshot_.precise        = sample.timing.precise && position >= snapshot_.positionMs;
    snapshot_.positionMs     = std::max(snapshot_.positionMs, position);
    snapshot_.renderedFrames = rendered;
    snapshot_.queuedFrames   = queued;
    snapshot_.latencyMs      = sample.timing.latencyMs;
    snapshot_.sampledAt      = sample.sampledAt;
    acceptedFrames_          = sample.acceptedFrames;
    return true;
}

}  // namespace toneferry::core::audio
