#include "mock_audio_output.hpp"

#include <algorithm>
#include <limits>
#include <utility>

namespace toneferry::core::audio::test {
namespace {

std::unexpected<domain::ServiceError> deviceUnavailable() {
    return detail::error(domain::ErrorCode::AudioDeviceUnavailable, "audio.device_unavailable");
}

}  // namespace

MockAudioOutput::MockAudioOutput(std::size_t captureLimit, std::vector<std::size_t> writeLimits,
                                 DeviceList devices)
    : captureLimit_(captureLimit), writeLimits_(std::move(writeLimits)),
      devices_(std::move(devices)) {}

DeviceList MockAudioOutput::enumerateDevices() const { return devices_; }

OptionalDevice MockAudioOutput::defaultDevice() const {
    const auto device = std::ranges::find(devices_, true, &OutputDeviceView::isSystemDefault);
    if (device == devices_.end()) {
        return std::nullopt;
    }
    return *device;
}

domain::Result<PcmFormat> MockAudioOutput::open(DeviceSelection selection, PcmFormat requested) {
    if (state_.isOpen()) {
        return detail::OutputState::invalidState();
    }
    // 只在 open 时解析路由；默认设备变化由调用方决定何时重开。
    // Resolve the route at open time; the caller chooses when to reopen after a default change.
    std::string deviceId;
    switch (selection.mode) {
    case DeviceRouteMode::FollowSystemDefault: {
        auto device = defaultDevice();
        if (!device) {
            return deviceUnavailable();
        }
        deviceId = std::move(device->deviceId);
        break;
    }
    case DeviceRouteMode::Fixed:
        if (selection.deviceId.empty()) {
            return detail::error(domain::ErrorCode::InvalidArgument, "audio.missing_device_id");
        }
        if (std::ranges::find(devices_, selection.deviceId, &OutputDeviceView::deviceId) ==
            devices_.end()) {
            return deviceUnavailable();
        }
        deviceId = std::move(selection.deviceId);
        break;
    default:
        return detail::error(domain::ErrorCode::InvalidArgument, "audio.invalid_route_mode");
    }

    const auto stride = requested.bytesPerFrame();
    if (requested.sampleRate == 0 || stride == 0) {
        return detail::error(domain::ErrorCode::InvalidArgument, "audio.invalid_pcm_format");
    }
    // 在控制路径检查容量并预分配，提交路径不会扩容。
    // Check capacity and preallocate on the control path so submission never grows the buffer.
    if (captureLimit_ > capture_.max_size() / stride) {
        return detail::error(domain::ErrorCode::InvalidArgument, "audio.capture_too_large");
    }
    capture_.resize(captureLimit_ * stride);
    activeDeviceId_ = std::move(deviceId);
    return state_.open(requested);
}

domain::Result<OutputTiming> MockAudioOutput::queryTiming() const {
    if (!state_.isOpen()) {
        return detail::OutputState::invalidState();
    }
    if (deviceLost_) {
        return deviceUnavailable();
    }
    constexpr long double millisPerSecond = 1000.0L;
    // 延迟只由待消费帧数和采样率决定，不依赖墙上时钟或线程休眠。
    // Derive latency from queued frames and sample rate, not wall-clock time or thread sleeps.
    const auto queued  = capturedFrames_ - renderedFrames_;
    const auto latency = millisPerSecond * static_cast<long double>(queued) /
                         static_cast<long double>(state_.format().sampleRate);
    return OutputTiming{
        .renderedFrames = renderedFrames_,
        .queuedFrames   = queued,
        .latencyMs      = static_cast<std::uint32_t>(
            std::min(latency, static_cast<long double>(std::numeric_limits<std::uint32_t>::max()))),
        .precise = true,
    };
}

Status MockAudioOutput::start() {
    if (deviceLost_) {
        return deviceUnavailable();
    }
    return state_.start();
}

WriteResult MockAudioOutput::submitPcm(PcmView pcm) noexcept {
    if (deviceLost_) {
        return {0, WriteStatus::DeviceUnavailable};
    }
    if (const auto status = state_.validateWrite(pcm); status != WriteStatus::Ok) {
        return {0, status};
    }
    if (pcm.frameCount == 0) {
        return {};
    }
    // 脚本与捕获容量共同限制接收前缀；只复制已接收帧，不保存调用方指针。
    // Bound the accepted prefix by the script and capacity; copy it without retaining PCM pointers.
    const auto scriptedLimit =
        nextLimit_ < writeLimits_.size() ? writeLimits_[nextLimit_++] : pcm.frameCount;
    const auto accepted =
        std::min({pcm.frameCount, scriptedLimit, captureLimit_ - capturedFrames_});
    if (accepted != 0) {
        const auto stride = state_.format().bytesPerFrame();
        const auto offset = capturedFrames_ * stride;
        std::copy_n(pcm.bytes.data(), accepted * stride, capture_.data() + offset);
        capturedFrames_ += accepted;
    }
    return {accepted, accepted < pcm.frameCount ? WriteStatus::WouldBlock : WriteStatus::Ok};
}

Status MockAudioOutput::pause() { return state_.pause(); }

Status MockAudioOutput::stop() {
    auto result = state_.stop();
    if (result) {
        resetCapture();
    }
    return result;
}

void MockAudioOutput::close() noexcept {
    state_.close();
    activeDeviceId_.clear();
    deviceLost_ = false;
    capture_.clear();
    resetCapture();
}

Status MockAudioOutput::setVolume(float linearGain) {
    return detail::OutputState::validateVolume(linearGain);
}

void MockAudioOutput::setDevices(DeviceList devices) {
    devices_ = std::move(devices);
    if (state_.isOpen() && std::ranges::find(devices_, activeDeviceId_,
                                             &OutputDeviceView::deviceId) == devices_.end()) {
        // 丢失状态保持到 close，防止设备重现后未经重开就恢复输出。
        // Latch device loss until close so reappearance cannot resume the old route by itself.
        deviceLost_ = true;
    }
}

std::size_t MockAudioOutput::advanceFrames(std::size_t frames) noexcept {
    if (!state_.isRunning() || deviceLost_) {
        return 0;
    }
    // 最多推进到已接收的帧数；捕获历史仍保留供测试断言。
    // Advance only through accepted frames; preserve capture history for test assertions.
    const auto consumed  = std::min(frames, capturedFrames_ - renderedFrames_);
    renderedFrames_     += consumed;
    return consumed;
}

std::span<const std::byte> MockAudioOutput::capturedBytes() const noexcept {
    return {capture_.data(), capturedFrames_ * state_.format().bytesPerFrame()};
}

void MockAudioOutput::resetCapture() noexcept {
    nextLimit_      = 0;
    capturedFrames_ = 0;
    renderedFrames_ = 0;
}

}  // namespace toneferry::core::audio::test
