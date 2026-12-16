export module ToneFerry.UI.Desktop.PlaybackViewModel;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.LocalPlaybackSession;

export import ToneFerry.UI.Desktop.PlaybackService;

export namespace tone_ferry::ui::desktop
{
/** en: Meaning of the primary transport button, not an optimistic playback phase.
 * zh_CN: 主播放按钮的含义，不是乐观推断的播放阶段。 */
enum class PlaybackAction
{
    None,
    Pause,
    Continue,
    PlayQueue,
    PlayFromStart
};

/** en: Lyrics presentation states, independent of playback failures.
 * zh_CN: 歌词呈现状态，与播放失败无关。 */
enum class LyricsPhase
{
    Unrequested,
    Loading,
    Ready,
    Missing,
    Failed
};

/** en: Whether a lyrics intent did nothing, was accepted for polling, or failed during admission.
 * zh_CN: 歌词意图的提交状态：没有操作、已受理并等待轮询，或准入失败。 */
enum class LyricsSubmission
{
    Ignored,
    Admitted,
    Rejected
};

/** en: An absolute offset edit, captured for the current document and identified across asynchronous delivery.
 * zh_CN: 针对当前文档捕获的绝对偏移编辑，通过标识关联异步回执。 */
struct LyricsOffsetEdit
{
    platform::arch::LocalLyricsSelection selection_;
    std::int32_t                         offsetMs_;
    std::uint64_t                        token_;
};

/** en: One owner-thread projection; only committed playback positions can change the highlighted line.
 * zh_CN: 拥有者线程上的单份投影；只有已提交的播放位置可以改变高亮行。 */
struct LyricsViewState
{
    LyricsPhase                                        phase_{LyricsPhase::Unrequested};
    std::optional<platform::arch::LocalLyricsDocument> document_{};
    std::optional<std::size_t>                         currentLine_{};
    std::uint64_t                                      revision_{};
    bool                                               offsetSaving_{};
    bool                                               offsetFailed_{};
};

/** en: Owner-thread projection shared by desktop views. Position and queue identity come only from the delivered snapshot.
 * zh_CN: 桌面视图在拥有者线程共享的投影；位置与队列项标识只来自已交付的快照。 */
struct PlaybackViewState
{
    platform::arch::LocalPlaybackSnapshot snapshot_{};
    PlaybackAction                        primary_{PlaybackAction::None};
    bool                                  canSeek_{};
    LyricsViewState                       lyrics_{};
};

/** en: One VM per desktop application. It borrows the transport; it never polls, starts a clock or owns a queue.
 * zh_CN: 每个桌面应用只有一个 VM；借用播放端口，不轮询、不启动时钟、不拥有队列。 */
template <PlaybackTransport Transport> class PlaybackViewModel
{
    using Status = core::application::Status;
    using Phase  = platform::arch::LocalPlaybackState;

public:
    /** en: The transport must outlive the VM; construct and use both on the session owner thread.
     * zh_CN: 端口必须比 VM 长寿，两者均在会话拥有者线程构造和使用。 */
    explicit PlaybackViewModel(Transport& transport) : transport_{transport}
    {
    }

    PlaybackViewModel(const PlaybackViewModel&)            = delete;
    PlaybackViewModel& operator=(const PlaybackViewModel&) = delete;

    /** en: A read-only live reference, valid until VM destruction; reads never dispatch commands.
     * zh_CN: 只读实时引用，直至 VM 析构有效；读取不提交命令。 */
    [[nodiscard]] const PlaybackViewState& state() const noexcept
    {
        return state_;
    }

    /** en: Consume the polled snapshot and the source state after delivery. Only startup interprets a pause as silent restoration.
     * zh_CN: 消费轮询快照及交付后的音源状态；只有启动时才将初始暂停解释为静默恢复。 */
    void apply(platform::arch::LocalPlaybackSnapshot snapshot, core::application::PluginViewState source,
               bool startup = false)
    {
        if (startup || snapshot.queue_.playbackItem_ != state_.snapshot_.queue_.playbackItem_)
            saved_ = startup && snapshot.state_ == Phase::Paused ? Saved::Ready : Saved::None;
        /* en: A media key can resume the restored item directly through the session. Consume
         * the same opening transition as the UI so a second click cannot start it again.
         * zh_CN: 媒体键可直接通过会话续播恢复项。按界面同样的打开状态收起重播入口，避免重复启动。 */
        if (saved_ == Saved::Ready && snapshot.state_ == Phase::Opening)
            saved_ = Saved::Resuming;
        /* en: Only a failed checkpoint open offers a retry from zero. A later failure after PCM is a new error.
         * zh_CN: 只有从检查点打开失败才提供从头重试；接受 PCM 后的失败是另一次错误。 */
        if (saved_ == Saved::Resuming && snapshot.state_ == Phase::Failed)
            saved_ = Saved::Ready;
        else if (snapshot.state_ != Phase::Opening && snapshot.state_ != Phase::Failed &&
                 !(saved_ == Saved::Ready && snapshot.state_ == Phase::Paused))
            saved_ = Saved::None;
        if (source != core::application::PluginViewState::Enabled)
            snapshot.lyricsSelection_.reset();
        if (state_.snapshot_.lyricsSelection_ != snapshot.lyricsSelection_)
            reset_lyrics();
        state_.snapshot_ = std::move(snapshot);
        update_lyrics_line();
        const auto phase = state_.snapshot_.state_;
        /* en: Disabling the provider preserves the checkpoint but must not offer playback until re-enabled.
         * zh_CN: 停用音源会保留检查点，但重新启用前不能提供播放操作。 */
        if (source != core::application::PluginViewState::Enabled)
        {
            state_.primary_ = PlaybackAction::None;
            state_.canSeek_ = false;
            return;
        }
        if (saved_ == Saved::Ready)
            state_.primary_ = PlaybackAction::PlayFromStart;
        else if (phase == Phase::Playing || (phase == Phase::Opening && saved_ != Saved::Resuming))
            state_.primary_ = PlaybackAction::Pause;
        else if (phase == Phase::Paused)
            state_.primary_ = PlaybackAction::Continue;
        else if ((phase == Phase::Idle || phase == Phase::Stopped || phase == Phase::Finished ||
                  phase == Phase::Failed) &&
                 state_.snapshot_.queue_.canPlay_)
            state_.primary_ = PlaybackAction::PlayQueue;
        else
            state_.primary_ = PlaybackAction::None;
        state_.canSeek_ = state_.snapshot_.durationMs_ &&
                          (phase == Phase::Playing || (phase == Phase::Paused && saved_ == Saved::None));
    }

    /** en: Begin a read for the current saved source. The view dispatches it and must echo the token on completion.
     * zh_CN: 为当前已保存来源开始读取，由视图投递并在完成时带回此标识。 */
    [[nodiscard]] std::optional<std::uint64_t> begin_lyrics()
    {
        if (!state_.snapshot_.lyricsSelection_ || state_.lyrics_.phase_ == LyricsPhase::Loading || pendingOffset_)
            return std::nullopt;
        reset_lyrics();
        state_.lyrics_.phase_ = LyricsPhase::Loading;
        return state_.lyrics_.revision_;
    }

    /** en: Submit a read for the current selection when eligible. Rejection settles immediately; an admitted request
     * is delivered through the service on the owner thread. Delivery after VM destruction is ignored.
     * zh_CN: 当前选件符合条件时提交读取。拒绝立即结清，获准后由服务在拥有者线程交付；VM 析构后忽略回执。 */
    [[nodiscard]] LyricsSubmission request_lyrics()
        requires LyricsTransport<Transport>
    {
        const auto token{begin_lyrics()};
        if (!token)
            return LyricsSubmission::Ignored;
        auto accepted{transport_.load_current_lyrics(
            [this, weak = std::weak_ptr{lyricsReceiptLifetime_},
             revision = *token](core::domain::Result<platform::arch::LocalLyricsDocument>&& result) noexcept {
                if (!weak.expired())
                    complete_lyrics(revision, std::move(result));
            })};
        if (accepted)
            return LyricsSubmission::Admitted;
        complete_lyrics(*token, std::unexpected(std::move(accepted.error())));
        return LyricsSubmission::Rejected;
    }

    /** en: Submit a relative step, or reset when absent, against the current synchronized document. Only a successful
     * receipt for that selection changes the displayed offset. Rejection settles before returning.
     * zh_CN: 针对当前同步文档提交相对调整，缺省时重置。仅该选件的成功回执改变显示偏移；拒绝在返回前结清。 */
    [[nodiscard]] LyricsSubmission adjust_lyrics_offset(std::optional<std::int32_t> step)
        requires LyricsTransport<Transport>
    {
        const auto& document{state_.lyrics_.document_};
        if (!document)
            return LyricsSubmission::Ignored;
        constexpr std::int64_t kLimit{core::domain::kMaxLyricsOffsetMs};
        const auto offset{step ? std::clamp(std::int64_t{document->offsetMs_} + *step, -kLimit, kLimit) : 0};
        const auto edit{begin_lyrics_offset(static_cast<std::int32_t>(offset))};
        if (!edit)
            return LyricsSubmission::Ignored;
        const auto accepted{transport_.set_current_lyrics_offset(
            edit->selection_, edit->offsetMs_,
            [this, weak = std::weak_ptr{lyricsReceiptLifetime_}, token = edit->token_](Status result) noexcept {
                if (!weak.expired())
                    complete_lyrics_offset(token, result);
            })};
        if (accepted)
            return LyricsSubmission::Admitted;
        complete_lyrics_offset(edit->token_, accepted);
        return LyricsSubmission::Rejected;
    }

    /** en: Deliver one owned result on the owner thread; ignore stale requests and documents for another source.
     * zh_CN: 在拥有者线程交付一份自有结果；忽略过期请求和其他来源的文档。 */
    void complete_lyrics(std::uint64_t token, core::domain::Result<platform::arch::LocalLyricsDocument> result)
    {
        auto& lyrics{state_.lyrics_};
        if (token != lyrics.revision_ || lyrics.phase_ != LyricsPhase::Loading)
            return;
        if (!result)
        {
            using enum core::domain::ErrorCode;
            const auto code{result.error().code_};
            lyrics.phase_ = code == NotFound || code == Unsupported ? LyricsPhase::Missing
                            : code == Cancelled                     ? LyricsPhase::Unrequested
                                                                    : LyricsPhase::Failed;
            return;
        }
        if (state_.snapshot_.lyricsSelection_ !=
            platform::arch::LocalLyricsSelection{result->item_, result->track_, result->source_})
        {
            lyrics.phase_ = LyricsPhase::Unrequested;
            return;
        }
        lyrics.document_.emplace(std::move(*result));
        lyrics.phase_ = LyricsPhase::Ready;
        update_lyrics_line();
    }

    /** en: Reserve one edit of the current synchronized document. This does not alter the committed offset.
     * zh_CN: 为当前同步歌词文档预留一次编辑，不改变已提交的偏移。 */
    [[nodiscard]] std::optional<LyricsOffsetEdit> begin_lyrics_offset(std::int32_t offsetMs)
    {
        auto& lyrics{state_.lyrics_};
        using core::domain::kMaxLyricsOffsetMs;
        if (pendingOffset_ || !state_.snapshot_.lyricsSelection_ || !lyrics.document_ ||
            lyrics.document_->timeline_.kind() != core::application::LyricsKind::Synced ||
            offsetMs == lyrics.document_->offsetMs_ || offsetMs < -kMaxLyricsOffsetMs || offsetMs > kMaxLyricsOffsetMs)
            return std::nullopt;
        lyrics.offsetSaving_ = true;
        lyrics.offsetFailed_ = false;
        return pendingOffset_.emplace(*state_.snapshot_.lyricsSelection_, offsetMs, ++offsetToken_);
    }

    /** en: Publish a successful commit only to the matching document. Failures leave the highlight unchanged.
     * zh_CN: 仅向匹配的文档发布成功提交；失败时保持原高亮。 */
    void complete_lyrics_offset(std::uint64_t token, const Status& status)
    {
        if (!pendingOffset_ || pendingOffset_->token_ != token)
            return;
        const auto edit{*std::exchange(pendingOffset_, std::nullopt)};
        auto&      lyrics{state_.lyrics_};
        if (!lyrics.offsetSaving_ || !lyrics.document_ || state_.snapshot_.lyricsSelection_ != edit.selection_)
            return;
        lyrics.offsetSaving_ = false;
        lyrics.offsetFailed_ = !status;
        if (status)
        {
            lyrics.document_->offsetMs_ = edit.offsetMs_;
            update_lyrics_line();
        }
    }

    /** en: Report outstanding offset work even after its document is replaced, so the owner still polls the receipt.
     * zh_CN: 即使文档已更换仍报告在途偏移写入，使拥有者继续轮询回执。 */
    [[nodiscard]] bool lyrics_offset_pending() const noexcept
    {
        return pendingOffset_.has_value();
    }

    /** en: Submit the displayed action once; rejection leaves the projection intact. Await snapshots for actual playback.
     * zh_CN: 提交一次当前显示的动作；拒绝时投影不变，实际播放状态以随后快照为准。 */
    [[nodiscard]] Status activate()
    {
        switch (state_.primary_)
        {
        case PlaybackAction::PlayFromStart:
            return opening(transport_.play_restored_from_start(), false);
        case PlaybackAction::PlayQueue:
            return transport_.resume();
        case PlaybackAction::Continue:
            return pending(transport_.resume());
        case PlaybackAction::Pause:
            return pending(transport_.pause());
        default:
            return unavailable();
        }
    }

    /** en: Open the explicit selection or temporary sample, forwarding only a co-selected lyrics path and
     * preserving the lifetime, ordered batch and admission error.
     * zh_CN: 打开明确的选件或临时样例，只转发同选的歌词路径，保留生命周期、批内顺序及准入错误。 */
    [[nodiscard]] Status open_file(std::filesystem::path path, std::string title,
                                   platform::arch::LocalFileLifetime    lifetime,
                                   std::optional<std::filesystem::path> lyrics    = {},
                                   std::vector<std::filesystem::path>   following = {})
    {
        return opening(
            transport_.open_file(std::move(path), std::move(title), lifetime, std::move(lyrics), std::move(following)),
            false);
    }

    /** en: Explicit checkpoint resume; a rejected command does not consume the saved selection.
     * zh_CN: 显式从检查点继续；命令遭拒不消耗保存的选曲。 */
    [[nodiscard]] Status resume_saved()
    {
        if (state_.primary_ != PlaybackAction::PlayFromStart || !state_.snapshot_.positionMs_ ||
            state_.snapshot_.state_ != Phase::Paused)
            return unavailable();
        return opening(transport_.resume_restored(), true);
    }

    /** en: Seek in milliseconds on the item observed at input start. A stale gesture is not forwarded.
     * zh_CN: 在输入开始时观察到的项上按毫秒定位；不转发过期手势。 */
    [[nodiscard]] Status seek(std::uint32_t ms, std::optional<core::domain::QueueItemId> item)
    {
        if (!state_.canSeek_ || item != state_.snapshot_.queue_.playbackItem_)
            return unavailable();
        return pending(transport_.seek(ms, item));
    }

    /** en: Forward a signed millisecond step for the displayed item on the owner thread. Reject unavailable
     * seeks without changing the snapshot; only Core computes the target.
     * zh_CN: 在拥有者线程转发当前显示项的有符号毫秒步长。不可定位时拒绝且不修改快照，目标仅由 Core 计算。 */
    [[nodiscard]] Status seek_by(std::int64_t offsetMs)
    {
        const auto item{state_.snapshot_.queue_.playbackItem_};
        if (!state_.canSeek_ || !item)
            return unavailable();
        return pending(transport_.seek_by(offsetMs, *item));
    }

    /** en: Submit explicit mode/gain changes; observers see only the next committed snapshot, not the request.
     * zh_CN: 提交显式模式及增益变更；观察者只看到随后已提交的快照，而非请求值。 */
    [[nodiscard]] Status update_options(core::domain::PlaybackOptionsPatch patch)
    {
        return transport_.update_options(patch);
    }

    /** en: Submit sequential navigation without changing the displayed item before commit.
     * zh_CN: 提交顺序下一首命令，提交确认前不修改显示项。 */
    [[nodiscard]] Status next()
    {
        return transport_.next();
    }

    /** en: Let the service choose restart versus previous; propagate admission errors.
     * zh_CN: 由服务选择重播或上一首，透传准入错误。 */
    [[nodiscard]] Status previous()
    {
        return transport_.previous();
    }

    /** en: Request stop without waiting; the next snapshot reports the resulting phase.
     * zh_CN: 请求停止但不等待，实际阶段由后续快照报告。 */
    [[nodiscard]] Status stop()
    {
        return pending(transport_.stop());
    }

private:
    void reset_lyrics()
    {
        const auto revision{state_.lyrics_.revision_ + 1};
        state_.lyrics_ = {.revision_ = revision};
    }

    void update_lyrics_line()
    {
        auto&       lyrics{state_.lyrics_};
        const auto& snapshot{state_.snapshot_};
        /* en: Transitional snapshots may omit position; keep the last committed highlight while seeking or pausing.
           zh_CN: 过渡快照可能不含位置；定位或暂停过程中保留最近已提交的高亮。 */
        if (lyrics.document_ && (snapshot.state_ == Phase::Playing || snapshot.state_ == Phase::Paused))
            lyrics.currentLine_ =
                lyrics.document_->timeline_.current_line(snapshot.positionMs_, lyrics.document_->offsetMs_);
    }

    enum class Saved
    {
        None,
        Ready,
        Resuming
    };

    static Status unavailable()
    {
        return std::unexpected(core::domain::ServiceError{.code_        = core::domain::ErrorCode::InvalidState,
                                                          .messageKey_  = "desktop.playback_unavailable",
                                                          .safeDetails_ = {}});
    }

    Status pending(Status result)
    {
        if (result)
        {
            state_.primary_ = PlaybackAction::None;
            state_.canSeek_ = false;
        }
        return result;
    }

    Status opening(Status result, bool resumeSaved)
    {
        if (result)
        {
            state_.canSeek_ = false;
            saved_          = resumeSaved ? Saved::Resuming : Saved::None;
            state_.primary_ = resumeSaved ? PlaybackAction::None : PlaybackAction::Pause;
        }
        return result;
    }

    struct LyricsReceiptLifetime
    {
    };

    Transport&                      transport_;
    PlaybackViewState               state_{};
    Saved                           saved_{Saved::None};
    std::optional<LyricsOffsetEdit> pendingOffset_;
    std::uint64_t                   offsetToken_{};
    /* en: Owner-thread delivery cannot race VM destruction; destroy this token before any projected state.
       zh_CN: 拥有者线程上回执不会与 VM 析构并发；先销毁票据，再释放投影状态。 */
    std::shared_ptr<LyricsReceiptLifetime> lyricsReceiptLifetime_{std::make_shared<LyricsReceiptLifetime>()};
};
} /* namespace tone_ferry::ui::desktop */
