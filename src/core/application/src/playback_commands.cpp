module ToneFerry.Core.Application;

import std;
import ToneFerry.Core.Domain;

namespace tone_ferry::core::application
{

namespace
{

domain::ServiceError selection_error(domain::ErrorCode code, const char* key, const domain::OperationContext& context)
{
    return {.code_        = code,
            .messageKey_  = key,
            .provider_    = context.provider_,
            .operation_   = context.operationId_,
            .safeDetails_ = {}};
}

Status check_playback_scope(const PlaybackSnapshot& snapshot, const domain::OperationContext& context)
{
    if ((context.playbackSessionId_ && context.playbackSessionId_ != snapshot.session_) ||
        (context.playbackGeneration_ && *context.playbackGeneration_ != snapshot.generation_))
    {
        return std::unexpected(selection_error(domain::ErrorCode::Conflict, "player.stale_playback_scope", context));
    }
    return {};
}

} /* namespace */

PlayerCommandReply::PlayerCommandReply(domain::OperationId operation, PlayerResult result) noexcept
    : operation_{operation}, result_{std::move(result)}
{
}

PlayerCommandReply::PlayerCommandReply(const PlayerCommandReply&)                = default;
PlayerCommandReply::PlayerCommandReply(PlayerCommandReply&&) noexcept            = default;
PlayerCommandReply& PlayerCommandReply::operator=(const PlayerCommandReply&)     = default;
PlayerCommandReply& PlayerCommandReply::operator=(PlayerCommandReply&&) noexcept = default;
PlayerCommandReply::~PlayerCommandReply() noexcept                               = default;

struct PlaybackCommands::Selection
{
    enum class Stage
    {
        Lookup,
        Prepare,
        Apply
    };

    CompositionRoot&                         root_;
    PlayerService&                           player_;
    ILocalTrackSource&                       source_;
    PrepareLocal                             prepare_;
    Completion                               completion_;
    SelectLocalItem                          input_;
    domain::OperationContext                 context_;
    domain::AggregateRevision                revision_;
    std::optional<domain::PlaybackSessionId> session_;
    domain::PlaybackGeneration               generation_;
    Stage                                    stage_{Stage::Lookup};
    std::optional<domain::TrackId>           track_{};
    std::optional<PlayerResult>              applied_{};

    [[nodiscard]] static Status schedule(const std::shared_ptr<Selection>& operation)
    {
        auto onComplete{
            [operation](domain::OperationId, Status result) noexcept { advance(operation, std::move(result)); }};
        switch (operation->stage_)
        {
        case Stage::Lookup:
            return operation->root_.post(
                WorkerDomain::Plugin, operation->context_,
                [operation](const domain::OperationContext& context, std::stop_token stop) -> Status {
                    const std::stop_callback cancel{stop, [&context] { context.cancellation_.cancel(); }};
                    auto                     found{operation->source_.find_track(operation->input_.asset_, context)};
                    if (!found)
                    {
                        return std::unexpected(std::move(found.error()));
                    }
                    operation->track_ = *found;
                    return {};
                },
                std::move(onComplete));
        case Stage::Prepare:
            return operation->root_.post_audio(
                operation->context_,
                [prepare = std::move(operation->prepare_), asset = operation->input_.asset_](
                    audio::IAudioOutput& output, audio::PcmFormat format, const domain::OperationContext& context,
                    std::stop_token stop) { return prepare(output, format, asset, context, stop); },
                std::move(onComplete));
        case Stage::Apply:
            return operation->root_.post(
                WorkerDomain::Music, operation->context_,
                [operation](const domain::OperationContext& context, std::stop_token) -> Status {
                    auto current{operation->player_.snapshot()};
                    if (current.revision_ != operation->revision_ || current.session_ != operation->session_ ||
                        current.generation_ != operation->generation_)
                    {
                        operation->applied_.emplace(std::unexpected(PlayerError{
                            selection_error(domain::ErrorCode::Conflict, "player.selection_superseded", context),
                            std::move(current)}));
                        return {};
                    }
                    operation->applied_.emplace(operation->player_.handle(LoadCommand{
                        .item_ = {.queueItem_  = operation->input_.item_,
                                  .track_      = *operation->track_,
                                  .durationMs_ = std::nullopt},
                    }));
                    return {};
                },
                std::move(onComplete));
        }
        std::unreachable();
    }

