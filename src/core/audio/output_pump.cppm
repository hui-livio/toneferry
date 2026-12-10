export module ToneFerry.Core.Audio:OutputPump;

import std;
import :AudioOutput;
import :PcmRingBuffer;
import ToneFerry.Core.Domain;

export namespace tone_ferry::core::audio
{

enum class PreviewInput : std::uint8_t
{
    RequireFrameLimit,
    AlreadyClipped
};

struct PumpResult
{
    WriteResult write_;
    bool        previewLimitReached_; /* Stop feeding; the device may still have an authorized tail to drain. */
};

/** Single consumer for one output generation. The ring uses the opened device's negotiated format.
 * The audio owner supplies the actual first resampled frame relative to clip zero (not a rounded seek hint).
 * Keep this object across pause, WouldBlock and short writes. Both borrowed objects must outlive it.
 * Require classified media. For a preview of unknown length require independently verified clip-only input.
 */
class OutputPump final
{
public:
    OutputPump(PcmRingBuffer& ring, IAudioOutput& output, const domain::MediaEdition& media,
               std::uint64_t firstOutputFrame, PreviewInput previewInput = PreviewInput::RequireFrameLimit);
    OutputPump(const OutputPump&)            = delete;
    OutputPump& operator=(const OutputPump&) = delete;

    /** Copy into PlaybackStarted at physical start. Short writes never change this original window. */
    [[nodiscard]] std::optional<PreviewFrameWindow> preview_window() const noexcept
    {
        return previewWindow_;
    }

    /** Offer at most one contiguous, authorized prefix. Never pop frames that the device did not accept. */
    [[nodiscard]] PumpResult pump_once() noexcept;

private:
    PcmRingBuffer&                    ring_;
    IAudioOutput&                     output_;
    std::optional<PreviewFrameWindow> previewWindow_;
    std::optional<std::uint64_t>      remainingFrames_;
    bool                              failed_ = false;
};

} /* namespace tone_ferry::core::audio */
