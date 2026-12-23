export module ToneFerry.Platform.Arch.MediaControl;

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Application;
import ToneFerry.Platform.Arch.LocalPlaybackSession;
import ToneFerry.Platform.Arch.Mpris;

namespace tone_ferry::platform::arch
{
namespace
{
MprisStatus playback_status(const core::application::PlaybackSnapshot& state)
{
    using enum core::application::PlaybackState;
    switch (state.state_)
    {
    case Playing:
    case Ended:
        return MprisStatus::Playing;
    case Paused:
        return MprisStatus::Paused;
    case Resolving:
    case Buffering:
    case Switching:
    case Seeking:
        return state.intent_ == core::application::PlaybackIntent::Play ? MprisStatus::Playing : MprisStatus::Paused;
    default:
        return MprisStatus::Stopped;
    }
}
} /* namespace */

/** en: On the session owner, build an owned MPRIS projection without polling the session.
 * zh_CN: 在会话拥有者线程生成自有的 MPRIS 投影，不消费会话回执。 */
export [[nodiscard]] MprisState project_media_state(LocalMediaSnapshot local)
{
    const auto& state{local.playback_};
    return {
        .status_        = playback_status(state),
        .item_          = state.currentItem_,
        .title_         = std::move(local.title_),
        .durationMs_    = state.durationMs_,
        .positionMs_    = state.positionMs_,
        .options_       = {.repeat_  = state.repeat_,
                           .shuffle_ = state.shuffle_,
                           .volume_  = state.volume_,
                           .muted_   = state.muted_},
        .canControl_    = local.canControl_,
        .canPlay_       = state.canPlay_,
        .canPause_      = local.canPause_,
        .canSeek_       = state.canSeek_,
        .canGoNext_     = state.canGoNext_,
        .canGoPrevious_ = state.canGoPrevious_,
        .seekSerial_    = local.seekSerial_
    };
}

/** en: Resolve a protocol seek against one immutable snapshot. A monostate is an intentional no-op.
 * Only a relative offset strictly past a known end can become Next. Unknown lengths have no implicit end.
 * zh_CN: 按同一份不可变快照解释协议定位。monostate 表示忽略。仅相对定位严格越过已知曲尾时才可能转为
 * 下一首。未知时长没有隐含的曲尾。 */
export [[nodiscard]] std::variant<std::monostate, core::application::SeekCommand, core::application::NextCommand>
resolve_media_seek(const MprisState& state, const MprisCommand& command)
{
    using enum MprisAction;
    if (!state.item_ || !state.canSeek_)
        return {};
    constexpr std::int64_t kUsPerMs{1000};
    const std::int64_t     position{state.positionMs_ * kUsPerMs};
    const auto             end{state.durationMs_.transform([](std::uint32_t ms) { return ms * kUsPerMs; })};
    auto                   target{command.microseconds_};
    if (command.action_ == Seek)
    {
        /* en: Compare before addition, including INT64_MIN and MAX. Round down only after testing
         * the microsecond boundary, so an extra microsecond never looks like an exact-end seek.
         * zh_CN: 相加前完成边界比较，覆盖 INT64_MIN 和 MAX。判定微秒边界后才向下取整，
         * 避免把多出的一微秒误判为精确曲尾。 */
        if (end && target > *end - position)
        {
            if (state.canGoNext_)
                return core::application::NextCommand{};
            return {};
        }
        if (target > std::numeric_limits<std::int64_t>::max() - position)
            return {};
        target = std::max<std::int64_t>(0, position + target);
    }
    else if (command.action_ != SetPosition || command.item_ != state.item_ || target < 0 || (end && target > *end))
        return {};
    const auto ms{target / kUsPerMs};
    if (!std::in_range<std::uint32_t>(ms))
        return {};
    return core::application::SeekCommand{static_cast<std::uint32_t>(ms), state.item_};
}

/** en: Submit a player method or option on the session owner without yielding between item validation
 * and admission. Success confirms admission or a protocol no-op. The owner must keep delivering results.
 * Root methods and OpenUri belong to the window host.
 * zh_CN: 在会话拥有者线程提交播放方法或偏好，校验当前项与命令准入之间不让出执行权。
 * 成功表示已受理或按协议忽略，拥有者须继续交付回执。基础方法与 OpenUri 由窗口宿主处理。 */
export [[nodiscard]] core::application::Status dispatch_media_command(LocalPlaybackSession& session,
                                                                      const MprisCommand&   command)
{
    using enum MprisAction;
    auto       local{session.media_snapshot()};
    const bool pending{local.resumePending_};
    const auto state{project_media_state(std::move(local))};
    if (!state.canControl_)
        return std::unexpected(core::domain::ServiceError{
            .code_ = core::domain::ErrorCode::InvalidState, .messageKey_ = "media.unavailable", .safeDetails_ = {}});
    /* en: Resolve repeated commands against accepted intent without publishing premature playback.
     * zh_CN: 连按依据已受理的意图解析，不提前发布播放状态。 */
    const bool playing{pending || state.status_ == MprisStatus::Playing};
    const auto action{command.action_ == PlayPause ? (playing ? Pause : Play) : command.action_};
    switch (action)
    {
    case Play:
        return playing || !state.canPlay_ ? core::application::Status{} : session.resume();
    case Pause:
        return playing && state.canPause_ ? session.pause() : core::application::Status{};
    case Stop:
        return state.status_ == MprisStatus::Stopped ? core::application::Status{} : session.stop();
    case Next:
        return state.canGoNext_ ? session.next() : core::application::Status{};
    case Previous:
        return state.canGoPrevious_ ? session.previous() : core::application::Status{};
    case Options:
        return session.update_options(command.options_);
    case Seek:
    case SetPosition:
    {
        const auto target{resolve_media_seek(state, command)};
        if (const auto* seek{std::get_if<core::application::SeekCommand>(&target)})
            return session.seek(seek->positionMs_, seek->expectedItem_);
        if (std::holds_alternative<core::application::NextCommand>(target))
            return session.next();
        return {};
    }
    default:
        return std::unexpected(core::domain::ServiceError{
            .code_ = core::domain::ErrorCode::InvalidArgument, .messageKey_ = "media.method", .safeDetails_ = {}});
    }
}
} /* namespace tone_ferry::platform::arch */
