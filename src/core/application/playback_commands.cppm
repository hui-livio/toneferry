export module ToneFerry.Core.Application:PlaybackCommands;

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import :CompositionRoot;
import :PlayerContract;

export namespace tone_ferry::core::application
{

/** Reads catalog identity; implementations must observe cancellation and the lookup deadline. */
class ILocalTrackSource
{
public:
    virtual ~ILocalTrackSource()                                                                              = default;
    [[nodiscard]] virtual domain::Result<domain::TrackId> find_track(domain::LocalAssetId            asset,
                                                                     const domain::OperationContext& context) = 0;
};

struct SelectLocalItem
{
    domain::LocalAssetId asset_;
    domain::QueueItemId  item_;
};

using ApplicationCommand = std::variant<PlayerCommand, SelectLocalItem>;

struct PlayerCommandReply
{
    /* Define the special members in the module implementation for GCC 16.0 module consumers. */
    PlayerCommandReply(domain::OperationId operation, PlayerResult result) noexcept;
    PlayerCommandReply(const PlayerCommandReply&);
    PlayerCommandReply(PlayerCommandReply&&) noexcept;
    PlayerCommandReply& operator=(const PlayerCommandReply&);
    PlayerCommandReply& operator=(PlayerCommandReply&&) noexcept;
    ~PlayerCommandReply() noexcept;

    domain::OperationId operation_;
    PlayerResult        result_;
};

/**
 * @brief Command port called on the composition owner.
 * zh_CN: 同一播放器的命令端口须使用同一个组合根。异步选择期间只允许通过这些端口访问播放器，直到终态交付。
 * zh_CN: 组合根、播放器、本地源与适配器借用的资源必须存活到全部已接收操作结清。
 */
class PlaybackCommands
{
public:
    /** Runs on Audio and relinquishes the output before returning, including on error. */
    using PrepareLocal = std::function<Status(audio::IAudioOutput&, audio::PcmFormat, domain::LocalAssetId,
                                              const domain::OperationContext&, std::stop_token)>;
    using Completion   = std::move_only_function<void(PlayerCommandReply) noexcept>;

    PlaybackCommands(CompositionRoot& root, PlayerService& player, ILocalTrackSource& source, PrepareLocal prepare = {})
        : root_{root}, player_{player}, source_{source}, prepare_{std::move(prepare)}
    {
    }

    PlaybackCommands(const PlaybackCommands&)            = delete;
    PlaybackCommands& operator=(const PlaybackCommands&) = delete;

    [[nodiscard]] PlayerCommandReply submit(ApplicationCommand command, domain::OperationContext context);
    /** Admits one staged local selection per root with a child cancellation scope. Delivers one reply if accepted. */
    [[nodiscard]] Status submit(SelectLocalItem selection, domain::OperationContext context, Completion completion);

private:
    struct Selection;

    CompositionRoot&   root_;
    PlayerService&     player_;
    ILocalTrackSource& source_;
    PrepareLocal       prepare_;
};

} /* namespace tone_ferry::core::application */
