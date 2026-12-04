#pragma once

#include "toneferry/core/audio/audio_clock.hpp"
#include "toneferry/core/domain/media_variant.hpp"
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
 * @brief Host-resolved source binding; seek capability does not follow from knowing the duration.
 * zh_CN: 已解析的来源标识和定位能力，不携带 URL、凭证或文件句柄。
 */
struct PlaybackSource {
    domain::SourceId id;
    bool             seekable = false;

    domain::MediaEdition edition{};
    domain::MediaQuality quality = domain::MediaQuality::Unknown;

    [[nodiscard]] bool sameMedia(const PlaybackSource& other) const noexcept {
        return id == other.id && edition == other.edition;
    }

    bool operator==(const PlaybackSource&) const = default;
};

enum class SwitchStartMode : std::uint8_t { FromStart, FromCurrentPosition };

using SourceSwitchPermit = domain::StrongId<struct SourceSwitchPermitTag, domain::Uuid>;
using RestoreRequestId   = domain::StrongId<struct RestoreRequestTag, domain::Uuid>;
using PauseRequestId     = domain::StrongId<struct PauseRequestIdTag, domain::AggregateRevision>;
using ResumeEpoch        = domain::StrongId<struct ResumeEpochTag, domain::AggregateRevision>;

struct VerifiedSourceSwitch {
    PlaybackSource          source;
    SourceSwitchPermit      permit; /* Issued by PlayerService only after it accepts SourceSwitchPrepared. */
    domain::SteadyTimePoint issuedAt;
};

/**
 * @brief Only a pending candidate, never the committed source of the playback snapshot.
 * zh_CN: targetPositionMs 为命令处理时冻结的媒体目标；verified 仅由宿主的换源校验事件填入。
 */
struct PendingSourceSwitch {
    domain::SourceId                    target;
    SwitchStartMode                     mode;
    std::uint32_t                       targetPositionMs;
    std::optional<VerifiedSourceSwitch> verified     = std::nullopt;
    std::optional<domain::VariantId>    exactVariant = std::nullopt;
};

/**
 * @brief Minimal playback identity for a queue item; temporary URLs and platform handles stay out.
 * zh_CN: 当前队列项的最小播放身份；临时地址和平台句柄不进入该值对象。
 */
struct PlaybackItem {
    domain::QueueItemId           queueItem;
    domain::TrackId               track;
    std::optional<std::uint32_t>  durationMs;
    std::optional<PlaybackSource> source = std::nullopt;

    bool operator==(const PlaybackItem&) const = default;
};

/** Only stable identity and a nonzero offset. No stored playback grant, seek capability or quality claim. */
struct SavedPlaybackPosition {
    domain::QueueItemId  item;
    domain::TrackId      track;
    domain::SourceId     source;
    domain::MediaEdition edition;
    std::uint32_t        positionMs;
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
    std::optional<PlaybackSource> activeBinding = std::nullopt; /* Last verified start/end, not a menu selection. */
    std::optional<PendingSourceSwitch> pendingSourceSwitch = std::nullopt;
    /* One physical pause in flight, independent of the latest play/pause intent. */
    std::optional<PauseRequestId> pendingPauseRequest = std::nullopt;
    ResumeEpoch   resumeEpoch{0}; /* Forward with same-generation play/resume controls to the audio owner. */
    std::uint32_t positionMs = 0;
    std::optional<std::uint32_t> durationMs;
    bool                         durationMeasured = false; /* True only for a verified end of the bound source. */
    std::uint32_t                bufferedMs       = 0;
    float                        volume           = 1.0F;
    bool                         muted            = false;
    bool                         pipelineRetained = false;
    bool atConfirmedEnd = false; /* EOF of the committed binding; staging a candidate does not change it. */
    bool canPlay        = false;
    bool canSeek        = false;
    bool canGoNext      = false;
    bool canGoPrevious  = false;
    bool userInitiated  = false;
    std::optional<domain::ServiceError> error;

    [[nodiscard]] static constexpr PlaybackSnapshot idle() noexcept { return {}; }
};

