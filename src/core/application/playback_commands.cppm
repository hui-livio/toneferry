export module ToneFerry.Core.Application:PlaybackCommands;

import std;
import ToneFerry.Core.Domain;
import :CompositionRoot;
import :PlayerContract;

export namespace tone_ferry::core::application {

/** Reads catalog identity without granting file access or starting playback. */
class ILocalTrackSource {
public:
    virtual ~ILocalTrackSource()                                                                              = default;
    [[nodiscard]] virtual domain::Result<domain::TrackId> find_track(domain::LocalAssetId            asset,
                                                                     const domain::OperationContext& context) = 0;
};

struct SelectLocalItem {
    domain::LocalAssetId asset_;
    domain::QueueItemId  item_;
};

using ApplicationCommand = std::variant<PlayerCommand, SelectLocalItem>;

struct PlayerCommandReply {
    domain::OperationId operation_;
    PlayerResult        result_;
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

} /* namespace tone_ferry::core::application */
