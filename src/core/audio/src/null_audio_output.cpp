module ToneFerry.Core.Audio;

import std;
import ToneFerry.Core.Audio.Detail.OutputState;
import ToneFerry.Core.Domain;

namespace tone_ferry::core::audio
{
namespace
{

class NullAudioOutput final : public IAudioOutput
{
public:
    [[nodiscard]] DeviceList enumerate_devices() const override
    {
        return {device()};
    }

    [[nodiscard]] OptionalDevice default_device() const override
    {
        return device();
    }

    [[nodiscard]] domain::Result<PcmFormat> open(DeviceSelection selection, PcmFormat requested) override
    {
        // 无声输出没有真实设备，不把固定路由请求伪装成成功。
        // The silent backend has no physical device and cannot honor a fixed route.
        if (selection.mode_ != DeviceRouteMode::FollowSystemDefault)
        {
            return detail::error(domain::ErrorCode::Unsupported, "audio.fixed_route_unsupported");
        }
        return state_.open(requested);
    }

    [[nodiscard]] domain::Result<OutputTiming> query_timing() const override
    {
        if (!state_.is_open())
        {
            return detail::OutputState::invalid_state();
        }
        return OutputTiming{.renderedFrames_ = rendered_, .precise_ = true};
    }

    [[nodiscard]] Status start() override
    {
        return state_.start();
    }

    [[nodiscard]] WriteResult submit_pcm(PcmView pcm) noexcept override
    {
        if (const auto status = state_.validate_write(pcm); status != WriteStatus::Ok)
        {
            return {0, status};
        }
        // Null 立即消费，无需保留样本；先检查累计计数是否溢出。
        // Null consumes immediately without retaining samples; guard the cumulative frame counter.
        if (pcm.frameCount_ > std::numeric_limits<std::uint64_t>::max() - rendered_)
        {
            return {0, WriteStatus::Failed};
        }
        rendered_ += pcm.frameCount_;
        return {pcm.frameCount_, WriteStatus::Ok};
    }

    [[nodiscard]] Status pause() override
    {
        return state_.pause();
    }

    [[nodiscard]] Status stop() override
    {
        // 停止后保留已打开的格式，为下一轮播放重置计数。
        // Stop keeps the negotiated format open and resets counters for the next run.
        auto result = state_.stop();
        if (result)
        {
            rendered_ = 0;
        }
        return result;
    }

    void close() noexcept override
    {
        state_.close();
        rendered_ = 0;
    }

    [[nodiscard]] Status set_volume(float linearGain) override
    {
        return detail::OutputState::validate_volume(linearGain);
    }

private:
    static OutputDeviceView device()
    {
        return {"null", "Null output", true};
    }

    detail::OutputState state_;
    std::uint64_t       rendered_ = 0;
};

}  // namespace

std::unique_ptr<IAudioOutput> make_null_audio_output()
{
    return std::make_unique<NullAudioOutput>();
}

}  // namespace tone_ferry::core::audio
