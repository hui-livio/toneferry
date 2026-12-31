export module ToneFerry.Core.Application:PlayerContract;

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;

export namespace tone_ferry::core::application
{

enum class PlaybackState : std::uint8_t
{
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

enum class PlaybackIntent : std::uint8_t
{
    Play,
    Pause
};

/**
 * @brief Host-resolved source binding; seek capability does not follow from knowing the duration.
 * zh_CN: 已解析的来源标识和定位能力，不携带 URL、凭证或文件句柄。
 */
struct PlaybackSource
{
    domain::SourceId id_;
    bool             seekable_ = false;

    domain::MediaEdition edition_{};
    domain::MediaQuality quality_ = domain::MediaQuality::Unknown;

    [[nodiscard]] bool same_media(const PlaybackSource& other) const noexcept
    {
        return id_ == other.id_ && edition_ == other.edition_;
    }

    bool operator==(const PlaybackSource&) const = default;
};

enum class SwitchStartMode : std::uint8_t
{
    FromStart,
    FromCurrentPosition
};

using SourceSwitchPermit = domain::StrongId<struct SourceSwitchPermitTag, domain::Uuid>;
using RestoreRequestId   = domain::StrongId<struct RestoreRequestTag, domain::Uuid>;
using PauseRequestId     = domain::StrongId<struct PauseRequestIdTag, domain::AggregateRevision>;
using ResumeEpoch        = domain::StrongId<struct ResumeEpochTag, domain::AggregateRevision>;

struct VerifiedSourceSwitch
{
    PlaybackSource          source_;
    SourceSwitchPermit      permit_; /* Issued by PlayerService only after it accepts SourceSwitchPrepared. */
    domain::SteadyTimePoint issuedAt_;
};

/**
 * @brief Only a pending candidate, never the committed source of the playback snapshot.
 * zh_CN: targetPositionMs 为命令处理时冻结的媒体目标；verified 仅由宿主的换源校验事件填入。
 */
struct PendingSourceSwitch
{
    domain::SourceId                    target_;
    SwitchStartMode                     mode_;
    std::uint32_t                       targetPositionMs_;
    std::optional<VerifiedSourceSwitch> verified_     = std::nullopt;
    std::optional<domain::VariantId>    exactVariant_ = std::nullopt;
};

/**
 * @brief Minimal playback identity for a queue item; temporary URLs and platform handles stay out.
 * zh_CN: 当前队列项的最小播放身份；临时地址和平台句柄不进入该值对象。
 */
struct PlaybackItem
{
    domain::QueueItemId           queueItem_;
    domain::TrackId               track_;
    std::optional<std::uint32_t>  durationMs_;
    std::optional<PlaybackSource> source_ = std::nullopt;

    bool operator==(const PlaybackItem&) const = default;
};

/** en: Queue entry metadata; unavailable entries remain visible but are skipped by automatic navigation.
 * zh_CN: 队列项元数据；失效项仍保留显示，但自动导航会跳过。
 */
struct PlaybackQueueEntry
{
    PlaybackItem                item_;
    bool                        unavailable_{};
    std::optional<std::int64_t> shuffleRank_{};
    std::size_t                 listPosition_{};

