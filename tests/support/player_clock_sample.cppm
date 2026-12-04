export module ToneFerry.Test.PlayerClockSample;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;

export namespace tone_ferry::test {

/* At 1 kHz, one consumed frame advances one millisecond from this output generation's media anchor. */
inline core::audio::AudioClockSnapshot clock_at(const core::application::PlaybackEventContext& context,
                                                core::domain::SteadyTimePoint sampledAt, std::uint32_t anchorMs,
                                                std::uint32_t consumedFrames) {
    const auto position = static_cast<std::uint32_t>(std::min<std::uint64_t>(
        static_cast<std::uint64_t>(anchorMs) + consumedFrames, std::numeric_limits<std::uint32_t>::max()));
    return {.session_             = context.session_,
            .generation_          = context.generation_,
            .renderedFrames_      = consumedFrames,
            .sampleRate_          = 1000,
            .positionMs_          = position,
            .confirmedPositionMs_ = position,
            .precise_             = true,
            .exactFrameCount_     = true,
            .sampledAt_           = sampledAt};
}

inline core::application::OutputCheckpoint checkpoint_at(const core::application::PlaybackStarted& start,
                                                         core::domain::SteadyTimePoint             sampledAt,
                                                         std::uint32_t                             consumedFrames) {
    return {start, clock_at(start.context_, sampledAt, start.startPositionMs_, consumedFrames)};
}

} /* namespace tone_ferry::test */
