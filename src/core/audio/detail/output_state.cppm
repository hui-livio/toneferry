export module ToneFerry.Core.Audio.Detail.OutputState;

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;

export namespace tone_ferry::core::audio::detail
{

/**
 * @brief Creates a structured audio error.
 * zh_CN: 记录稳定的错误码和本地化键，不把后端异常文本带出。
 */
inline std::unexpected<domain::ServiceError> error(domain::ErrorCode code, const char* key)
{
    return std::unexpected(domain::ServiceError{.code_ = code, .messageKey_ = key, .safeDetails_ = {}});
}

/**
 * @brief Validates the audio output lifecycle for Null and Mock backends.
 * zh_CN: Null 和 Mock 共用的生命周期校验；状态由音频执行域串行维护。
 */
class OutputState
{
public:
    [[nodiscard]] bool is_open() const noexcept
    {
        return state_ != State::Closed;
    }

    [[nodiscard]] bool is_running() const noexcept
    {
        return state_ == State::Running;
    }

    [[nodiscard]] const PcmFormat& format() const noexcept
    {
        return format_;
    }

    [[nodiscard]] domain::Result<PcmFormat> open(PcmFormat requested)
    {
        if (is_open())
        {
            return invalid_state();
        }
        if (requested.sampleRate_ == 0 || requested.bytes_per_frame() == 0)
        {
            return error(domain::ErrorCode::InvalidArgument, "audio.invalid_pcm_format");
        }
        format_ = requested;
        state_  = State::Ready;
        return format_;
    }

    [[nodiscard]] Status start()
    {
        if (state_ != State::Ready && state_ != State::Paused)
        {
            return invalid_state();
        }
        state_ = State::Running;
        return {};
    }

    [[nodiscard]] Status pause()
    {
        if (!is_running())
        {
            return invalid_state();
        }
        state_ = State::Paused;
        return {};
    }

    /**
     * @brief Returns the open output to the ready state.
     * zh_CN: 仅切换状态，不关闭输出；调用后端负责丢弃待播帧、重置计数。
     */
    [[nodiscard]] Status stop()
    {
        if (!is_open())
        {
            return invalid_state();
        }
        state_ = State::Ready;
        return {};
    }

    void close() noexcept
    {
        state_ = State::Closed;
    }

    [[nodiscard]] static Status validate_volume(float linearGain)
    {
        if (!std::isfinite(linearGain) || linearGain < 0.0F || linearGain > 1.0F)
        {
            return error(domain::ErrorCode::InvalidArgument, "audio.invalid_volume");
        }
        return {};
    }

    [[nodiscard]] WriteStatus validate_write(PcmView pcm) const noexcept
    {
        if (!is_running())
        {
            return WriteStatus::InvalidState;
        }
        const auto stride = format_.bytes_per_frame();
        /**
         * @brief Checks the frame count without multiplying it by the frame size.
         * zh_CN: 先按帧大小做除法，避免畸形帧数导致乘法溢出。
         */
        if (pcm.bytes_.size() % stride != 0 || pcm.bytes_.size() / stride != pcm.frameCount_)
        {
            return WriteStatus::InvalidArgument;
        }
        return WriteStatus::Ok;
    }

    [[nodiscard]] static std::unexpected<domain::ServiceError> invalid_state()
    {
        return error(domain::ErrorCode::InvalidState, "audio.output_invalid_state");
    }

private:
    enum class State : std::uint8_t
    {
        Closed,
        Ready,
        Running,
        Paused
    };
    State     state_ = State::Closed;
    PcmFormat format_;
};

} /* namespace tone_ferry::core::audio::detail */