    bool operator==(const PlaybackQueueEntry&) const = default;
};

/** Only stable identity and a nonzero offset. No stored playback grant, seek capability or quality claim. */
struct SavedPlaybackPosition
{
    domain::QueueItemId  item_;
    domain::TrackId      track_;
    domain::SourceId     source_;
    domain::MediaEdition edition_;
    std::uint32_t        positionMs_;
};

/**
 * @brief Immutable value snapshot consumed by UI, MPRIS, and diagnostics.
 * zh_CN: UI、MPRIS 和诊断读取的不可变值快照。
 */
struct PlaybackSnapshot
{
    domain::AggregateRevision                revision_  = 0;
    std::optional<domain::OperationId>       operation_ = std::nullopt;
    std::optional<domain::PlaybackSessionId> session_;
    domain::PlaybackGeneration               generation_ = 0;
    PlaybackState                            state_      = PlaybackState::Idle;
    PlaybackIntent                           intent_     = PlaybackIntent::Pause;
    std::optional<domain::QueueItemId>       currentItem_;
    std::optional<domain::TrackId>           track_;
    std::optional<domain::SourceId>          source_;
    std::optional<PlaybackSource> activeBinding_ = std::nullopt; /* Last verified start/end, not a menu selection. */
    std::optional<PendingSourceSwitch> pendingSourceSwitch_ = std::nullopt;
    /* One physical pause in flight, independent of the latest play/pause intent. */
    std::optional<PauseRequestId> pendingPauseRequest_ = std::nullopt;
    ResumeEpoch   resumeEpoch_{0}; /* Forward with same-generation play/resume controls to the audio owner. */
    std::uint32_t positionMs_ = 0;
    std::optional<std::uint32_t> durationMs_;
    bool                         durationMeasured_ = false; /* True only for a verified end of the bound source. */
    std::uint32_t                bufferedMs_       = 0;
    float                        volume_{1.0F};
    bool                         muted_{};
    domain::RepeatMode           repeat_{domain::RepeatMode::Off};
    bool                         shuffle_{};
    bool                         pipelineRetained_ = false;
    bool atConfirmedEnd_ = false; /* EOF of the committed binding; staging a candidate does not change it. */
    bool canPlay_        = false;
    bool canSeek_        = false;
    bool canGoNext_      = false;
    bool canGoPrevious_  = false;
    bool userInitiated_  = false;
    std::optional<domain::ServiceError> error_;

    [[nodiscard]] static constexpr PlaybackSnapshot idle() noexcept
    {
        return {};
    }
};

struct LoadCommand
{
    PlaybackItem                     item_;
    bool                             playImmediately_ = false;
    std::optional<domain::VariantId> exactVariant_ =
        std::nullopt; /* Requested full variant; the catalog hint may be incomplete. */
};

/** Startup only: restore the current queue item into released Paused, without opening or authorizing media. */
struct RestoreItemCommand
{
    PlaybackItem                         item_;
    std::optional<SavedPlaybackPosition> checkpoint_ = std::nullopt;
};

/** en: Adds an item without starting it; Next inserts after the current item, Append adds at the tail.
 * zh_CN: 仅入队而不启动；Next 插在当前项之后，Append 追加到队尾。
 */
enum class QueueInsertion
{
    Next,
    Append
};

/** en: Reopen a released paused seek target without changing Pause intent; only after a seek on a verified timeline.
 * zh_CN: 在已核验时间轴上定位后，为已释放的暂停管线重新开流，不改变暂停意图。
 */
struct ReopenPausedCommand
{
};

/** en: Select the next available item, or select the first available item without starting when idle.
 * zh_CN: 选择下一首可用曲目；空闲时选中第一首可用曲目但不启动。
 */
struct NextCommand
{
};

/** en: Restart the current item after three seconds; otherwise select the preceding available item, if any.
 * zh_CN: 已播放超过三秒时回到当前曲目开头，否则选择上一首可用曲目（如有）。
 */
struct PreviousCommand
{
};

/** en: Remove one item; removing the current item advances to the next available entry.
 * zh_CN: 删除指定队列项；删除当前项时推进到下一首可用曲目。
 */
struct RemoveQueueItemCommand
{
    domain::QueueItemId item_;
};

struct PlayCommand
{
};

struct PauseCommand
{
};

struct ResumeCommand
{
};

struct StopCommand
{
};

struct SeekCommand
{
    std::uint32_t positionMs_ = 0;
    /* A slider may be released after the user has moved to a different queue item. */
    std::optional<domain::QueueItemId> expectedItem_ = std::nullopt;
};

/**
 * @brief Relative UI seek in signed milliseconds.
 * zh_CN: 按命令处理时的位置计算，不套用 MPRIS 的越界切歌规则。
 */
struct SeekByCommand
{
    std::int64_t offsetMs_;
};

/**
 * @brief Select a candidate for this queue item, explicitly choosing restart or verified continuation.
 * zh_CN: 不能省略起播模式；候选须经验证，并持凭据确认实际起点或续播目标的真实曲尾。
 */
struct SwitchSourceCommand
{
    domain::QueueItemId expectedItem_;
    domain::SourceId    target_;
    SwitchStartMode     mode_;

    std::optional<domain::VariantId> exactVariant_;

