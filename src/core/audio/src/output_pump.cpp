module toneferry.core.audio;

import std;
import toneferry.core.domain;

namespace toneferry::core::audio {

OutputPump::OutputPump(PcmRingBuffer& ring, IAudioOutput& output, const domain::MediaEdition& media,
                       std::uint64_t firstOutputFrame, PreviewInput previewInput)
    : ring_(ring), output_(output) {
    if (media.extent == domain::MediaExtent::FullTrack && !media.previewEndMs)
        return;
    if (media.extent != domain::MediaExtent::Preview)
        throw std::invalid_argument("output requires a confirmed full track or preview");
    if (!media.previewEndMs) {
        if (previewInput != PreviewInput::AlreadyClipped)
            throw std::invalid_argument("unknown preview length requires clip-only input");
        return;
    }
    previewWindow_ = PreviewFrameWindow::fromOutput(*media.previewEndMs, ring.format().sampleRate, firstOutputFrame);
    if (!previewWindow_)
        throw std::invalid_argument("invalid preview output interval");
    remainingFrames_ = previewWindow_->frameCount();
}

PumpResult OutputPump::pumpOnce() noexcept {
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
    if (!pcm.frameCount)
        return {
            WriteResult{0, WriteStatus::WouldBlock},
            false
        };
    if (remainingFrames_ && pcm.frameCount > *remainingFrames_) {
        pcm.frameCount = static_cast<std::size_t>(*remainingFrames_);
        pcm.bytes      = pcm.bytes.first(pcm.frameCount * ring_.format().bytesPerFrame());
    }
    const auto write = output_.submitPcm(pcm);
    if (write.acceptedFrames > pcm.frameCount || !ring_.consume(write.acceptedFrames)) {
        failed_ = true; /* No trustworthy cursor after an invalid acknowledgment; never retry this generation. */
        return {
            WriteResult{0, WriteStatus::Failed},
            false
        };
    }
    if (remainingFrames_)
        *remainingFrames_ -= write.acceptedFrames;
    return {write, remainingFrames_ == 0};
}

} /* namespace toneferry::core::audio */
