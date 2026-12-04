export module toneferry.core.application:playback_commands;

import std;
import toneferry.core.domain;
import :composition_root;
import :player_contract;

export namespace toneferry::core::application {

/** Reads catalog identity without granting file access or starting playback. */
class ILocalTrackSource {
public:
    virtual ~ILocalTrackSource()                                                                             = default;
    [[nodiscard]] virtual domain::Result<domain::TrackId> findTrack(domain::LocalAssetId            asset,
                                                                    const domain::OperationContext& context) = 0;
};

struct SelectLocalItem {
    domain::LocalAssetId asset;
    domain::QueueItemId  item;
};

using ApplicationCommand = std::variant<PlayerCommand, SelectLocalItem>;

struct PlayerCommandReply {
    domain::OperationId operation;
    PlayerResult        result;
};

/** Synchronous owner-thread port. All three borrowed services must outlive this port. */
class PlaybackCommands {
public:
    PlaybackCommands(CompositionRoot& root, PlayerService& player, ILocalTrackSource& source)
        : root_(root), player_(player), source_(source) {}

    [[nodiscard]] PlayerCommandReply submit(ApplicationCommand command, domain::OperationContext context);

private:
    CompositionRoot&   root_;
    PlayerService&     player_;
    ILocalTrackSource& source_;
};

} /* namespace toneferry::core::application */