    static void advance(const std::shared_ptr<Selection>& operation, Status status) noexcept
    {
        if (status && operation->stage_ == Stage::Apply)
        {
            operation->finish(std::move(*operation->applied_));
            return;
        }
        if (status && !operation->root_.accepts_commands())
        {
            operation->context_.cancellation_.cancel();
        }
        if (status)
        {
            operation->stage_ = operation->stage_ == Stage::Lookup ? Stage::Prepare : Stage::Apply;
            try
            {
                status = schedule(operation);
            }
            catch (...)
            {
                status = std::unexpected(domain::ServiceError{
                    .messageKey_ = {}, .operation_ = operation->context_.operationId_, .safeDetails_ = {}});
            }
        }
        if (!status)
        {
            operation->finish(std::unexpected(
                PlayerError{std::move(status.error()), std::move(operation->root_.pendingSelection_->before_)}));
        }
    }

    void finish(PlayerResult result) noexcept
    {
        root_.pendingSelection_.reset();
        if (!result && !result.error().error_.operation_)
        {
            result.error().error_.operation_ = context_.operationId_;
        }
        completion_({context_.operationId_, std::move(result)});
    }
};

Status PlaybackCommands::submit(SelectLocalItem selection, domain::OperationContext context, Completion completion)
{
    if (auto active{context.check_active(domain::SteadyTimePoint::clock::now())}; !active)
    {
        return active;
    }
    auto admitted{root_.dispatch([&] -> Status {
        if (!prepare_ || !completion)
        {
            return std::unexpected(
                selection_error(domain::ErrorCode::InvalidArgument, "player.selection_missing_adapter", context));
        }
        if (root_.pendingSelection_)
        {
            return std::unexpected(selection_error(domain::ErrorCode::Busy, "player.selection_in_progress", context));
        }
        auto before{player_.snapshot()};
        if (auto scoped{check_playback_scope(before, context)}; !scoped)
        {
            return scoped;
        }
        auto scopedContext{context};
        scopedContext.cancellation_ = context.cancellation_.child();
        auto operation{std::make_shared<Selection>(root_, player_, source_, prepare_, std::move(completion), selection,
                                                   std::move(scopedContext), before.revision_, before.session_,
                                                   before.generation_)};
        auto queued{Selection::schedule(operation)};
        if (queued)
        {
            root_.pendingSelection_.emplace(CompositionRoot::PendingSelection{player_, std::move(before)});
        }
        return queued;
    })};
    if (!admitted && !admitted.error().operation_)
    {
        admitted.error().operation_ = context.operationId_;
    }
    return admitted;
}

PlayerCommandReply PlaybackCommands::submit(ApplicationCommand command, domain::OperationContext context)
{
    auto         status{context.check_active(domain::SteadyTimePoint::clock::now())};
    const auto&  pending{root_.pendingSelection_};
    const bool   useRetainedSnapshot{pending && &pending->player_ == &player_};
    PlayerResult result{};
    if (status)
    {
        status = root_.dispatch([&] -> Status {
            if (pending)
            {
                return std::unexpected(
                    selection_error(domain::ErrorCode::Busy, "player.selection_in_progress", context));
            }
            if (auto scoped{check_playback_scope(player_.snapshot(), context)}; !scoped)
            {
                return scoped;
            }
            if (const auto* selection{std::get_if<SelectLocalItem>(&command)})
            {
                auto track{source_.find_track(selection->asset_, context)};
                if (!track)
                {
                    return std::unexpected(std::move(track.error()));
                }
                if (auto active{context.check_active(domain::SteadyTimePoint::clock::now())}; !active)
                {
                    return active;
                }
                result = player_.handle(LoadCommand{
                    .item_ = {.queueItem_ = selection->item_, .track_ = *track, .durationMs_ = std::nullopt}
                });
            }
            else
            {
                result = player_.handle(std::get<PlayerCommand>(command));
            }
            return {};
        });
    }
    if (!status)
    {
        result = std::unexpected(
            PlayerError{std::move(status.error()), useRetainedSnapshot ? pending->before_ : player_.snapshot()});
    }
    if (!result && !result.error().error_.operation_)
    {
        result.error().error_.operation_ = context.operationId_;
    }
    return {context.operationId_, std::move(result)};
}

} /* namespace tone_ferry::core::application */