struct LoadCommand {
    PlaybackItem                     item;
    bool                             playImmediately = false;
    std::optional<domain::VariantId> exactVariant =
        std::nullopt; /* Requested full variant; the catalog hint may be incomplete. */
};
/** Startup only: restore the current queue item into released Paused, without opening or authorizing media. */
struct RestoreItemCommand {
    PlaybackItem                         item;
    std::optional<SavedPlaybackPosition> checkpoint = std::nullopt;
};
struct PlayCommand {};
struct PauseCommand {};
struct ResumeCommand {};
struct StopCommand {};
struct SeekCommand {
    std::uint32_t positionMs = 0;
    /* A slider may be released after the user has moved to a different queue item. */
    std::optional<domain::QueueItemId> expectedItem = std::nullopt;
};
/**
 * @brief Relative UI seek in signed milliseconds.
 * zh_CN: 按命令处理时的位置计算，不套用 MPRIS 的越界切歌规则。
 */
struct SeekByCommand {
    std::int64_t offsetMs;
};
/**
 * @brief Select a candidate for this queue item, explicitly choosing restart or verified continuation.
 * zh_CN: 不能省略起播模式；候选须经验证，并持凭据确认实际起点或续播目标的真实曲尾。
 */
struct SwitchSourceCommand {
    domain::QueueItemId expectedItem;
    domain::SourceId    target;
    SwitchStartMode     mode;

    std::optional<domain::VariantId> exactVariant;

    SwitchSourceCommand(domain::QueueItemId item, domain::SourceId source, SwitchStartMode startMode,
                        std::optional<domain::VariantId> exact = std::nullopt)
        : expectedItem(item), target(source), mode(startMode), exactVariant(exact) {}
};

using PlayerCommand = std::variant<LoadCommand, PlayCommand, PauseCommand, ResumeCommand, StopCommand, SeekCommand,
                                   SeekByCommand, SwitchSourceCommand, RestoreItemCommand>;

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
/** Host verified this edition for this attempt; not yet the audible binding. */
struct SourceResolved {
    PlaybackEventContext context;
    PlaybackSource       source;
};
struct BufferingStarted {
    PlaybackEventContext context;
};
/* The audio runtime can now execute output controls, even if the first frame/clock anchor is not ready yet. */
struct OutputControlReady {
    PlaybackEventContext context;
};
/**
 * @brief Trusted resolver/decoder evidence for the candidate before it is allowed to output PCM.
 * zh_CN: startPositionMs 在当前曲目的媒体时间轴上。timelineAligned 表示宿主已验证续播对齐，
 * 不能仅凭同名曲目、相同时间数字或插件自报结果设为 true。
 */
struct SourceSwitchPrepared {
    PlaybackEventContext context;
    domain::TrackId      track;
    PlaybackSource       source;
    std::uint32_t        startPositionMs;
    bool                 timelineAligned = false;
    /* Host verified that any unversioned legacy endpoints in this handoff are complete single assets.
     * Never inferred from time alignment, a quality label or a missing provider field. */
    bool legacyWholeAssetsVerified = false;
};

/** Input to the audio owner after reauthorization. Copy the request ID at dispatch, never at receipt delivery. */
struct RestoreSeekTarget {
    PlaybackSource   source;
    std::uint32_t    positionMs;
    RestoreRequestId request;
};

/* The decoder confirmed this target on the bound source, not just a successful reopen. */
struct SeekLanding {
    std::uint32_t                   targetPositionMs;
    std::optional<RestoreRequestId> restoreRequest = std::nullopt;
    bool operator==(const SeekLanding&) const      = default;
};
using PlaybackStartEvidence = std::variant<std::monostate, SeekLanding, SourceSwitchPermit>;

/* Correlates a drain with an output start; never substitutes for validation of PlaybackStarted. */
struct OutputStartRef {
    domain::SteadyTimePoint                  startedAt;
    PlaybackStartEvidence                    evidence;
    ResumeEpoch                              observedResume{0};
    std::optional<audio::PreviewFrameWindow> previewWindow = std::nullopt;
    bool operator==(const OutputStartRef&) const           = default;
};

/**
 * @brief Reports the output start time and the actual media position used to anchor this generation's AudioClock.
 * zh_CN: startedAt 和实际起点在音频端记录。显式 seek 回报定位结果；换源须持准许起播的凭据，不能在投递时补填。
 */
struct PlaybackStarted {
    PlaybackEventContext          context;
    domain::SteadyTimePoint       startedAt;
    std::uint32_t                 startPositionMs;
    std::optional<PlaybackSource> source; /* Actual binding; required for explicit seeks and switches. */
    PlaybackStartEvidence         evidence;
    ResumeEpoch observedResume; /* Last resume received by the audio owner at physical start; zero if none. */
    /* Copy the output pump's original window for a bounded preview, even if startPositionMs rounds to zero. */
    std::optional<audio::PreviewFrameWindow> previewWindow = std::nullopt;

