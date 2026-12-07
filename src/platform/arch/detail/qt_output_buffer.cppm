export module ToneFerry.Platform.Arch.Detail.QtOutputBuffer;

import std;
import ToneFerry.Core.Audio;

export namespace tone_ferry::platform::arch::detail
{

/** One playback run: Audio submits whole frames; only the Qt device callback consumes them. */
class QtOutputBuffer
{
public:
    QtOutputBuffer(core::audio::PcmFormat format, std::size_t frames) : ring_{format, frames}
    {
    }

    [[nodiscard]] core::audio::WriteResult write(core::audio::PcmView pcm) noexcept
    {
        const auto result{ring_.write(pcm)};
        accepted_ += result.acceptedFrames_;
        return result;
    }

    void fill(std::span<std::byte> destination) noexcept
    {
        const auto stride{ring_.format().bytes_per_frame()};
        while (destination.size() >= stride)
        {
            const auto pcm{ring_.peek()};
            const auto count{std::min(pcm.frameCount_, destination.size() / stride)};
            if (!count)
            {
                break;
            }
            const auto bytes{count * stride};
            std::memcpy(destination.data(), pcm.bytes_.data(), bytes);
            rendered_.fetch_add(count, std::memory_order_relaxed);
            static_cast<void>(ring_.consume(count));
            destination = destination.subspan(bytes);
        }
        /* Underrun silence belongs to the device, not the media clock. */
        std::ranges::fill(destination, std::byte{});
    }

    /** Counts only media taken by Qt, not a precise hardware playhead. Audio domain only. */
    [[nodiscard]] core::audio::OutputTiming timing() const noexcept
    {
        const auto rendered{rendered_.load(std::memory_order_relaxed)};
        const auto queued{accepted_ - rendered};
        const auto rate{ring_.format().sampleRate_};
        return {.renderedFrames_ = rendered,
                .queuedFrames_   = queued,
                .latencyMs_      = static_cast<std::uint32_t>((queued * 1000 + rate - 1) / rate),
                .precise_        = false};
    }

private:
    core::audio::PcmRingBuffer ring_;
    std::uint64_t              accepted_{};
    std::atomic_uint64_t       rendered_{};
};

} /* namespace tone_ferry::platform::arch::detail */
