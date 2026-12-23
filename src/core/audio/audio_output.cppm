export module ToneFerry.Core.Audio:AudioOutput;

import std;
import ToneFerry.Core.Domain;

export namespace tone_ferry::core::audio
{

/**
 * @brief Result of a control operation without a payload.
 * zh_CN: 无载荷的控制操作结果。
 */
using Status = domain::Result<void>;

/**
 * @brief Currently supported channel layouts.
 * zh_CN: 当前支持的声道布局。
 */
enum class ChannelLayout : std::uint8_t
{
    Mono,
    Stereo
};
/**
 * @brief Native-endian S16 or F32 samples.
 * zh_CN: 原生字节序的 S16 或 F32 样本。
 */
enum class SampleType : std::uint8_t
{
    Signed16,
    Float32
};

/**
 * @brief Negotiated interleaved PCM format, with sample rate in Hz.
 * zh_CN: 交错 PCM 的协商格式，采样率单位为 Hz。
 */
struct PcmFormat
{
    std::uint32_t sampleRate_ = 0;
    ChannelLayout layout_     = ChannelLayout::Stereo;
    SampleType    sampleType_ = SampleType::Float32;

    /**
     * @brief Returns the bytes per complete PCM frame.
     * zh_CN: 一帧包含所有声道各一个样本；未知布局或样本类型返回 0。
     */
    [[nodiscard]] constexpr std::size_t bytes_per_frame() const noexcept
    {
        std::size_t channels = 0;
        switch (layout_)
        {
        case ChannelLayout::Mono:
            channels = 1;
            break;
        case ChannelLayout::Stereo:
            channels = 2;
            break;
        }
        switch (sampleType_)
        {
        case SampleType::Signed16:
            return channels * 2;
        case SampleType::Float32:
            return channels * 4;
        }
        return 0;
    }

    bool operator==(const PcmFormat&) const = default;
};

/** Number of complete output frames contained in the interval, rounding toward the safe prefix. */
[[nodiscard]] constexpr std::uint64_t complete_pcm_frames(std::uint32_t durationMs, std::uint32_t sampleRate) noexcept
{
    return static_cast<std::uint64_t>(durationMs) * sampleRate / 1000;
}

/** Immutable allowance for one bounded preview output, captured after resampling. */
class PreviewFrameWindow
{
public:
    [[nodiscard]] static constexpr std::optional<PreviewFrameWindow>
    from_output(std::uint32_t endMs, std::uint32_t sampleRate, std::uint64_t firstFrame) noexcept
    {
        const auto endFrame = complete_pcm_frames(endMs, sampleRate);
        if (!endMs || !sampleRate || firstFrame > endFrame)
            return std::nullopt;
        return PreviewFrameWindow{endMs, sampleRate, firstFrame};
    }

    [[nodiscard]] constexpr std::uint32_t end_ms() const noexcept
    {
        return endMs_;
    }

    [[nodiscard]] constexpr std::uint32_t sample_rate() const noexcept
    {
        return sampleRate_;
    }

    [[nodiscard]] constexpr std::uint32_t start_position_ms() const noexcept
    {
        /* firstFrame_ * 1000 is bounded by endMs_ * sampleRate_. */
        return static_cast<std::uint32_t>(firstFrame_ * 1000 / sampleRate_);
    }

    [[nodiscard]] constexpr std::uint64_t frame_count() const noexcept
    {
        return complete_pcm_frames(endMs_, sampleRate_) - firstFrame_;
    }

    bool operator==(const PreviewFrameWindow&) const = default;

private:
    constexpr PreviewFrameWindow(std::uint32_t endMs, std::uint32_t rate, std::uint64_t firstFrame) noexcept
        : endMs_(endMs), sampleRate_(rate), firstFrame_(firstFrame)
    {
    }

