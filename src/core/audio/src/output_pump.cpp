module ToneFerry.Core.Audio;

import std;
import ToneFerry.Core.Domain;

namespace tone_ferry::core::audio
{

OutputPump::OutputPump(PcmRingBuffer& ring, IAudioOutput& output, const domain::MediaEdition& media,
                       std::uint64_t firstOutputFrame, PreviewInput previewInput)
    : ring_(ring), output_(output)
{
    if (media.extent_ == domain::MediaExtent::FullTrack && !media.previewEndMs_)
        return;
    if (media.extent_ != domain::MediaExtent::Preview)
        throw std::invalid_argument("output requires a confirmed full track or preview");
    if (!media.previewEndMs_)
    {
        if (previewInput != PreviewInput::AlreadyClipped)
            throw std::invalid_argument("unknown preview length requires clip-only input");
        return;
    }
    previewWindow_ = PreviewFrameWindow::from_output(*media.previewEndMs_, ring.format().sampleRate_, firstOutputFrame);
    if (!previewWindow_)
        throw std::invalid_argument("invalid preview output interval");
    remainingFrames_ = previewWindow_->frame_count();
}

PumpResult OutputPump::pump_once() noexcept
{
    if (failed_)
        return {
            WriteResult{0, WriteStatus::Failed},
            false
        };
    if (remainingFrames_ == 0)
        return {
            WriteResult{0, WriteStatus::Ok},
            true
        };
    auto pcm = ring_.peek();
    if (!pcm.frameCount_)
        return {
            WriteResult{0, WriteStatus::WouldBlock},
            false
        };
    if (remainingFrames_ && pcm.frameCount_ > *remainingFrames_)
    {
        pcm.frameCount_ = static_cast<std::size_t>(*remainingFrames_);
        pcm.bytes_      = pcm.bytes_.first(pcm.frameCount_ * ring_.format().bytes_per_frame());
    }
    const auto write = output_.submit_pcm(pcm);
    if (write.acceptedFrames_ > pcm.frameCount_ || !ring_.consume(write.acceptedFrames_))
    {
        failed_ = true; /* No trustworthy cursor after an invalid acknowledgment; never retry this generation. */
        return {
            WriteResult{0, WriteStatus::Failed},
            false
        };
    }
    if (remainingFrames_)
        *remainingFrames_ -= write.acceptedFrames_;
    return {write, remainingFrames_ == 0};
}

} /* namespace tone_ferry::core::audio */
