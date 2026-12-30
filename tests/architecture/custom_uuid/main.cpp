import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Domain;

int main()
{
    using tone_ferry::core::domain::Uuid;
    if (Uuid::initialize_generation() || !Uuid::initialize_generation())
    {
        std::cerr << "UUID initialization failure or retry was not handled\n";
        return 1;
    }
    const auto matches = [](const Uuid& generated, std::string_view marker) {
        return generated.to_string() == marker && Uuid::parse(marker) == generated;
    };
    if (!matches(Uuid::random_v4(), "00000000-0000-4000-8000-000000000001"))
    {
        std::cerr << "Custom v4 marker did not round-trip\n";
        return 1;
    }
    if (!matches(Uuid::time_v7(), "00000000-0000-7000-8000-000000000002"))
    {
        std::cerr << "Custom v7 marker did not round-trip\n";
        return 1;
    }
    using namespace tone_ferry::core;
    const auto                      marker = *Uuid::parse("00000000-0000-4000-8000-000000000001");
    const application::PlaybackItem item{domain::QueueItemId{marker}, domain::TrackId{marker}, 90000};
    application::PlayerService      player;
    if (!player.handle(application::LoadCommand{item, false}))
        return 1;
    const auto before    = player.snapshot();
    const auto unchanged = [&](const application::PlayerResult& result) {
        const auto after = player.snapshot();
        return !result && result.error().error_.code_ == domain::ErrorCode::Internal && after.state_ == before.state_ &&
               after.revision_ == before.revision_ && after.generation_ == before.generation_ && !after.session_ &&
               !after.operation_;
    };
    if (!unchanged(player.handle(application::PlayCommand{})) ||
        !unchanged(player.handle(application::LoadCommand{item, true})))
    {
        std::cerr << "UUID failure changed playback state\n";
        return 1;
    }
    const auto retry = player.handle(application::PlayCommand{});
    if (!retry || !retry->operation_ || !retry->session_ || retry->state_ != application::PlaybackState::Resolving)
        return 1;

    const auto oldContext = player.event_context();
    auto       next       = item;
    next.queueItem_       = domain::QueueItemId{*Uuid::parse("00000000-0000-7000-8000-000000000002")};
    const std::vector<application::PlaybackQueueEntry> queue{{item}, {next}};
    player.set_queue(queue);
    const auto revision = player.snapshot().revision_;
    const auto removal  = player.handle(application::RemoveQueueItemCommand{item.queueItem_});
    player.set_queue(queue);
    if (removal || removal.error().error_.code_ != domain::ErrorCode::Internal ||
        player.snapshot().revision_ != revision || player.snapshot().currentItem_ != item.queueItem_)
    {
        std::cerr << "Failed successor selection changed the queue\n";
        return 1;
    }
    /* en: A committed removal cannot be rolled back. Select its successor without requesting more IDs.
     * zh_CN: 已提交的删除不能回滚，选择后继项时不得再请求标识。 */
    if (!player.handle(application::LoadCommand{next, false}))
        return 1;
    player.set_queue({{next}});
    const auto recovered = player.snapshot();
    if (!oldContext.cancellation_.is_cancelled() || recovered.currentItem_ != next.queueItem_ ||
        recovered.state_ != application::PlaybackState::Stopped || recovered.session_ || recovered.operation_)
    {
        std::cerr << "Committed selection did not replace the removed item\n";
        return 1;
    }
    const auto restarted = player.handle(application::PlayCommand{});
    if (!restarted || !restarted->session_ || restarted->currentItem_ != next.queueItem_)
        return 1;
    const auto context = player.event_context();
    if (!player.handle(application::OutputControlReady{context}))
        return 1;
    const auto pause = player.handle(application::PauseCommand{});
    if (!pause || !pause->pendingPauseRequest_ || !player.handle(application::ResumeCommand{}))
        return 1;
    const auto released = player.handle(
        application::PlaybackPaused{context, pause->pendingPauseRequest_, {application::ReleasedOutput{}}});
    if (!released || released->state_ != application::PlaybackState::Failed || !released->error_ ||
        released->error_->code_ != domain::ErrorCode::Internal || released->session_ || released->operation_)
    {
        std::cerr << "Failed restart did not settle the released output\n";
        return 1;
    }

    using application::HostOperation;
    for (auto op : {HostOperation::Start, HostOperation::Dispatch, HostOperation::Shutdown})
    {
        int                calls{};
        std::ostringstream sink;
        if (application::run_logged_host_operation(sink, op,
                                                   [&]() -> domain::Result<void> {
                                                       ++calls;
                                                       return {};
                                                   }) ||
            calls != (op == HostOperation::Shutdown) || std::ranges::count(sink.view(), '\n') != 1 ||
            !sink.view().contains("\"requestId\":null") || !sink.view().contains("\"resultCode\":\"Internal\"") ||
            sink.view().contains("private"))
            return 1;
    }
    return 0;
}
