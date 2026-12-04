module toneferry.core.application;

import std;
import toneferry.core.domain;

namespace toneferry::core::application {

PlayerCommandReply PlaybackCommands::submit(ApplicationCommand command, domain::OperationContext context) {
    PlayerResult result = player_.snapshot();
    auto         status = context.checkActive(domain::SteadyTimePoint::clock::now());
    if (status) {
        status = root_.dispatch([&]() -> Status {
            if (const auto* selection = std::get_if<SelectLocalItem>(&command)) {
                auto track = source_.findTrack(selection->asset, context);
                if (!track) {
                    return std::unexpected(std::move(track.error()));
                }
                if (auto active = context.checkActive(domain::SteadyTimePoint::clock::now()); !active) {
                    return active;
                }
                result = player_.handle(LoadCommand{
                    .item = {.queueItem = selection->item, .track = *track, .durationMs = std::nullopt}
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
    if (!result && !result.error().error.operation) {
        result.error().error.operation = context.operationId;
    }
    return {context.operationId, std::move(result)};
}

} /* namespace toneferry::core::application */
