export module ToneFerry.Core.Domain;

import std;

export import :Identity;
export import :ServiceError;
export import :MediaVariant;
export import :OperationContext;

export namespace tone_ferry::core::domain
{

/** en: Owned display metadata for a saved track. This ID and title grant no access to media.
 * zh_CN: 已保存曲目的自有显示信息。标识和标题不授予媒体访问权限。 */
struct LocalLibraryTrack
{
    TrackId     track_;
    std::string title_;
};

/** en: One committed library view, newest first, with at most 50 recent plays. The settings revision
 * guards privacy edits. Recent plays may contain repeated tracks.
 * zh_CN: 同一份已提交的资料库视图，按最新优先排列，最多包含 50 次最近播放。设置修订号保护隐私设置变更。
 * 最近播放可包含同一曲目的多次记录。 */
struct LocalLibrarySnapshot
{
    bool                           recordPlayHistory_{true};
    std::int64_t                   settingsRevision_{};
    std::vector<LocalLibraryTrack> favorites_;
    std::vector<LocalLibraryTrack> recentPlays_;
};

/**
 * @brief Returns the configured project name.
 * zh_CN: 返回项目名称；视图在整个进程生命周期内有效。
 */
[[nodiscard]] std::string_view project_name() noexcept;
/**
 * @brief Returns the configure-time project version.
 * zh_CN: 返回配置时由 CMake 注入的版本，不读取运行时文件。
 */
[[nodiscard]] std::string_view project_version() noexcept;

} /* namespace tone_ferry::core::domain */
