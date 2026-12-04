export module toneferry.test.player_clock_sample;

import std;
import toneferry.core.application;
import toneferry.core.audio;
import toneferry.core.domain;

export namespace toneferry::test {

/* At 1 kHz, one consumed frame advances one millisecond from this output generation's media anchor. */
inline core::audio::AudioClockSnapshot clockAt(const core::application::PlaybackEventContext& context,
                                               core::domain::SteadyTimePoint sampledAt, std::uint32_t anchorMs,
                                               std::uint32_t consumedFrames) {
    const auto position = static_cast<std::uint32_t>(std::min<std::uint64_t>(
        static_cast<std::uint64_t>(anchorMs) + consumedFrames, std::numeric_limits<std::uint32_t>::max()));
    return {.session             = context.session,
            .generation          = context.generation,
            .renderedFrames      = consumedFrames,
            .sampleRate          = 1000,
            .positionMs          = position,
            .confirmedPositionMs = position,
            .precise             = true,
            .exactFrameCount     = true,
            .sampledAt           = sampledAt};
}

inline core::application::OutputCheckpoint checkpointAt(const core::application::PlaybackStarted& start,
                                                        core::domain::SteadyTimePoint             sampledAt,
                                                        std::uint32_t                             consumedFrames) {
    return {start, clockAt(start.context, sampledAt, start.startPositionMs, consumedFrames)};
}

} /* namespace toneferry::test */