    SwitchSourceCommand(domain::QueueItemId item, domain::SourceId source, SwitchStartMode startMode,
                        std::optional<domain::VariantId> exact = std::nullopt)
        : expectedItem_(item), target_(source), mode_(startMode), exactVariant_(exact)
    {
    }
};

using PlayerCommand = std::variant<LoadCommand, PlayCommand, PauseCommand, ResumeCommand, StopCommand, SeekCommand,
                                   SeekByCommand, SwitchSourceCommand, RestoreItemCommand, ReopenPausedCommand,
                                   NextCommand, PreviousCommand, RemoveQueueItemCommand>;

struct PlaybackEventContext
{
    std::optional<domain::OperationId> operation_ = std::nullopt;
    domain::PlaybackSessionId          session_;
    domain::PlaybackGeneration         generation_ = 0;
    domain::CancellationView           cancellation_;
    domain::SteadyTimePoint            deadline_ = domain::SteadyTimePoint::max();
};

struct ResolutionStarted
{
    PlaybackEventContext context_;
};

/** Host verified this edition for this attempt; not yet the audible binding. */
struct SourceResolved
{
    PlaybackEventContext context_;
    PlaybackSource       source_;
};

struct BufferingStarted
{
    PlaybackEventContext context_;
};

/* The audio runtime can now execute output controls, even if the first frame/clock anchor is not ready yet. */
struct OutputControlReady
{
    PlaybackEventContext context_;
};

/**
 * @brief Trusted resolver/decoder evidence for the candidate before it is allowed to output PCM.
 * zh_CN: startPositionMs 在当前曲目的媒体时间轴上。timelineAligned 表示宿主已验证续播对齐，
 * 不能仅凭同名曲目、相同时间数字或插件自报结果设为 true。
 */
struct SourceSwitchPrepared
{
    PlaybackEventContext context_;
    domain::TrackId      track_;
    PlaybackSource       source_;
    std::uint32_t        startPositionMs_;
    bool                 timelineAligned_ = false;
    /* Host verified that any unversioned legacy endpoints in this handoff are complete single assets.
     * Never inferred from time alignment, a quality label or a missing provider field. */
    bool legacyWholeAssetsVerified_ = false;
};

/** Input to the audio owner after reauthorization. Copy the request ID at dispatch, never at receipt delivery. */
struct RestoreSeekTarget
{
    PlaybackSource   source_;
    std::uint32_t    positionMs_;
    RestoreRequestId request_;
};

/* The decoder confirmed this target on the bound source, not just a successful reopen. */
struct SeekLanding
{
    std::uint32_t                   targetPositionMs_;
    std::optional<RestoreRequestId> restoreRequest_ = std::nullopt;
    bool operator==(const SeekLanding&) const       = default;
};

using PlaybackStartEvidence = std::variant<std::monostate, SeekLanding, SourceSwitchPermit>;

/* Correlates a drain with an output start; never substitutes for validation of PlaybackStarted. */
struct OutputStartRef
{
    domain::SteadyTimePoint                  startedAt_;
    PlaybackStartEvidence                    evidence_;
    ResumeEpoch                              observedResume_{0};
    std::optional<audio::PreviewFrameWindow> previewWindow_ = std::nullopt;
    bool operator==(const OutputStartRef&) const            = default;
};

/**
 * @brief Reports the output start time and the actual media position used to anchor this generation's AudioClock.
 * zh_CN: startedAt 和实际起点在音频端记录。显式 seek 回报定位结果；换源须持准许起播的凭据，不能在投递时补填。
 */
struct PlaybackStarted
{
    PlaybackEventContext          context_;
    domain::SteadyTimePoint       startedAt_;
    std::uint32_t                 startPositionMs_;
    std::optional<PlaybackSource> source_; /* Actual binding; required for explicit seeks and switches. */
    PlaybackStartEvidence         evidence_;
    ResumeEpoch observedResume_; /* Last resume received by the audio owner at physical start; zero if none. */
    /* Copy the output pump's original window for a bounded preview, even if startPositionMs rounds to zero. */
    std::optional<audio::PreviewFrameWindow> previewWindow_ = std::nullopt;

