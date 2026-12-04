module ToneFerry.Core.Application;

import std;
import ToneFerry.Core.Domain;

namespace tone_ferry::core::application {

PlayerCommandReply PlaybackCommands::submit(ApplicationCommand command, domain::OperationContext context) {
    PlayerResult result = player_.snapshot();
    auto         status = context.check_active(domain::SteadyTimePoint::clock::now());
    if (status) {
        status = root_.dispatch([&]() -> Status {
            if (const auto* selection = std::get_if<SelectLocalItem>(&command)) {
                auto track = source_.find_track(selection->asset_, context);
                if (!track) {
                    return std::unexpected(std::move(track.error()));
                }
                if (auto active = context.check_active(domain::SteadyTimePoint::clock::now()); !active) {
                    return active;
                }
                result = player_.handle(LoadCommand{
                    .item_ = {.queueItem_ = selection->item_, .track_ = *track, .durationMs_ = std::nullopt}
                });
            } else {
                result = player_.handle(std::get<PlayerCommand>(command));
            }
            return {};
        });
    }
    if (!status) {
        result = std::unexpected(PlayerError{std::move(status.error()), player_.snapshot()});
    }
    if (!result && !result.error().error_.operation_) {
        result.error().error_.operation_ = context.operationId_;
    }
    return {context.operationId_, std::move(result)};
}

} /* namespace tone_ferry::core::application */
