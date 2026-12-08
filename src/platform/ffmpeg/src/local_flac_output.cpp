#include <cstdlib> /* en: Keep C++ standard library declarations outside the FFmpeg C linkage block.
 * zh_CN: 将 C++ 标准库声明放在 FFmpeg 的 C 链接块外。
 */

extern "C"
{
#include <libswresample/swresample.h>
}

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.FFmpeg.LocalFlacDecoder;

namespace tone_ferry::platform::ffmpeg
{
namespace
{

namespace audio  = core::audio;
namespace domain = core::domain;
using namespace std::chrono_literals;

audio::Status output_error(domain::ErrorCode code, const char* key, const domain::OperationContext& operation)
{
    return std::unexpected(domain::ServiceError{
        .code_        = code,
        .messageKey_  = key,
        .provider_    = operation.provider_,
        .operation_   = operation.operationId_,
        .safeDetails_ = {},
    });
}

AVChannelLayout channel_layout(audio::ChannelLayout layout) noexcept
{
    constexpr AVChannelLayout kMono   = AV_CHANNEL_LAYOUT_MONO;
    constexpr AVChannelLayout kStereo = AV_CHANNEL_LAYOUT_STEREO;
    return layout == audio::ChannelLayout::Mono ? kMono : kStereo;
}

struct Resampler
{
    static void release(SwrContext* context) noexcept
    {
        swr_free(&context);
    }

    const audio::PcmFormat                          outputFormat_;
    audio::PcmFormat                                inputFormat_{};
    std::optional<std::uint64_t>                    primingFrames_{0};
    std::unique_ptr<SwrContext, decltype(&release)> context_{nullptr, &release};
    std::vector<std::byte>                          buffer_;

    [[nodiscard]] bool open(audio::PcmFormat inputFormat) noexcept
    {
        inputFormat_ = inputFormat;
        auto        inputLayout{channel_layout(inputFormat.layout_)};
        auto        outputLayout{channel_layout(outputFormat_.layout_)};
        const auto  sampleFormat{outputFormat_.sampleType_ == audio::SampleType::Signed16 ? AV_SAMPLE_FMT_S16
                                                                                          : AV_SAMPLE_FMT_FLT};
        SwrContext* raw{};
        const auto  allocated{swr_alloc_set_opts2(
            &raw, &outputLayout, sampleFormat, static_cast<int>(outputFormat_.sampleRate_), &inputLayout,
            AV_SAMPLE_FMT_S16, static_cast<int>(inputFormat.sampleRate_), 0, nullptr)};
        context_.reset(raw);
        return allocated >= 0 && context_ && swr_init(context_.get()) >= 0;
    }