    PlaybackStarted(PlaybackEventContext eventContext, domain::SteadyTimePoint outputStartedAt,
                    std::uint32_t mediaStartMs, std::optional<PlaybackSource> outputSource = std::nullopt,
                    PlaybackStartEvidence startEvidence = {}, ResumeEpoch audioResume = ResumeEpoch{0})
        : context_(std::move(eventContext)), startedAt_(outputStartedAt), startPositionMs_(mediaStartMs),
          source_(std::move(outputSource)), evidence_(std::move(startEvidence)), observedResume_(audioResume)
    {
    }

    [[nodiscard]] OutputStartRef reference() const noexcept
    {
        return {startedAt_, evidence_, observedResume_, previewWindow_};
    }
};

/* Capture both fields when the device interrupts output; redelivery must not refresh either of them. */
struct DeviceInterruption
{
    std::uint64_t sequence_;       /* Increasing within this generation. */
    ResumeEpoch   observedResume_; /* Last resume received by the audio owner when the interruption occurred. */
};

/** en: Output has stopped. A settled decoder EOF on an estimating backend may advance an ordered queue but
 * cannot confirm hardware drain or clear a saved position. Only the audio owner may report such a tail.
 * zh_CN: 输出已停止。估算型后端的解码曲尾收尾后可推进顺序队列，但不能确认硬件排空或清除保存位置。仅音频拥有者可报告此尾部。
 */
struct PlaybackStopped
{
    PlaybackEventContext context_;
    bool                 naturalTail_{};
};

struct SwitchDrainConfirmation
{
    SourceSwitchPermit      permit_;
    domain::SteadyTimePoint confirmedAt_; /* Captured by the host after authorization, not on delivery. */
};

/**
 * @brief The decoder verified the requested position is physical EOF and all delayed output is drained.
 * zh_CN: targetPositionMs 是原定位目标，endPositionMs 是实测曲尾，不得用标签时长或普通读流 EOF 代替实测。
 */
struct DrainedSeekEnd
{
    domain::SourceId                       source_;
    std::uint32_t                          targetPositionMs_;
    std::uint32_t                          endPositionMs_;
    std::optional<SwitchDrainConfirmation> switchConfirmation_ = std::nullopt;
    domain::MediaEdition            edition_{}; /* Actual drained media, including for a seek without a first frame. */
    std::optional<RestoreRequestId> restoreRequest_ = std::nullopt;
};

struct DrainedOutput
{
    /* Freeze the audio owner's clock at drain, even if no periodic update has been delivered.
     * Its confirmedPositionMs is a lower bound, not a measured end or a display estimate. */
    audio::AudioClockSnapshot finalClock_;
    /* A measured end of output that actually started, not merely input EOF. */
    std::optional<std::uint32_t> endPositionMs_ = std::nullopt;
    /* Copy PlaybackStarted::reference() at the producer if a seek/switch drain may overtake the start. */
    std::optional<OutputStartRef> start_ = std::nullopt;

    explicit DrainedOutput(audio::AudioClockSnapshot clock, std::optional<std::uint32_t> measuredEnd = std::nullopt,
                           std::optional<OutputStartRef> outputStart = std::nullopt)
        : finalClock_(std::move(clock)), endPositionMs_(measuredEnd), start_(std::move(outputStart))
    {
    }

    bool operator==(const DrainedOutput&) const = default;
};

using PlaybackDrain = std::variant<DrainedOutput, DrainedSeekEnd>;

struct PlaybackEnded
{
    PlaybackEventContext context_;
    PlaybackDrain        drain_;
};

/** Physical start and clock copied by the audio owner before closing a started output. */
struct OutputCheckpoint
{
    PlaybackStarted           start_;
    audio::AudioClockSnapshot finalClock_;
};

struct PlaybackFailure
{
    domain::ServiceError error_;
    std::optional<bool>  sourceSeekable_ = std::nullopt; /* Current capability of error.source, if actually probed. */
    std::optional<OutputCheckpoint> checkpoint_ = std::nullopt; /* Absent only if preparation failed before start. */
};

struct PlaybackFailed
{
    PlaybackEventContext context_;
    PlaybackFailure      failure_;
};

struct RetainedOutput
{
};

struct ReleasedOutput
{
    std::optional<OutputCheckpoint> checkpoint_ = std::nullopt; /* Absent only if the output never started. */
};

/* The audio owner settles the output once. A receipt and an unsolicited notification of that same loss
 * carry the same result (including the device interruption), regardless of how they are delivered. */
struct OutputPauseResult
{
    std::variant<RetainedOutput, ReleasedOutput, PlaybackDrain, PlaybackFailure> output_;
    std::optional<DeviceInterruption>                                            interruption_ = std::nullopt;
};

struct PlaybackPaused
{
    PlaybackEventContext          context_;
    std::optional<PauseRequestId> request_; /* Identifies a receipt, not the physical cause of a release. */
    OutputPauseResult             result_;

