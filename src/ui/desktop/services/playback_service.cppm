export module ToneFerry.UI.Desktop.PlaybackService;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.LocalPlaybackSession;

export namespace tone_ferry::ui::desktop
{

/** en: Synchronous owner-thread commands of the local application facade; admission errors retain their original status.
 * zh_CN: 本地应用门面的拥有者线程同步命令；保留原始准入错误。 */
template <typename T>
concept PlaybackTransport =
    requires(T& t, std::filesystem::path path, std::string title, platform::arch::LocalFileLifetime lifetime,
             std::optional<core::domain::QueueItemId> item, std::uint32_t ms,
             std::optional<std::filesystem::path> lyrics) {
        {
            t.open_file(std::move(path), std::move(title), lifetime, std::move(lyrics),
                        std::vector<std::filesystem::path>{})
        } -> std::same_as<core::application::Status>;
        { t.pause() } -> std::same_as<core::application::Status>;
        { t.resume() } -> std::same_as<core::application::Status>;
        { t.resume_restored() } -> std::same_as<core::application::Status>;
        { t.play_restored_from_start() } -> std::same_as<core::application::Status>;
        { t.update_options(core::domain::PlaybackOptionsPatch{}) } -> std::same_as<core::application::Status>;
        { t.next() } -> std::same_as<core::application::Status>;
        { t.previous() } -> std::same_as<core::application::Status>;
        { t.stop() } -> std::same_as<core::application::Status>;
        { t.seek_by(std::int64_t{}, *item) } -> std::same_as<core::application::Status>;
        { t.seek(ms, item) } -> std::same_as<core::application::Status>;
    };

/** en: Owner-thread access to committed queue rows and queue edits; the existing session implements this port.
 * zh_CN: 在拥有者线程读取已提交的队列行及提交队列编辑；现有会话实现此端口。 */
template <typename T>
concept QueueTransport =
    requires(T& service, const T& reader, core::domain::QueueItemId item, core::domain::TrackId track,
             std::filesystem::path path, std::string title, core::application::QueueInsertion insertion,
             std::optional<std::filesystem::path> lyrics) {
        { reader.queue() } -> std::same_as<std::vector<platform::arch::LocalQueueRowView>>;
        { service.play_queued(item) } -> std::same_as<core::application::Status>;
        { service.clear_queue(core::domain::AggregateRevision{}) } -> std::same_as<core::application::Status>;
        { service.remove_queued(item) } -> std::same_as<core::application::Status>;
        {
            service.queue_file(std::move(path), std::move(title), insertion, std::move(lyrics))
        } -> std::same_as<core::application::Status>;
        { service.use_favorite(track, true) } -> std::same_as<core::application::Status>;
        {
            service.reselect_favorite(track, std::move(path), std::move(lyrics))
        } -> std::same_as<core::application::Status>;
    };

/** en: Non-throwing completion for an owner-thread lyrics offset request.
 * zh_CN: 拥有者线程歌词偏移请求的不抛异常回调。 */
using LyricsOffsetCompletion = std::move_only_function<void(core::application::Status) noexcept>;

/** en: Submitted lyrics work finishes once on the owner thread after admission; rejection never calls completion.
 * zh_CN: 歌词工作获准后在拥有者线程完成一次；准入拒绝时不调用回调。 */
template <typename T>
concept LyricsTransport =
    requires(T& service, platform::arch::LocalPlaybackSession::LyricsCompletion read, LyricsOffsetCompletion write,
             platform::arch::LocalLyricsSelection selection, std::int32_t offsetMs) {
        { service.load_current_lyrics(std::move(read)) } -> std::same_as<core::application::Status>;
        {
            service.set_current_lyrics_offset(selection, offsetMs, std::move(write))
        } -> std::same_as<core::application::Status>;
    };

} /* namespace tone_ferry::ui::desktop */