    [[nodiscard]] std::optional<audio::PcmView> convert(audio::PcmView pcm)
    {
        /* en: Bound the conversion workspace even for extreme rate ratios.
 * zh_CN: 即使采样率比值极端，也限制转换工作区大小。
 */
        constexpr int kMaxConvertedFrames{1 << 20};
        const auto    framesIn{static_cast<int>(pcm.frameCount_)};
        const auto    capacity{swr_get_out_samples(context_.get(), framesIn)};
        if (capacity < 0 || capacity > kMaxConvertedFrames)
        {
            return std::nullopt;
        }
        const auto stride{outputFormat_.bytes_per_frame()};
        buffer_.resize(static_cast<std::size_t>(capacity) * stride);
        auto*       destination{reinterpret_cast<std::uint8_t*>(buffer_.data())};
        const auto* source{reinterpret_cast<const std::uint8_t*>(pcm.bytes_.data())};
        const auto  converted{
            swr_convert(context_.get(), &destination, capacity, framesIn > 0 ? &source : nullptr, framesIn)};
        if (converted < 0 || converted > capacity)
        {
            return std::nullopt;
        }
        const auto count{static_cast<std::size_t>(converted)};
        return audio::PcmView{.bytes_ = std::span{buffer_}.first(count * stride), .frameCount_ = count};
    }
};

audio::Status submit_block(audio::PcmView pcm, audio::PcmRingBuffer& ring, audio::OutputPump& pump,
                           const domain::OperationContext& operation, std::function<void()>& onFirstPcm,
                           const std::function<audio::Status()>& beforeWrite)
{
    const auto stride{ring.format().bytes_per_frame()};
    auto       progressDeadline{domain::SteadyTimePoint::clock::now() + 5s};
    while (pcm.frameCount_ != 0 || ring.readable_frames() != 0)
    {
        if (auto active{operation.check_active(domain::SteadyTimePoint::clock::now())}; !active)
        {
            return active;
        }
        if (beforeWrite)
        {
            const auto began{domain::SteadyTimePoint::clock::now()};
            if (auto ready{beforeWrite()}; !ready)
            {
                return ready;
            }
            const auto now{domain::SteadyTimePoint::clock::now()};
            /* en: A successful control callback does not extend the operation's lifetime.
 * zh_CN: 控制回调成功并不延长操作有效期。
 */
            if (auto active{operation.check_active(now)}; !active)
            {
                return active;
            }
            progressDeadline += now - began;
        }
        if (pcm.frameCount_ != 0)
        {
            const auto write{ring.write(pcm)};
            if (write.status_ != audio::WriteStatus::Ok && write.status_ != audio::WriteStatus::WouldBlock)
            {
                return output_error(domain::ErrorCode::InvalidArgument, "audio.invalid_resampled_pcm", operation);
            }
            /* en: Advance only past frames accepted by the ring; retry the unwritten suffix.
 * zh_CN: 只越过环形缓冲已接收的帧，保留未写入的后缀供重试。
 */
            pcm.bytes_       = pcm.bytes_.subspan(write.acceptedFrames_ * stride);
            pcm.frameCount_ -= write.acceptedFrames_;
        }
        const auto write{pump.pump_once().write_};
        if (write.status_ != audio::WriteStatus::Ok && write.status_ != audio::WriteStatus::WouldBlock)
        {
            const auto code{write.status_ == audio::WriteStatus::DeviceUnavailable
                                ? domain::ErrorCode::AudioDeviceUnavailable
                                : domain::ErrorCode::InvalidState};
            return output_error(code, "audio.local_output_write_failed", operation);
        }
        if (write.acceptedFrames_ != 0)
        {
            /* en: Only actual output progress resets the stall deadline and can signal playback start.
 * zh_CN: 只有输出实际接收帧时才延长停滞截止，并允许报告首播。
 */
            progressDeadline = domain::SteadyTimePoint::clock::now() + 5s;
            if (onFirstPcm)
            {
                std::exchange(onFirstPcm, {})();
            }
        }
        else
        {
            if (domain::SteadyTimePoint::clock::now() >= progressDeadline)
            {
                return output_error(domain::ErrorCode::DeadlineExceeded, "audio.local_output_stalled", operation);
            }
            /* en: shortcut: poll with a deadline until device readiness can drive the pump.
 * zh_CN: 暂按截止时间轮询，待设备就绪通知可驱动输出泵后替换。
 */
            std::this_thread::sleep_until(std::min(operation.deadline_, domain::SteadyTimePoint::clock::now() + 1ms));
        }
    }
    return operation.check_active(domain::SteadyTimePoint::clock::now());
}

} /* namespace */

core::audio::Status submit_local_flac(core::audio::IByteStream& stream, core::audio::IAudioOutput& output,
                                      core::audio::PcmFormat                outputFormat,
                                      const core::domain::OperationContext& operation, std::function<void()> onFirstPcm,
                                      std::function<core::audio::Status()> beforeWrite, FlacPosition position)
{
    if (auto active{operation.check_active(domain::SteadyTimePoint::clock::now())}; !active)
    {
        return active;
    }
    if (outputFormat.sampleRate_ == 0 || !std::in_range<int>(outputFormat.sampleRate_) ||
        outputFormat.bytes_per_frame() == 0)
    {
        return output_error(domain::ErrorCode::InvalidArgument, "audio.invalid_pcm_format", operation);
    }
    constexpr std::size_t kRingFrames{1024};
    audio::PcmRingBuffer  ring{outputFormat, kRingFrames};
    audio::OutputPump     pump{ring, output, domain::MediaEdition{.extent_ = domain::MediaExtent::FullTrack}, 0};
    Resampler             resampler{.outputFormat_ = outputFormat, .buffer_ = {}};
    const auto            onPcm{[&](audio::PcmFormat inputFormat, audio::PcmView pcm) -> audio::Status {
        if (inputFormat == outputFormat)
        {
            return submit_block(pcm, ring, pump, operation, onFirstPcm, beforeWrite);
        }
        if (!resampler.context_)
        {
            /* en: Limit extreme downsampling to avoid allocating huge filter tables in swr_init.
 * zh_CN: 限制极端降采样，避免 swr_init 分配过大的滤波表。
 */
            constexpr std::uint64_t kMaxRateRatio{32};
            const auto [lowerRate, higherRate]{std::minmax(inputFormat.sampleRate_, outputFormat.sampleRate_)};
            if (higherRate > kMaxRateRatio * lowerRate)
            {
                return output_error(domain::ErrorCode::Unsupported, "audio.resampler_rate_ratio_unsupported",
                                    operation);
            }
            if (!resampler.open(inputFormat))
            {
                return output_error(domain::ErrorCode::DecodeFailed, "audio.resampler_open_failed", operation);
            }
        }
        const auto converted{resampler.convert(pcm)};
        if (!converted)
        {
            return output_error(domain::ErrorCode::DecodeFailed, "audio.resampler_convert_failed", operation);
        }
        if (converted->frameCount_ != 0)
        {
            resampler.primingFrames_.reset();
        }
        else if (resampler.primingFrames_)
        {
            *resampler.primingFrames_ += pcm.frameCount_;
        }
        return submit_block(*converted, ring, pump, operation, onFirstPcm, beforeWrite);
    }};
    if (auto decoded{
            decode_local_flac(stream, operation.cancellation_, onPcm, operation.deadline_, std::move(position))};
        !decoded)
    {
        if (auto active{operation.check_active(domain::SteadyTimePoint::clock::now())}; !active)
        {
            return active;
        }
        return decoded;
    }
    /* en: A suffix shorter than the filter startup delay can disappear on a normal flush.
     * Extend that input with zeros, submitting only the output frames covered by real input.
     * zh_CN: 短于滤波器启动延迟的尾段在普通排空时可能消失。用零延展输入，仅提交真实输入时长所覆盖的输出帧。
     */
    std::optional<std::uint64_t> shortTailFrames;
    if (resampler.context_ && resampler.primingFrames_)
    {
        const auto rate{resampler.inputFormat_.sampleRate_};
        shortTailFrames = (*resampler.primingFrames_ * outputFormat.sampleRate_ + rate - 1) / rate;
    }
    constexpr std::array<std::byte, 256> kZeros{};
    /* en: Flush delayed resampler frames after EOF so the end of the track is not cut off.
 * zh_CN: 输入到尾后排出重采样器的延迟帧，避免截掉曲尾。
 */
    while (resampler.context_)
    {
        const auto padding{
            shortTailFrames ? audio::PcmView{kZeros, kZeros.size() / resampler.inputFormat_.bytes_per_frame()}
                            : audio::PcmView{}
        };
        auto tail{resampler.convert(padding)};
        if (!tail)
        {
            return output_error(domain::ErrorCode::DecodeFailed, "audio.resampler_flush_failed", operation);
        }
        if (shortTailFrames)
        {
            tail->frameCount_  = std::min<std::uint64_t>(tail->frameCount_, *shortTailFrames);
            tail->bytes_       = tail->bytes_.first(tail->frameCount_ * outputFormat.bytes_per_frame());
            *shortTailFrames  -= tail->frameCount_;
        }
        else if (tail->frameCount_ == 0)
        {
            break;
        }
        if (auto status{submit_block(*tail, ring, pump, operation, onFirstPcm, beforeWrite)}; !status)
        {
            return status;
        }
        if (shortTailFrames == 0)
        {
            break;
        }
    }
    return operation.check_active(domain::SteadyTimePoint::clock::now());
}

} /* namespace tone_ferry::platform::ffmpeg */