    PlaybackPaused(PlaybackEventContext eventContext, std::optional<PauseRequestId> pauseRequest,
                   OutputPauseResult facts)
        : context_(std::move(eventContext)), request_(pauseRequest), result_(std::move(facts))
    {
    }
};

/**
 * @brief Carries a completed clock observation from the audio domain. No device access on the player thread.
 * zh_CN: 音频域交付带采样时刻的只读快照，播放服务只投影可听位置，不查询设备或重算帧数。
 */
struct PlaybackClockUpdated
{
    PlaybackEventContext      context_;
    audio::AudioClockSnapshot clock_;
};

using PlayerEvent = std::variant<ResolutionStarted, SourceResolved, BufferingStarted, OutputControlReady,
                                 PlaybackStarted, PlaybackPaused, PlaybackStopped, PlaybackEnded, PlaybackFailed,
                                 PlaybackClockUpdated, SourceSwitchPrepared>;

/**
 * @brief A player failure carries both the stable error and the snapshot observed before rejection.
 * zh_CN: 播放命令失败时同时返回稳定错误和失败前的当前快照。
 */
struct PlayerError
{
    domain::ServiceError error_;
    PlaybackSnapshot     snapshot_;
};

using PlayerResult = std::expected<PlaybackSnapshot, PlayerError>;

/**
 * en: Owner-thread playback state machine and ordered queue navigation. Audio reports facts as PlayerEvent values.
 * zh_CN: 拥有者线程上的播放状态机与顺序队列导航。音频端以 PlayerEvent 回送事实。
 */
class PlayerService
{
public:
    using Clock     = std::function<domain::SteadyTimePoint()>;
    PlayerService() = default;
    /**
     * @brief Use the same monotonic time base as the audio samples; an empty clock is invalid.
     * zh_CN: 默认使用进程单调时钟；测试可注入同一时间基准验证迟到采样和超时。
     */
    explicit PlayerService(Clock clock);

    [[nodiscard]] PlaybackSnapshot snapshot() const noexcept
    {
        return snapshot_;
    }

    /** en: On the owner thread, cancel playback and reset to Idle after a committed queue clear. Preserve options.
     * zh_CN: 在拥有者线程上于清空队列提交后取消播放并回到 Idle，保留播放选项。 */
    void clear_queue() noexcept;

    /** en: Installs owned queue metadata in committed list order without selecting, authorizing or opening media.
     * Entries must have unique IDs and valid ranks when shuffled. Call only on the player owner thread.
     * zh_CN: 在播放器拥有者线程按已提交的列表顺序接管队列元数据，不选曲、不授权或开流。条目 ID 须唯一，随机模式下排名须有效。
     */
    void set_queue(std::vector<PlaybackQueueEntry> entries, domain::PlaybackOptions options = {}) noexcept;

    /** en: On the owner thread, plans navigation without changing playback. Previous may return the current ID
     * to restart it; when there is no target returns nullopt. The caller must serialize any commit with queue edits.
     * zh_CN: 在拥有者线程规划切歌，不修改播放。上一首可返回当前 ID 以从头播放；无目标时为空。提交须与队列编辑串行。
     */
    [[nodiscard]] std::optional<domain::QueueItemId> navigation_target(bool previous = false) const noexcept;

    /** en: Plans automatic EOF only for a queue member. One repeats that member; manual navigation ignores One.
     * zh_CN: 仅为队列成员规划曲终目标，单曲循环重复当前项，手动切歌不受单曲循环影响。 */
    [[nodiscard]] std::optional<domain::QueueItemId> natural_target() const noexcept;