    PlaybackStarted(PlaybackEventContext eventContext, domain::SteadyTimePoint outputStartedAt,
                    std::uint32_t mediaStartMs, std::optional<PlaybackSource> outputSource = std::nullopt,
                    PlaybackStartEvidence startEvidence = {}, ResumeEpoch audioResume = ResumeEpoch{0})
        : context(std::move(eventContext)), startedAt(outputStartedAt), startPositionMs(mediaStartMs),
          source(std::move(outputSource)), evidence(std::move(startEvidence)), observedResume(audioResume) {}

    [[nodiscard]] OutputStartRef reference() const noexcept {
        return {startedAt, evidence, observedResume, previewWindow};
    }
};

/* Capture both fields when the device interrupts output; redelivery must not refresh either of them. */
struct DeviceInterruption {
    std::uint64_t sequence;       /* Increasing within this generation. */
    ResumeEpoch   observedResume; /* Last resume received by the audio owner when the interruption occurred. */
};
struct PlaybackStopped {
    PlaybackEventContext context;
};
struct SwitchDrainConfirmation {
    SourceSwitchPermit      permit;
    domain::SteadyTimePoint confirmedAt; /* Captured by the host after authorization, not on delivery. */
};
/**
 * @brief The decoder verified the requested position is physical EOF and all delayed output is drained.
 * zh_CN: targetPositionMs 是原定位目标，endPositionMs 是实测曲尾，不得用标签时长或普通读流 EOF 代替实测。
 */
struct DrainedSeekEnd {
    domain::SourceId                       source;
    std::uint32_t                          targetPositionMs;
    std::uint32_t                          endPositionMs;
    std::optional<SwitchDrainConfirmation> switchConfirmation = std::nullopt;
    domain::MediaEdition            edition{}; /* Actual drained media, including for a seek without a first frame. */
    std::optional<RestoreRequestId> restoreRequest = std::nullopt;
};
struct DrainedOutput {
    /* Freeze the audio owner's clock at drain, even if no periodic update has been delivered.
     * Its confirmedPositionMs is a lower bound, not a measured end or a display estimate. */
    audio::AudioClockSnapshot finalClock;
    /* A measured end of output that actually started, not merely input EOF. */
    std::optional<std::uint32_t> endPositionMs = std::nullopt;
    /* Copy PlaybackStarted::reference() at the producer if a seek/switch drain may overtake the start. */
    std::optional<OutputStartRef> start = std::nullopt;

    explicit DrainedOutput(audio::AudioClockSnapshot clock, std::optional<std::uint32_t> measuredEnd = std::nullopt,
                           std::optional<OutputStartRef> outputStart = std::nullopt)
        : finalClock(std::move(clock)), endPositionMs(measuredEnd), start(std::move(outputStart)) {}

    bool operator==(const DrainedOutput&) const = default;
};
using PlaybackDrain = std::variant<DrainedOutput, DrainedSeekEnd>;
struct PlaybackEnded {
    PlaybackEventContext context;
    PlaybackDrain        drain;
};
/** Physical start and clock copied by the audio owner before closing a started output. */
struct OutputCheckpoint {
    PlaybackStarted           start;
    audio::AudioClockSnapshot finalClock;
};
struct PlaybackFailure {
    domain::ServiceError error;
    std::optional<bool>  sourceSeekable = std::nullopt; /* Current capability of error.source, if actually probed. */
    std::optional<OutputCheckpoint> checkpoint = std::nullopt; /* Absent only if preparation failed before start. */
};
struct PlaybackFailed {
    PlaybackEventContext context;
    PlaybackFailure      failure;
};
struct RetainedOutput {};
struct ReleasedOutput {
    std::optional<OutputCheckpoint> checkpoint = std::nullopt; /* Absent only if the output never started. */
};
/* The audio owner settles the output once. A receipt and an unsolicited notification of that same loss
 * carry the same result (including the device interruption), regardless of how they are delivered. */
struct OutputPauseResult {
    std::variant<RetainedOutput, ReleasedOutput, PlaybackDrain, PlaybackFailure> output;
    std::optional<DeviceInterruption>                                            interruption = std::nullopt;
};
struct PlaybackPaused {
    PlaybackEventContext          context;
    std::optional<PauseRequestId> request; /* Identifies a receipt, not the physical cause of a release. */
    OutputPauseResult             result;

