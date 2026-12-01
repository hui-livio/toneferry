#ifndef TONEFERRY_TESTS_SUPPORT_MOCK_AUDIO_OUTPUT_HPP
#define TONEFERRY_TESTS_SUPPORT_MOCK_AUDIO_OUTPUT_HPP

#include "output_state.hpp"

#include <string_view>

namespace toneferry::core::audio::test {

/// 确定性测试替身，支持有界捕获、脚本化写入限制和手动推进时钟。
/// Deterministic fake with bounded capture, scripted write limits, and an explicit clock.
class MockAudioOutput final : public IAudioOutput {
public:
    /// captureLimit 限制自打开或停止以来捕获的总帧数；脚本耗尽后只受容量限制。
    /// captureLimit bounds total frames since open or stop; capacity alone applies after the
    /// script.
    MockAudioOutput(std::size_t captureLimit, std::vector<std::size_t> writeLimits,
                    DeviceList devices = {
                        {"mock-default", "Mock output", true}
    });

    [[nodiscard]] DeviceList enumerateDevices() const override;
    [[nodiscard]] OptionalDevice defaultDevice() const override;
    [[nodiscard]] domain::Result<PcmFormat> open(DeviceSelection selection,
                                                 PcmFormat       requested) override;
    [[nodiscard]] domain::Result<OutputTiming> queryTiming() const override;
    [[nodiscard]] Status start() override;
    [[nodiscard]] WriteResult submitPcm(PcmView pcm) noexcept override;
    [[nodiscard]] Status pause() override;
    [[nodiscard]] Status stop() override;
    void close() noexcept override;
    [[nodiscard]] Status setVolume(float linearGain) override;

    /// 替换模拟设备列表；活动设备消失后不能自动切换，须关闭并重开。
    /// Replaces the device list; losing the active device requires a close and reopen.
    void setDevices(DeviceList devices);
    /// 仅消费运行中且设备仍可用时的待播帧；不会用静音补足短队列。
    /// Consumes queued frames only while running and connected; never pads a short queue.
    std::size_t advanceFrames(std::size_t frames) noexcept;
    /// 借用已接收的全部 PCM（包含已消费帧）；重置或销毁后不可继续使用。
    /// Borrows accepted PCM, including rendered frames; do not retain it across reset or
    /// destruction.
    [[nodiscard]] std::span<const std::byte> capturedBytes() const noexcept;
    /// 借用本次打开的设备 ID，即使设备断开也保留到 close。
    /// Borrows the opened device ID, retained after loss until close.
    [[nodiscard]] std::string_view activeDeviceId() const noexcept { return activeDeviceId_; }

private:
    void resetCapture() noexcept;

    detail::OutputState      state_;
    std::size_t              captureLimit_;
    std::vector<std::size_t> writeLimits_;
    DeviceList               devices_;
    std::vector<std::byte>   capture_;
    std::string              activeDeviceId_;
    bool                     deviceLost_     = false;
    std::size_t              nextLimit_      = 0;
    std::size_t              capturedFrames_ = 0;
    std::size_t              renderedFrames_ = 0;
};

}  // namespace toneferry::core::audio::test

#endif  // TONEFERRY_TESTS_SUPPORT_MOCK_AUDIO_OUTPUT_HPP