    /** en: On the owner thread, selects an existing row after the host commits it. Keeps the latest intent and
     * leaves Idle/Stopped silent unless play is requested. Missing items return InvalidState without mutation.
     * zh_CN: 宿主提交后在拥有者线程选中已有队列项。保留最新意图；除非要求播放，Idle／Stopped 下保持静默。
     * 找不到时返回 InvalidState，状态不变。
     */
    [[nodiscard]] PlayerResult select_queued_item(domain::QueueItemId item, bool play = false);

    /** en: On the owner thread, projects a supplied committed current item after removal of a known entry.
     * The caller persists the returned target with the removal in one transaction.
     * zh_CN: 在拥有者线程，按给定的已提交当前项预计算删除已知队列项后的目标。调用方在同一事务保存删除和目标项。
     */
    [[nodiscard]] std::optional<domain::QueueItemId>
    current_after_remove(domain::QueueItemId item, std::optional<domain::QueueItemId> current) const noexcept;

    /** Export the recoverable position, never an outstanding seek target or an old UI binding. */
    [[nodiscard]] std::optional<SavedPlaybackPosition> saved_position() const noexcept;
    /** Query on the player owner before dispatching to audio. A displayed restore position is not a request. */
    [[nodiscard]] std::optional<RestoreSeekTarget> restore_seek_target(const PlaybackEventContext& context) const;
    /**
     * en: Call on the player owner. Without a session, UUID initialization failures propagate.
     * zh_CN: 在播放器所属线程调用。没有会话时，生成 UUID 的初始化异常向外传播。
     */
    [[nodiscard]] PlaybackEventContext event_context() const;
    [[nodiscard]] PlayerResult handle(const PlayerCommand& command);
    [[nodiscard]] PlayerResult handle(const PlayerEvent& event);

private:
    struct SeekTimeline
    {
        PlaybackSource source_;
        bool           legacyHint_ = false;
        [[nodiscard]] bool accepts(const PlaybackSource& actual) const noexcept;
    };

    /* The position is meaningful only on this timeline. Neither a checkpoint nor a seek is a playback grant. */
    struct MediaPosition
    {
        std::uint32_t               positionMs_ = 0;
        std::optional<SeekTimeline> timeline_;
    };

    struct StagedStart
    {
        PlaybackStarted start_;
        bool            receivedInBudget_; /* Captured on first valid delivery; duplicates cannot grant or revoke it. */
    };

    [[nodiscard]] PlayerResult load_item(const PlaybackItem& item, PlaybackState initialState,
                                         std::optional<domain::VariantId>     exactVariant,
                                         std::optional<SavedPlaybackPosition> checkpoint = std::nullopt);
    void settle_natural_end() noexcept;
    [[nodiscard]] PlayerResult navigate_previous();
    [[nodiscard]] bool awaiting_restore_resolution() const noexcept;
    [[nodiscard]] PlayerResult accept_resolution(const PlaybackSource& source);
    [[nodiscard]] PlayerResult resume_current_attempt();
    [[nodiscard]] std::optional<std::uint32_t> seek_duration() const noexcept;
    [[nodiscard]] PlayerResult seek_to(std::uint32_t targetMs);
    [[nodiscard]] PlayerResult switch_source(const SwitchSourceCommand& command);
    [[nodiscard]] PlayerResult accept_start(const PlaybackStarted& start, domain::SteadyTimePoint now);
    [[nodiscard]] bool can_publish_pending_start() const noexcept;
    [[nodiscard]] std::optional<PlayerResult> validate_start(const PlaybackStarted& start, domain::SteadyTimePoint now);
    /* Start a new physical checkpoint; publishing it later must not reinitialize it. */
    void record_start(const PlaybackStarted& start, domain::SteadyTimePoint receivedAt) noexcept;
    void install_pending_start() noexcept;

    [[nodiscard]] const PlaybackStarted* known_start() const noexcept
    {
        if (outputAnchor_)
        {
            return &*outputAnchor_;
        }
        return pendingOutputStart_ ? &pendingOutputStart_->start_ : nullptr;
    }