    std::uint32_t endMs_;
    std::uint32_t sampleRate_;
    std::uint64_t firstFrame_;
};

/**
 * @brief Borrowed read-only view valid only during submission; byte length must match whole frames.
 * zh_CN: 仅在提交调用期间有效的只读借用视图，长度必须与完整帧数匹配。
 */
struct PcmView
{
    std::span<const std::byte> bytes_;
    std::size_t                frameCount_ = 0;
};

/**
 * @brief Open the system default or a fixed device.
 * zh_CN: 打开默认设备，或指定固定设备。
 */
enum class DeviceRouteMode : std::uint8_t
{
    FollowSystemDefault,
    Fixed
};

/**
 * @brief Selects a device route when opening audio output.
 * zh_CN: 打开输出时的选路请求；仅 Fixed 模式使用 deviceId。
 */
struct DeviceSelection
{
    DeviceRouteMode mode_ = DeviceRouteMode::FollowSystemDefault;
    std::string     deviceId_;
};

/**
 * @brief Describes an output device.
 * zh_CN: 适配器返回的设备快照，ID 用于选路，名称用于显示。
 */
struct OutputDeviceView
{
    std::string deviceId_;
    std::string displayName_;
    bool        isSystemDefault_ = false;
};

using DeviceList     = std::vector<OutputDeviceView>;
using OptionalDevice = std::optional<OutputDeviceView>;

/**
 * @brief Snapshot of backend consumption and queue latency.
 * zh_CN: 后端的消费位置与排队延迟快照。
 */
struct OutputTiming
{
    /**
     * @brief Frames already consumed by the backend.
     * zh_CN: 后端已消费的帧数。
     */
    std::uint64_t renderedFrames_ = 0;
    /**
     * @brief Frames accepted but not yet consumed.
     * zh_CN: 已接收但未消费的帧数。
     */
    std::uint64_t queuedFrames_ = 0;
    /**
     * @brief Estimated output latency in milliseconds.
     * zh_CN: 估计输出延迟，单位为毫秒。
     */
    std::uint32_t latencyMs_ = 0;
    /**
     * @brief Whether consumption is exact rather than estimated.
     * zh_CN: 消费位置是否精确而非估算。
     */
    bool precise_ = false;
};

/**
 * @brief Reports the outcome of an audio write.
 * zh_CN: 写入结果；WouldBlock 可伴随部分或零帧接收。
 */
enum class WriteStatus : std::uint8_t
{
    Ok,
    WouldBlock,
    InvalidState,
    InvalidArgument,
    DeviceUnavailable,
    Failed,
};

/**
 * @brief Records the accepted prefix of an audio write.
 * zh_CN: 已接收帧数表示输入的前缀；调用方只在可重试时重送剩余尾部。
 */
struct WriteResult
{
    std::size_t acceptedFrames_ = 0;
    WriteStatus status_         = WriteStatus::Ok;
};

/**
 * @brief Defines the audio output boundary.
 * zh_CN: 音频输出边界；控制和写入均由所属音频执行域串行调用。
 */
class IAudioOutput
{
public:
    virtual ~IAudioOutput() = default;
    /**
     * @brief Returns a snapshot of available devices.
     * zh_CN: 获取当前可选设备快照。
     */
    [[nodiscard]] virtual DeviceList enumerate_devices() const = 0;
    /**
     * @brief Returns the current default device, or empty if there is none.
     * zh_CN: 查询当前默认设备；没有默认设备时返回空值。
     */
    [[nodiscard]] virtual OptionalDevice default_device() const = 0;

    /** en: Read a published immutable link snapshot from any thread during the adapter lifetime.
     * Null if unsupported, unavailable or ambiguous. Never query hardware or reopen a stream here.
     * zh_CN: 适配器存活期间可跨线程读取已发布的不可变链接快照。不支持、不可用或有歧义时返回空。
     * 此处不查询硬件，也不重开流。 */
    [[nodiscard]] virtual std::shared_ptr<const OutputDeviceView> linked_device() const noexcept
    {
        return {};
    }

    /** en: On the Audio domain, return the owned display name of the successfully opened device, not the
     * current system default. Empty means unavailable or not reported by the backend. No device is opened.
     * zh_CN: 在 Audio 域返回已成功打开设备的自有显示名称，而非系统当前默认设备。空串表示不可用或后端未报告。
     * 此调用不开设备。 */
    [[nodiscard]] virtual std::string opened_device_name() const
    {
        return {};
    }

    /**
     * @brief Opens the requested route and returns the actual PCM format; never falls back from Fixed.
     * zh_CN: 打开指定路由并返回实际协商的 PCM 格式；固定设备不可用时不回退。
     */
    [[nodiscard]] virtual domain::Result<PcmFormat> open(DeviceSelection selection, PcmFormat requested) = 0;
    /**
     * @brief Samples timing for the open output without advancing consumption.
     * zh_CN: 查询已打开输出的时钟；不会推进消费。
     */
    [[nodiscard]] virtual domain::Result<OutputTiming> query_timing() const = 0;
    /**
     * @brief Starts an open output or resumes from pause.
     * zh_CN: 启动已打开的输出或从暂停恢复。
     */
    [[nodiscard]] virtual Status start() = 0;
    /**
     * @brief Submits complete PCM frames without blocking.
     * zh_CN: 仅接收完整帧，返回前复制或消费已接收的字节。
     * zh_CN: 不保留调用方的视图，不等待设备，也不分配内存。
     */
    [[nodiscard]] virtual WriteResult submit_pcm(PcmView pcm) noexcept = 0;
    /**
     * @brief Pauses consumption while retaining queued frames.
     * zh_CN: 暂停消费并保留待播帧。
     */
    [[nodiscard]] virtual Status pause() = 0;
    /**
     * @brief Stops and discards queued frames, leaving the output open for a later start.
     * zh_CN: 停止并丢弃待播帧，保留已打开的输出以便再次启动。
     */
    [[nodiscard]] virtual Status stop() = 0;
    /**
     * @brief Closes the output; the caller must first quiesce submissions and in-flight writes.
     * zh_CN: 关闭输出；调用方须先停止提交并清理在途写入。
     */
    virtual void close() noexcept = 0;
    /**
     * @brief Sets a finite linear gain in the inclusive range [0, 1].
     * zh_CN: 设置 0 到 1 之间的有限线性增益。
     */
    [[nodiscard]] virtual Status set_volume(float linearGain) = 0;
};

/**
 * @brief Creates an explicit silent output backend.
 * zh_CN: 显式创建无声输出，供无设备开发使用；不用于设备丢失时的自动降级。
 */
[[nodiscard]] std::unique_ptr<IAudioOutput> make_null_audio_output();

} /* namespace tone_ferry::core::audio */
