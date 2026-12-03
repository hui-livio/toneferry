#pragma once

#include "toneferry/core/audio/audio_clock.hpp"
#include "toneferry/core/domain/identity.hpp"
#include "toneferry/core/domain/operation_context.hpp"
#include "toneferry/core/domain/service_error.hpp"

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <utility>
#include <variant>

namespace toneferry::core::application {

enum class PlaybackState : std::uint8_t {
    Idle,
    Resolving,
    Buffering,
    Playing,
    Paused,
    Seeking,
    Switching,
    Ended,
    Failed,
    Stopped,
};

enum class PlaybackIntent : std::uint8_t { Play, Pause };

/**
 * @brief Minimal playback identity for a queue item; temporary URLs and platform handles stay out.
 * zh_CN: 当前队列项的最小播放身份；临时地址和平台句柄不进入该值对象。
 */
struct PlaybackItem {
    domain::QueueItemId          queueItem;
    domain::TrackId              track;
    std::optional<std::uint32_t> durationMs;

    bool operator==(const PlaybackItem&) const = default;
};

/**
 * @brief Immutable value snapshot consumed by UI, MPRIS, and diagnostics.
 * zh_CN: UI、MPRIS 和诊断读取的不可变值快照。
 */
struct PlaybackSnapshot {
    domain::AggregateRevision                revision  = 0;
    std::optional<domain::OperationId>       operation = std::nullopt;
    std::optional<domain::PlaybackSessionId> session;
    domain::PlaybackGeneration               generation = 0;
    PlaybackState                            state      = PlaybackState::Idle;
    PlaybackIntent                           intent     = PlaybackIntent::Pause;
    std::optional<domain::QueueItemId>       currentItem;
    std::optional<domain::TrackId>           track;
    std::optional<domain::SourceId>          source;
    std::uint32_t                            positionMs = 0;
    std::optional<std::uint32_t>             durationMs;
    std::uint32_t                            bufferedMs       = 0;
    float                                    volume           = 1.0F;
    bool                                     muted            = false;
    bool                                     pipelineRetained = false;
    bool                                     canPlay          = false;
    bool                                     canSeek          = false;
    bool                                     canGoNext        = false;
    bool                                     canGoPrevious    = false;
    bool                                     userInitiated    = false;
    std::optional<domain::ServiceError>      error;

    [[nodiscard]] static constexpr PlaybackSnapshot idle() noexcept { return {}; }
};

struct LoadCommand {
    PlaybackItem item;
    bool         playImmediately = false;
};
struct PlayCommand {};
struct PauseCommand {};
struct ResumeCommand {};
struct StopCommand {};
struct SeekCommand {
    std::uint32_t positionMs = 0;
};

using PlayerCommand = std::variant<LoadCommand, PlayCommand, PauseCommand, ResumeCommand, StopCommand, SeekCommand>;

struct PlaybackEventContext {
    std::optional<domain::OperationId> operation = std::nullopt;
    domain::PlaybackSessionId          session;
    domain::PlaybackGeneration         generation = 0;
    domain::CancellationView           cancellation;
    domain::SteadyTimePoint            deadline = domain::SteadyTimePoint::max();
};
struct ResolutionStarted {
    PlaybackEventContext context;
};
struct BufferingStarted {
    PlaybackEventContext context;
};
/**
 * @brief Marks the start of an output interval on the audio domain's monotonic clock.
 * zh_CN: 必须在音频端记录实际起播时刻；事件在播放器队列中的等待时间不改变它。
 */
struct PlaybackStarted {
    PlaybackEventContext    context;
    domain::SteadyTimePoint startedAt;

    PlaybackStarted(PlaybackEventContext eventContext, domain::SteadyTimePoint outputStartedAt)
        : context(std::move(eventContext)), startedAt(outputStartedAt) {}
};
struct PlaybackPaused {
    PlaybackEventContext context;
    bool                 pipelineRetained = true;
};
struct PlaybackStopped {
    PlaybackEventContext context;
};
struct PlaybackEnded {
    PlaybackEventContext context;
};
struct PlaybackFailed {
    PlaybackEventContext context;
    domain::ServiceError error;
};

/**
 * @brief Carries a completed clock observation from the audio domain. No device access on the player thread.
 * zh_CN: 音频域交付带采样时刻的只读快照，播放服务只投影可听位置，不查询设备或重算帧数。
 */
struct PlaybackClockUpdated {
    PlaybackEventContext      context;
    audio::AudioClockSnapshot clock;
};

using PlayerEvent = std::variant<ResolutionStarted, BufferingStarted, PlaybackStarted, PlaybackPaused, PlaybackStopped,
                                 PlaybackEnded, PlaybackFailed, PlaybackClockUpdated>;

/**
 * @brief A player failure carries both the stable error and the snapshot observed before rejection.
 * zh_CN: 播放命令失败时同时返回稳定错误和失败前的当前快照。
 */
struct PlayerError {
    domain::ServiceError error;
    PlaybackSnapshot     snapshot;
};

using PlayerResult = std::expected<PlaybackSnapshot, PlayerError>;

/**
 * @brief Minimal single-item playback state service; asynchronous audio results return as PlayerEvent values.
 * zh_CN: 单曲播放阶段的最小状态服务；异步音频结果通过 PlayerEvent 回送。
 */
class PlayerService {
public:
    using Clock     = std::function<domain::SteadyTimePoint()>;
    PlayerService() = default;
    /**
     * @brief Use the same monotonic time base as the audio samples; an empty clock is invalid.
     * zh_CN: 默认使用进程单调时钟；测试可注入同一时间基准验证迟到采样和超时。
     */
    explicit PlayerService(Clock clock);

    [[nodiscard]] PlaybackSnapshot snapshot() const noexcept { return snapshot_; }
    [[nodiscard]] PlaybackEventContext eventContext() const noexcept;
    [[nodiscard]] PlayerResult handle(const PlayerCommand& command);
    [[nodiscard]] PlayerResult handle(const PlayerEvent& event);

private:
    [[nodiscard]] PlayerResult resumeRetainedPipeline();
    void beginPlaying(domain::SteadyTimePoint at) noexcept;
    void refreshCapabilities() noexcept;
    void commitChange() noexcept;

    Clock                       clock_            = domain::SteadyTimePoint::clock::now;
    domain::SteadyTimePoint     clockSampleFloor_ = domain::SteadyTimePoint::min();
    PlaybackSnapshot            snapshot_         = PlaybackSnapshot::idle();
    std::optional<PlaybackItem> item_;
    domain::CancellationToken   operationCancellation_;
    domain::SteadyTimePoint     operationDeadline_ = domain::SteadyTimePoint::max();
};

}  // namespace toneferry::core::application
