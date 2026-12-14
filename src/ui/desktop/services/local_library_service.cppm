export module ToneFerry.UI.Desktop.LocalLibraryService;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.LocalPlaybackSession;

export namespace tone_ferry::ui::desktop
{

/** en: Read the committed local collection and recent plays without modifying them.
 * zh_CN: 读取已提交的本地收藏及最近播放，不修改数据。 */
struct LoadLocalLibrary
{
};

/** en: Change favorite membership by stable track ID; this does not change the queue.
 * zh_CN: 按稳定曲目标识修改收藏，不改变队列。 */
struct SetLocalFavorite
{
    core::domain::TrackId track_;
    bool                  favorite_{};
};

/** en: Update the history preference only if the submitted settings revision still matches.
 * zh_CN: 仅在提交的设置修订号仍匹配时修改历史记录偏好。 */
struct SetLocalHistory
{
    bool         enabled_{};
    std::int64_t revision_{};
};

/** en: Clear existing play history without changing its recording preference.
 * zh_CN: 清空已有播放历史，不改变记录偏好。 */
struct ClearLocalHistory
{
};

/** en: Typed owner-thread library intents; domain failures travel through Status and the completion.
 * zh_CN: 拥有者线程上的强类型曲库意图；领域失败经 Status 和完成回调交付。 */
using LocalLibraryCommand = std::variant<LoadLocalLibrary, SetLocalFavorite, SetLocalHistory, ClearLocalHistory>;

/** en: Desktop library capability over the existing session; owns no database, queue or worker.
 * zh_CN: 基于现有会话的桌面曲库能力；不拥有数据库、队列或工作线程。 */
class LocalLibraryService
{
public:
    /** en: Borrow the session, which must outlive the service. Use both on their owner thread.
     * zh_CN: 借用会话，会话必须比服务长寿；两者均在拥有者线程使用。 */
    explicit LocalLibraryService(platform::arch::LocalPlaybackSession& session) noexcept : session_{session}
    {
    }

    /** en: Submit one command. A rejection is synchronous; admitted commands keep the session's callback contract.
     * zh_CN: 提交一条命令。拒绝同步返回；已受理的命令遵循会话的回调契约。 */
    [[nodiscard]] core::application::Status submit(const LocalLibraryCommand&                              command,
                                                   platform::arch::LocalPlaybackSession::LibraryCompletion completion)
    {
        return std::visit(
            [&](const auto& request) {
                using Request = std::remove_cvref_t<decltype(request)>;
                if constexpr (std::same_as<Request, LoadLocalLibrary>)
                    return session_.load_local_library(std::move(completion));
                else if constexpr (std::same_as<Request, SetLocalFavorite>)
                    return session_.set_local_favorite(request.track_, request.favorite_, std::move(completion));
                else if constexpr (std::same_as<Request, SetLocalHistory>)
                    return session_.set_play_history_enabled(request.enabled_, request.revision_,
                                                             std::move(completion));
                else
                {
                    static_assert(std::same_as<Request, ClearLocalHistory>);
                    return session_.clear_play_history(std::move(completion));
                }
            },
            command);
    }

private:
    platform::arch::LocalPlaybackSession& session_;
};

} /* namespace tone_ferry::ui::desktop */
