export module ToneFerry.Core.Application:PlaybackCheckpoint;

import std;
import ToneFerry.Core.Domain;
import :PlayerContract;

export namespace tone_ferry::core::application
{

/** Owner-thread projection for the single-item skeleton. No runtime grants or pending seek targets. */
struct PlaybackCheckpoint
{
    std::optional<domain::QueueItemId>   item_;
    std::optional<domain::TrackId>       track_;
    std::optional<SavedPlaybackPosition> position_;

    [[nodiscard]] static PlaybackCheckpoint capture(const PlayerService& player)
    {
        const auto snapshot = player.snapshot();
        return {snapshot.currentItem_, snapshot.track_, player.saved_position()};
    }
};

class IPlaybackCheckpointStore
{
public:
    virtual ~IPlaybackCheckpointStore()                                               = default;
    [[nodiscard]] virtual domain::Result<void> save(PlaybackCheckpoint      checkpoint,
                                                    domain::SteadyTimePoint deadline) = 0;
};

} /* namespace tone_ferry::core::application */