    PlaybackPaused(PlaybackEventContext eventContext, std::optional<PauseRequestId> pauseRequest,
                   OutputPauseResult facts)
        : context(std::move(eventContext)), request(pauseRequest), result(std::move(facts)) {}
};

/**
 * @brief Carries a completed clock observation from the audio domain. No device access on the player thread.
 * zh_CN: 音频域交付带采样时刻的只读快照，播放服务只投影可听位置，不查询设备或重算帧数。
 */
struct PlaybackClockUpdated {
    PlaybackEventContext      context;
    audio::AudioClockSnapshot clock;
};

using PlayerEvent = std::variant<ResolutionStarted, SourceResolved, BufferingStarted, OutputControlReady,
                                 PlaybackStarted, PlaybackPaused, PlaybackStopped, PlaybackEnded, PlaybackFailed,
                                 PlaybackClockUpdated, SourceSwitchPrepared>;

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
    /** Export the recoverable position, never an outstanding seek target or an old UI binding. */
    [[nodiscard]] std::optional<SavedPlaybackPosition> savedPosition() const noexcept;
    /** Query on the player owner before dispatching to audio. A displayed restore position is not a request. */
    [[nodiscard]] std::optional<RestoreSeekTarget> restoreSeekTarget(const PlaybackEventContext& context) const;
    [[nodiscard]] PlaybackEventContext eventContext() const noexcept;
    [[nodiscard]] PlayerResult handle(const PlayerCommand& command);
    [[nodiscard]] PlayerResult handle(const PlayerEvent& event);

