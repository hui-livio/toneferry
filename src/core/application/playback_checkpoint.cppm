export module toneferry.core.application:playback_checkpoint;

import std;
import toneferry.core.domain;
import :player_contract;

export namespace toneferry::core::application {

/** Owner-thread projection for the single-item skeleton. No runtime grants or pending seek targets. */
struct PlaybackCheckpoint {
    std::optional<domain::QueueItemId>   item;
    std::optional<domain::TrackId>       track;
    std::optional<SavedPlaybackPosition> position;

    [[nodiscard]] static PlaybackCheckpoint capture(const PlayerService& player) {
        const auto snapshot = player.snapshot();
        return {snapshot.currentItem, snapshot.track, player.savedPosition()};
    }
};

class IPlaybackCheckpointStore {
public:
    virtual ~IPlaybackCheckpointStore()                                               = default;
    [[nodiscard]] virtual domain::Result<void> save(PlaybackCheckpoint      checkpoint,
                                                    domain::SteadyTimePoint deadline) = 0;
};

} /* namespace toneferry::core::application */