    [[nodiscard]] PlayerResult publish_start();
    [[nodiscard]] std::optional<PlayerResult> settle_pending_drain();
    [[nodiscard]] bool covers_current_output(const audio::AudioClockSnapshot& clock) const noexcept;
    [[nodiscard]] std::optional<PlayerResult> apply_final_clock(const audio::AudioClockSnapshot& clock,
                                                                std::uint32_t                    navigationMs);
    [[nodiscard]] std::optional<PlayerResult> reconcile_teardown(const std::optional<OutputCheckpoint>& checkpoint,
                                                                 domain::SteadyTimePoint                now);
    [[nodiscard]] PlayerResult accept_end(const PlaybackDrain& drain, domain::SteadyTimePoint now);
    [[nodiscard]] PlayerResult accept_output_drain(const DrainedOutput& output, domain::SteadyTimePoint now);
    [[nodiscard]] std::optional<PlayerResult> reject_preview_overrun(const audio::AudioClockSnapshot& clock);
    [[nodiscard]] PlayerResult finish_output_drain(const DrainedOutput& output);
    [[nodiscard]] PlayerResult finish_drain(std::optional<std::uint32_t>  measuredEnd,
                                            std::optional<PlaybackSource> candidate = std::nullopt);
    [[nodiscard]] PlayerResult accept_pause(const PlaybackPaused& pause, domain::SteadyTimePoint now);
    [[nodiscard]] PlayerResult accept_release(const ReleasedOutput& release, bool interrupted,
                                              domain::SteadyTimePoint now);
    void apply_play_intent() noexcept;

    [[nodiscard]] const MediaPosition& navigation_position() const noexcept
    {
        return pendingSeek_ ? *pendingSeek_ : recovery_;
    }

    [[nodiscard]] std::optional<PlaybackSource> expected_source() const noexcept;
    void restore_uncommitted_duration() noexcept;
    [[nodiscard]] bool accepts_resolution(const PlaybackSource& source) const noexcept;
    void bind_source(PlaybackSource source) noexcept;
    void discard_short_duration_hint(std::uint32_t positionMs) noexcept;
    [[nodiscard]] std::uint32_t observed_position(std::uint32_t positionMs) noexcept;

    struct AttemptIds
    {
        domain::OperationId       operation_;
        domain::PlaybackSessionId session_;
    };

    [[nodiscard]] static std::optional<AttemptIds>
    prepare_attempt(std::optional<domain::PlaybackSessionId> session = std::nullopt) noexcept;
    void begin_attempt(AttemptIds ids);
    void discard_pending_navigation() noexcept;
    void request_output_pause() noexcept;
    void release_pipeline() noexcept;
    void stop_playback() noexcept;
    [[nodiscard]] PlayerResult accept_failure(const PlaybackFailure& failure, domain::SteadyTimePoint now);
    [[nodiscard]] PlayerResult fail_playback(domain::ServiceError error,
                                             std::optional<bool>  sourceSeekable = std::nullopt);
    [[nodiscard]] PlayerResult fail_source(domain::ErrorCode code, const char* messageKey,
                                           std::optional<domain::SourceId> source);

    [[nodiscard]] bool has_clock_anchor() const noexcept
    {
        return outputAnchor_.has_value();
    }

    void reset_attempt_observations() noexcept;
    [[nodiscard]] std::optional<SeekTimeline> seek_origin() const noexcept;
    [[nodiscard]] bool seek_available() const noexcept;
    void refresh_capabilities() noexcept;
    void commit_change() noexcept;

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
    domain::SteadyTimePoint         lastClockSampleAt_ = domain::SteadyTimePoint::min(); /* Physical observations. */
    domain::SteadyTimePoint         displayAfter_ = domain::SteadyTimePoint::min(); /* Resume fence for the UI only. */
    PlaybackSnapshot                snapshot_     = PlaybackSnapshot::idle();
    std::optional<PlaybackItem>     item_;
    std::vector<PlaybackQueueEntry> queue_;
    /* User constraints survive re-resolution. The confirmed edition is only for one attempt. */
    std::optional<domain::SourceId>  requestedSource_;
    std::optional<domain::VariantId> exactVariant_;
    std::optional<PlaybackSource>    resolvedThisAttempt_;
    std::optional<RestoreRequestId>  restoreRequest_; /* Only for this attempt, never imported or persisted. */
    domain::CancellationToken        operationCancellation_;
    domain::SteadyTimePoint          operationDeadline_ = domain::SteadyTimePoint::max();
};

} /* namespace tone_ferry::core::application */