private:
    struct SeekTimeline {
        PlaybackSource source;
        bool           legacyHint = false;
        [[nodiscard]] bool accepts(const PlaybackSource& actual) const noexcept;
    };
    /* The position is meaningful only on this timeline. Neither a checkpoint nor a seek is a playback grant. */
    struct MediaPosition {
        std::uint32_t               positionMs = 0;
        std::optional<SeekTimeline> timeline;
    };

    struct StagedStart {
        PlaybackStarted start;
        bool            receivedInBudget; /* Captured on first valid delivery; duplicates cannot grant or revoke it. */
    };

    [[nodiscard]] PlayerResult loadItem(const PlaybackItem& item, PlaybackState initialState,
                                        std::optional<domain::VariantId>     exactVariant,
                                        std::optional<SavedPlaybackPosition> checkpoint = std::nullopt);
    [[nodiscard]] bool awaitingRestoreResolution() const noexcept;
    [[nodiscard]] PlayerResult acceptResolution(const PlaybackSource& source);
    [[nodiscard]] PlayerResult resumeCurrentAttempt();
    [[nodiscard]] std::optional<std::uint32_t> seekDuration() const noexcept;
    [[nodiscard]] PlayerResult seekTo(std::uint32_t targetMs);
    [[nodiscard]] PlayerResult switchSource(const SwitchSourceCommand& command);
    [[nodiscard]] PlayerResult acceptStart(const PlaybackStarted& start, domain::SteadyTimePoint now);
    [[nodiscard]] bool canPublishPendingStart() const noexcept;
    [[nodiscard]] std::optional<PlayerResult> validateStart(const PlaybackStarted& start, domain::SteadyTimePoint now);
    /* Start a new physical checkpoint; publishing it later must not reinitialize it. */
    void recordStart(const PlaybackStarted& start, domain::SteadyTimePoint receivedAt) noexcept;
    void installPendingStart() noexcept;
    [[nodiscard]] const PlaybackStarted* knownStart() const noexcept {
        if (outputAnchor_) {
            return &*outputAnchor_;
        }
        return pendingOutputStart_ ? &pendingOutputStart_->start : nullptr;
    }
    [[nodiscard]] PlayerResult publishStart();
    [[nodiscard]] std::optional<PlayerResult> settlePendingDrain();
    [[nodiscard]] bool coversCurrentOutput(const audio::AudioClockSnapshot& clock) const noexcept;
    [[nodiscard]] std::optional<PlayerResult> applyFinalClock(const audio::AudioClockSnapshot& clock,
                                                              std::uint32_t                    navigationMs);
    [[nodiscard]] std::optional<PlayerResult> reconcileTeardown(const std::optional<OutputCheckpoint>& checkpoint,
                                                                domain::SteadyTimePoint                now);
    [[nodiscard]] PlayerResult acceptEnd(const PlaybackDrain& drain, domain::SteadyTimePoint now);
    [[nodiscard]] PlayerResult acceptOutputDrain(const DrainedOutput& output, domain::SteadyTimePoint now);
    [[nodiscard]] std::optional<PlayerResult> rejectPreviewOverrun(const audio::AudioClockSnapshot& clock);
    [[nodiscard]] PlayerResult finishOutputDrain(const DrainedOutput& output);
    [[nodiscard]] PlayerResult finishDrain(std::optional<std::uint32_t>  measuredEnd,
                                           std::optional<PlaybackSource> candidate = std::nullopt);
    [[nodiscard]] PlayerResult acceptPause(const PlaybackPaused& pause, domain::SteadyTimePoint now);
    [[nodiscard]] PlayerResult acceptRelease(const ReleasedOutput& release, bool interrupted,
                                             domain::SteadyTimePoint now);
    void applyPlayIntent() noexcept;
    [[nodiscard]] const MediaPosition& navigationPosition() const noexcept {
        return pendingSeek_ ? *pendingSeek_ : recovery_;
    }
    [[nodiscard]] std::optional<PlaybackSource> expectedSource() const noexcept;
    void restoreUncommittedDuration() noexcept;
    [[nodiscard]] bool acceptsResolution(const PlaybackSource& source) const noexcept;
    void bindSource(PlaybackSource source) noexcept;
    void discardShortDurationHint(std::uint32_t positionMs) noexcept;
    [[nodiscard]] std::uint32_t observedPosition(std::uint32_t positionMs) noexcept;
    void beginAttempt();
    void discardPendingNavigation() noexcept;
    void requestOutputPause() noexcept;
    void releasePipeline() noexcept;
    void stopPlayback() noexcept;
    [[nodiscard]] PlayerResult acceptFailure(const PlaybackFailure& failure, domain::SteadyTimePoint now);
    [[nodiscard]] PlayerResult failPlayback(domain::ServiceError error,
                                            std::optional<bool>  sourceSeekable = std::nullopt);
    [[nodiscard]] PlayerResult failSource(domain::ErrorCode code, const char* messageKey,
                                          std::optional<domain::SourceId> source);
    [[nodiscard]] bool hasClockAnchor() const noexcept { return outputAnchor_.has_value(); }
    void resetAttemptObservations() noexcept;
    [[nodiscard]] std::optional<SeekTimeline> seekOrigin() const noexcept;
    [[nodiscard]] bool seekAvailable() const noexcept;
    void refreshCapabilities() noexcept;
    void commitChange() noexcept;

    Clock         clock_ = domain::SteadyTimePoint::clock::now;
    MediaPosition recovery_;
    /* Kept through failure/retry until a physical landing supersedes it. Never a source of playback authority. */
    std::optional<SavedPlaybackPosition> restoreCheckpoint_;
    std::uint32_t confirmedPositionFloorMs_ = 0; /* Anchor and precise observations of the current output only. */
    std::optional<MediaPosition> pendingSeek_;   /* Unconfirmed target; cancelling it never changes recovery_. */
    std::optional<std::uint64_t> lastDeviceInterruption_;    /* High-water mark for this generation only. */
    bool                         bufferingObserved_ = false; /* Not implied by a retained pause or resume. */
    std::optional<domain::SteadyTimePoint> lastResumeAt_;    /* User command, not the time its receipt was delivered. */
    std::optional<StagedStart>             pendingOutputStart_;
    std::optional<PlaybackStarted>         outputAnchor_;       /* Original start, not the current display position. */
    std::optional<DrainedOutput>           pendingOutputDrain_; /* At most one terminal result for the current start. */
    domain::SteadyTimePoint     lastClockSampleAt_ = domain::SteadyTimePoint::min(); /* Physical observations. */
    domain::SteadyTimePoint     displayAfter_      = domain::SteadyTimePoint::min(); /* Resume fence for the UI only. */
    PlaybackSnapshot            snapshot_          = PlaybackSnapshot::idle();
    std::optional<PlaybackItem> item_;
    /* User constraints survive re-resolution. The confirmed edition is only for one attempt. */
    std::optional<domain::SourceId>  requestedSource_;
    std::optional<domain::VariantId> exactVariant_;
    std::optional<PlaybackSource>    resolvedThisAttempt_;
    std::optional<RestoreRequestId>  restoreRequest_; /* Only for this attempt, never imported or persisted. */
    domain::CancellationToken        operationCancellation_;
    domain::SteadyTimePoint          operationDeadline_ = domain::SteadyTimePoint::max();
};

} /* namespace toneferry::core::application */
