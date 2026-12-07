module ToneFerry.Core.Audio;

import std;
import ToneFerry.Core.Domain;

namespace tone_ferry::core::audio
{
namespace
{

std::uint32_t media_position(std::uint32_t anchor, std::uint32_t rate, std::uint64_t frames) noexcept
{
    constexpr auto kMaxMs = std::numeric_limits<std::uint32_t>::max();
    /* Test the representable range before multiplying a 64-bit frame counter by 1000. */
    if (frames > static_cast<std::uint64_t>(kMaxMs - anchor) * rate / 1000)
    {
        return kMaxMs;
    }
    return anchor + static_cast<std::uint32_t>(frames * 1000 / rate);
}

} /* namespace */

AudioClock::AudioClock(domain::PlaybackSessionId session, domain::PlaybackGeneration generation,
                       std::uint32_t sampleRate, std::uint32_t startPositionMs, domain::SteadyTimePoint createdAt)
    : startPositionMs_(startPositionMs), snapshot_{.session_             = session,
                                                   .generation_          = generation,
                                                   .sampleRate_          = sampleRate,
                                                   .positionMs_          = startPositionMs,
                                                   .confirmedPositionMs_ = startPositionMs,
                                                   .sampledAt_           = createdAt,
                                                   .sampledPositionMs_   = startPositionMs},
      lastControl_(createdAt)
{
    if (sampleRate == 0)
    {
        throw std::invalid_argument("audio clock requires a nonzero sample rate");
    }
}

bool AudioClock::set_running(bool running, domain::SteadyTimePoint at) noexcept
{
    if (at < lastControl_ || at < snapshot_.sampledAt_)
    {
        return false;
    }
    if (running)
    {
        if (phase_ == Phase::BeforeStart)
        {
            snapshot_.sampledAt_ = at; /* A real zero-frame checkpoint, even if teardown precedes the first sample. */
        }
        phase_ = Phase::Running;
    }
    else if (phase_ == Phase::Running)
    {
        phase_ = Phase::Frozen;
    }
    lastControl_ = at;
    return true;
}

bool AudioClock::observe(const AudioClockSample& sample) noexcept
{
    if (phase_ != Phase::Running || sample.session_ != snapshot_.session_ ||
        sample.generation_ != snapshot_.generation_ || sample.sampledAt_ <= lastControl_ ||
        sample.sampledAt_ <= snapshot_.sampledAt_ || sample.acceptedFrames_ < acceptedFrames_ ||
        sample.timing_.queuedFrames_ > sample.acceptedFrames_ - snapshot_.lastExactFrames_)
    {
        return false;
    }
    auto queued   = sample.timing_.queuedFrames_;
    auto rendered = sample.timing_.renderedFrames_;
    if (sample.timing_.precise_)
    {
        if (rendered != sample.acceptedFrames_ - queued)
        {
            return false;
        }
        snapshot_.lastExactFrames_ = rendered;
    }
    else
    {
        const auto latencyFrames =
            (static_cast<std::uint64_t>(sample.timing_.latencyMs_) * snapshot_.sampleRate_ + 999) / 1000;
        queued   = std::min(sample.acceptedFrames_ - snapshot_.lastExactFrames_, std::max(queued, latencyFrames));
        rendered = sample.acceptedFrames_ - queued;
    }
    snapshot_.sampledPositionMs_ = media_position(startPositionMs_, snapshot_.sampleRate_, rendered);
    if (sample.timing_.precise_)
    {
        snapshot_.confirmedPositionMs_ = snapshot_.sampledPositionMs_;
    }
    snapshot_.exactFrameCount_ = sample.timing_.precise_;
    snapshot_.precise_         = snapshot_.exactFrameCount_ && snapshot_.sampledPositionMs_ >= snapshot_.positionMs_;
    snapshot_.positionMs_      = std::max(snapshot_.positionMs_, snapshot_.sampledPositionMs_);
    snapshot_.renderedFrames_  = rendered;
    snapshot_.queuedFrames_    = queued;
    snapshot_.latencyMs_       = sample.timing_.latencyMs_;
    snapshot_.sampledAt_       = sample.sampledAt_;
    acceptedFrames_            = sample.acceptedFrames_;
    return true;
}

} /* namespace tone_ferry::core::audio */
