export module toneferry.core.audio:output_pump;

import std;
import :audio_output;
import :pcm_ring_buffer;
import toneferry.core.domain;

export namespace toneferry::core::audio {

enum class PreviewInput : std::uint8_t { RequireFrameLimit, AlreadyClipped };

struct PumpResult {
    WriteResult write;
    bool        previewLimitReached; /* Stop feeding; the device may still have an authorized tail to drain. */
};

/** Single consumer for one output generation. The ring uses the opened device's negotiated format.
 * The audio owner supplies the actual first resampled frame relative to clip zero (not a rounded seek hint).
 * Keep this object across pause, WouldBlock and short writes. Both borrowed objects must outlive it.
 * Require classified media. For a preview of unknown length require independently verified clip-only input.
 */
class OutputPump final {
public:
    OutputPump(PcmRingBuffer& ring, IAudioOutput& output, const domain::MediaEdition& media,
               std::uint64_t firstOutputFrame, PreviewInput previewInput = PreviewInput::RequireFrameLimit);
    OutputPump(const OutputPump&)            = delete;
    OutputPump& operator=(const OutputPump&) = delete;
    /** Copy into PlaybackStarted at physical start. Short writes never change this original window. */
    [[nodiscard]] std::optional<PreviewFrameWindow> previewWindow() const noexcept { return previewWindow_; }
    /** Offer at most one contiguous, authorized prefix. Never pop frames that the device did not accept. */
    [[nodiscard]] PumpResult pumpOnce() noexcept;

private:
    PcmRingBuffer&                    ring_;
    IAudioOutput&                     output_;
    std::optional<PreviewFrameWindow> previewWindow_;
    std::optional<std::uint64_t>      remainingFrames_;
    bool                              failed_ = false;
};

} /* namespace toneferry::core::audio */
