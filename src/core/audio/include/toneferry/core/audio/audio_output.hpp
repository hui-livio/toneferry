#ifndef TONEFERRY_CORE_AUDIO_AUDIO_OUTPUT_HPP
#define TONEFERRY_CORE_AUDIO_AUDIO_OUTPUT_HPP

#include "toneferry/core/domain/service_error.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace toneferry::core::audio {

/// 无载荷的控制操作结果。 / Result of a control operation without a payload.
using Status = domain::Result<void>;

/// 当前支持的声道布局。 / Currently supported channel layouts.
enum class ChannelLayout : std::uint8_t { Mono, Stereo };
/// 原生字节序的 S16 或 F32 样本。 / Native-endian S16 or F32 samples.
enum class SampleType : std::uint8_t { Signed16, Float32 };

/// 交错 PCM 的协商格式，采样率单位为 Hz。
/// Negotiated interleaved PCM format, with sample rate in Hz.
struct PcmFormat {
    std::uint32_t sampleRate = 0;
    ChannelLayout layout     = ChannelLayout::Stereo;
    SampleType    sampleType = SampleType::Float32;

    /// 一帧包含所有声道各一个样本；未知布局或样本类型返回 0。
    /// One frame contains one sample per channel; unknown layouts or sample types yield zero.
    [[nodiscard]] constexpr std::size_t bytesPerFrame() const noexcept {
        std::size_t channels = 0;
        switch (layout) {
        case ChannelLayout::Mono:
            channels = 1;
            break;
        case ChannelLayout::Stereo:
            channels = 2;
            break;
        }
        switch (sampleType) {
        case SampleType::Signed16:
            return channels * 2;
        case SampleType::Float32:
            return channels * 4;
        }
        return 0;
    }

    bool operator==(const PcmFormat&) const = default;
};

/// 仅在提交调用期间有效的只读借用视图，长度必须与完整帧数匹配。
/// Borrowed read-only view valid only during submission; byte length must match whole frames.
struct PcmView {
    std::span<const std::byte> bytes;
    std::size_t                frameCount = 0;
};

/// 打开默认设备，或指定固定设备。 / Open the system default or a fixed device.
enum class DeviceRouteMode : std::uint8_t { FollowSystemDefault, Fixed };

/// 打开输出时的选路请求；仅 Fixed 模式使用 deviceId。
/// Routing request used on open; only Fixed mode uses deviceId.
struct DeviceSelection {
    DeviceRouteMode mode = DeviceRouteMode::FollowSystemDefault;
    std::string     deviceId;
};

/// 适配器返回的设备快照，ID 用于选路，名称用于显示。
/// Device snapshot from the adapter; the ID is for routing and the name is for display.
struct OutputDeviceView {
    std::string deviceId;
    std::string displayName;
    bool        isSystemDefault = false;
};

using DeviceList     = std::vector<OutputDeviceView>;
using OptionalDevice = std::optional<OutputDeviceView>;

/// 后端的消费位置与排队延迟快照。 / Snapshot of backend consumption and queue latency.
struct OutputTiming {
    /// 后端已消费的帧数。 / Frames already consumed by the backend.
    std::uint64_t renderedFrames = 0;
    /// 已接收但未消费的帧数。 / Frames accepted but not yet consumed.
    std::uint64_t queuedFrames = 0;
    /// 估计输出延迟，单位为毫秒。 / Estimated output latency in milliseconds.
    std::uint32_t latencyMs = 0;
    /// 消费位置是否精确而非估算。 / Whether consumption is exact rather than estimated.
    bool precise = false;
};

/// 写入结果；WouldBlock 可伴随部分或零帧接收。
/// Write outcome; WouldBlock may accompany partial or zero acceptance.
enum class WriteStatus : std::uint8_t {
    Ok,
    WouldBlock,
    InvalidState,
    InvalidArgument,
    DeviceUnavailable,
    Failed,
};

/// 已接收帧数表示输入的前缀；调用方只在可重试时重送剩余尾部。
/// Accepted frames are a prefix of the input; retry only the remaining tail when appropriate.
struct WriteResult {
    std::size_t acceptedFrames = 0;
    WriteStatus status         = WriteStatus::Ok;
};

/// 音频输出边界；控制和写入均由所属音频执行域串行调用。
/// Audio output boundary: the owning audio execution domain serializes control and writes.
class IAudioOutput {
public:
    virtual ~IAudioOutput() = default;
    /// 获取当前可选设备快照。 / Returns a snapshot of available devices.
    [[nodiscard]] virtual DeviceList enumerateDevices() const = 0;
    /// 查询当前默认设备；没有默认设备时返回空值。
    /// Returns the current default device, or empty if there is none.
    [[nodiscard]] virtual OptionalDevice defaultDevice() const = 0;
    /// 打开指定路由并返回实际协商的 PCM 格式；固定设备不可用时不回退。
    /// Opens the requested route and returns the actual PCM format; never falls back from Fixed.
    [[nodiscard]] virtual domain::Result<PcmFormat> open(DeviceSelection selection,
                                                         PcmFormat       requested) = 0;
    /// 查询已打开输出的时钟；不会推进消费。
    /// Samples timing for the open output without advancing consumption.
    [[nodiscard]] virtual domain::Result<OutputTiming> queryTiming() const = 0;
    /// 启动已打开的输出或从暂停恢复。 / Starts an open output or resumes from pause.
    [[nodiscard]] virtual Status start() = 0;
    /// 仅接收完整帧，返回前复制或消费已接收的字节。
    /// Accepts only whole frames and copies or consumes accepted bytes before returning.
    /// 不保留调用方的视图，不等待设备，也不分配内存。
    /// Must not retain the caller's view, block on the device, or allocate.
    [[nodiscard]] virtual WriteResult submitPcm(PcmView pcm) noexcept = 0;
    /// 暂停消费并保留待播帧。 / Pauses consumption while retaining queued frames.
    [[nodiscard]] virtual Status pause() = 0;
    /// 停止并丢弃待播帧，保留已打开的输出以便再次启动。
    /// Stops and discards queued frames, leaving the output open for a later start.
    [[nodiscard]] virtual Status stop() = 0;
    /// 关闭输出；调用方须先停止提交并清理在途写入。
    /// Closes the output; the caller must first quiesce submissions and in-flight writes.
    virtual void close() noexcept = 0;
    /// 设置 0 到 1 之间的有限线性增益。
    /// Sets a finite linear gain in the inclusive range [0, 1].
    [[nodiscard]] virtual Status setVolume(float linearGain) = 0;
};

/// 显式创建无声输出，供无设备开发使用；不用于设备丢失时的自动降级。
/// Creates a silent backend for headless development, not an automatic device-loss fallback.
[[nodiscard]] std::unique_ptr<IAudioOutput> makeNullAudioOutput();

}  // namespace toneferry::core::audio

#endif  // TONEFERRY_CORE_AUDIO_AUDIO_OUTPUT_HPP
