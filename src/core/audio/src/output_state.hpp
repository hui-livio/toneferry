#ifndef TONEFERRY_CORE_AUDIO_OUTPUT_STATE_HPP
#define TONEFERRY_CORE_AUDIO_OUTPUT_STATE_HPP

#include "toneferry/core/audio/audio_output.hpp"

#include <cmath>

namespace toneferry::core::audio::detail {

// 记录稳定的错误码和本地化键，不把后端异常文本带出。
// Carries a stable error code and localization key, not raw backend diagnostics.
inline std::unexpected<domain::ServiceError> error(domain::ErrorCode code, const char* key) {
    return std::unexpected(
        domain::ServiceError{.code = code, .messageKey = key, .safeDetails = {}});
}

// Null 和 Mock 共用的生命周期校验；状态由音频执行域串行维护。
// Shared lifecycle checks for Null and Mock; state is owned by the serial audio execution domain.
class OutputState {
public:
    [[nodiscard]] bool isOpen() const noexcept { return state_ != State::Closed; }
    [[nodiscard]] bool isRunning() const noexcept { return state_ == State::Running; }
    [[nodiscard]] const PcmFormat& format() const noexcept { return format_; }

    [[nodiscard]] domain::Result<PcmFormat> open(PcmFormat requested) {
        if (isOpen()) {
            return invalidState();
        }
        if (requested.sampleRate == 0 || requested.bytesPerFrame() == 0) {
            return error(domain::ErrorCode::InvalidArgument, "audio.invalid_pcm_format");
        }
        format_ = requested;
        state_  = State::Ready;
        return format_;
    }

    [[nodiscard]] Status start() {
        if (state_ != State::Ready && state_ != State::Paused) {
            return invalidState();
        }
        state_ = State::Running;
        return {};
    }

    [[nodiscard]] Status pause() {
        if (!isRunning()) {
            return invalidState();
        }
        state_ = State::Paused;
        return {};
    }

    // 仅切换状态；调用后端负责丢弃待播帧、重置计数。
    // Transitions state only; the backend discards pending frames and resets its counters.
    [[nodiscard]] Status stop() {
        if (!isOpen()) {
            return invalidState();
        }
        state_ = State::Ready;
        return {};
    }

    void close() noexcept { state_ = State::Closed; }

    [[nodiscard]] static Status validateVolume(float linearGain) {
        if (!std::isfinite(linearGain) || linearGain < 0.0F || linearGain > 1.0F) {
            return error(domain::ErrorCode::InvalidArgument, "audio.invalid_volume");
        }
        return {};
    }

    [[nodiscard]] WriteStatus validateWrite(PcmView pcm) const noexcept {
        if (!isRunning()) {
            return WriteStatus::InvalidState;
        }
        const auto stride = format_.bytesPerFrame();
        // 先按帧大小做除法，避免畸形帧数导致乘法溢出。
        // Divide first to avoid overflow when the caller reports a malformed frame count.
        if (pcm.bytes.size() % stride != 0 || pcm.bytes.size() / stride != pcm.frameCount) {
            return WriteStatus::InvalidArgument;
        }
        return WriteStatus::Ok;
    }

    [[nodiscard]] static std::unexpected<domain::ServiceError> invalidState() {
        return error(domain::ErrorCode::InvalidState, "audio.output_invalid_state");
    }

private:
    enum class State : std::uint8_t { Closed, Ready, Running, Paused };
    State     state_ = State::Closed;
    PcmFormat format_;
};

}  // namespace toneferry::core::audio::detail

#endif  // TONEFERRY_CORE_AUDIO_OUTPUT_STATE_HPP
