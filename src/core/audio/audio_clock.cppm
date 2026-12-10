export module ToneFerry.Core.Audio:AudioClock;

import std;
import :AudioOutput;
import ToneFerry.Core.Domain;

export namespace tone_ferry::core::audio
{

/**
 * @brief A timing observation from one output generation, not a count of decoded PCM.
 * zh_CN: acceptedFrames 是同一输出代次截至采样时累计实际接收的帧数，不含环形缓冲中的帧。
 */
struct AudioClockSample
{
    domain::PlaybackSessionId  session_;
    domain::PlaybackGeneration generation_;
    std::uint64_t              acceptedFrames_;
    OutputTiming               timing_;
    domain::SteadyTimePoint    sampledAt_;
};

/**
 * @brief Audible media position and the backend observation used to derive it.
 * zh_CN: positionMs 在同一代次不倒退；使用延迟估计或保持上次位置时 precise 为 false。
 */
struct AudioClockSnapshot
{
    domain::PlaybackSessionId  session_;
    domain::PlaybackGeneration generation_;
    std::uint64_t              renderedFrames_ = 0;
    std::uint64_t              queuedFrames_   = 0;
    std::uint32_t              sampleRate_;
    std::uint32_t              positionMs_;
    std::uint32_t confirmedPositionMs_ = 0; /* Media anchor plus device-confirmed frames, never a latency estimate. */
    std::uint32_t latencyMs_           = 0;
    bool          precise_             = false;
    bool          exactFrameCount_     = false; /* This observation used the backend's exact consumed-frame count. */
    domain::SteadyTimePoint sampledAt_;
    /* This sample's audible position before holding the display; never below confirmedPositionMs. */
    std::uint32_t sampledPositionMs_ = exactFrameCount_ ? confirmedPositionMs_ : positionMs_;
    /* The last exact device count survives an estimated sample, even if the earlier snapshot was not delivered. */
    std::uint64_t lastExactFrames_ = 0;

    [[nodiscard]] std::uint64_t confirmed_frame_count() const noexcept
    {
        return exactFrameCount_ ? renderedFrames_ : lastExactFrames_;
    }

    /** Restart from the last observation, not from a higher historical display estimate. */
    [[nodiscard]] std::uint32_t restart_position_ms() const noexcept
    {
        return sampledPositionMs_;
    }

    bool operator==(const AudioClockSnapshot&) const = default;
};

/**
 * @brief Frame-driven clock owned and called serially by the audio execution domain.
 * zh_CN: 新输出代次使用新时钟；本代帧计数从零开始，起点为起播、seek 或设备重建的媒体位置。
 */
class AudioClock final
{
public:
    /**
     * @brief Start frozen at the media anchor. A zero negotiated sample rate throws invalid_argument.
     * zh_CN: 使用协商后的采样率，时间戳只用于判定先后顺序，不按墙钟推进位置。
     */
    AudioClock(domain::PlaybackSessionId session, domain::PlaybackGeneration generation, std::uint32_t sampleRate,
               std::uint32_t startPositionMs, domain::SteadyTimePoint createdAt);
    /**
     * @brief Freeze on pause/buffering or resume sampling. Ignore out-of-order transitions.
     * zh_CN: 首次起播给零帧锚点标记实际起播时刻；后续暂停或恢复保留最后快照，只接受晚于控制的采样。
     */
    [[nodiscard]] bool set_running(bool running, domain::SteadyTimePoint at) noexcept;
    /**
     * @brief Apply a consistent, newer sample for the active generation; rejection leaves the clock unchanged.
     * zh_CN: 精确时直接使用后端消费帧；不精确时按实际接收帧减估计延迟，且不计入已知排队帧。
     */
    [[nodiscard]] bool observe(const AudioClockSample& sample) noexcept;

    [[nodiscard]] AudioClockSnapshot snapshot() const noexcept
    {
        return snapshot_;
    }

private:
    enum class Phase
    {
        BeforeStart,
        Running,
        Frozen
    };
    std::uint32_t           startPositionMs_;
    AudioClockSnapshot      snapshot_;
    domain::SteadyTimePoint lastControl_;
    std::uint64_t           acceptedFrames_ = 0;
    Phase                   phase_          = Phase::BeforeStart;
};

} /* namespace tone_ferry::core::audio */
