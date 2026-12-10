export module ToneFerry.Test.MockAudioOutput;

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Audio.Detail.OutputState;
import ToneFerry.Core.Domain;

export namespace tone_ferry::core::audio::test
{

/**
 * @brief Deterministic fake with bounded capture, scripted write limits, and an explicit clock.
 * zh_CN: 确定性测试替身，支持有界捕获、脚本化写入限制和手动推进时钟。
 */
class MockAudioOutput final : public IAudioOutput
{
public:
    /**
     * @brief Creates a deterministic mock audio output.
     * zh_CN: captureLimit 限制自打开或停止以来捕获的总帧数；脚本耗尽后只受容量限制。
     */
    MockAudioOutput(std::size_t captureLimit, std::vector<std::size_t> writeLimits,
                    DeviceList devices = {
                        {"mock-default", "Mock output", true}
    });

    [[nodiscard]] DeviceList enumerate_devices() const override;
    [[nodiscard]] OptionalDevice default_device() const override;
    [[nodiscard]] domain::Result<PcmFormat> open(DeviceSelection selection, PcmFormat requested) override;
    [[nodiscard]] domain::Result<OutputTiming> query_timing() const override;
    [[nodiscard]] Status start() override;
    [[nodiscard]] WriteResult submit_pcm(PcmView pcm) noexcept override;
    [[nodiscard]] Status pause() override;
    [[nodiscard]] Status stop() override;
    void close() noexcept override;
    [[nodiscard]] Status set_volume(float linearGain) override;

    /**
     * @brief Replaces the mock device list.
     * zh_CN: 替换模拟设备列表；活动设备消失后不能自动切换，须关闭并重开。
     */
    void set_devices(DeviceList devices);
    /**
     * @brief Consumes queued frames without inserting silence.
     * zh_CN: 仅消费运行中且设备仍可用时的待播帧；不会用静音补足短队列。
     */
    std::size_t advance_frames(std::size_t frames) noexcept;
    /**
     * @brief Borrows all PCM frames accepted by the mock.
     * zh_CN: 借用已接收的全部 PCM（包含已消费帧）；重置或销毁后不可继续使用。
     */
    [[nodiscard]] std::span<const std::byte> captured_bytes() const noexcept;

    /**
     * @brief Borrows the ID of the opened mock device.
     * zh_CN: 借用本次打开的设备 ID，即使设备断开也保留到 close。
     */
    [[nodiscard]] std::string_view active_device_id() const noexcept
    {
        return activeDeviceId_;
    }

private:
    void reset_capture() noexcept;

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

} /* namespace tone_ferry::core::audio::test */
