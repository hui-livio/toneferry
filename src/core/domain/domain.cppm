export module ToneFerry.Core.Domain;

import std;

export import :Identity;
export import :ServiceError;
export import :MediaVariant;
export import :OperationContext;

export namespace tone_ferry::core::domain
{

/** en: Inclusive absolute limit for a persisted user lyrics offset, in milliseconds.
 * zh_CN: 持久化用户歌词偏移的绝对值上限（含端点），单位为毫秒。 */
inline constexpr std::int32_t kMaxLyricsOffsetMs{10'000};

/** en: Explicit desktop appearance selections; System follows the platform's default.
 * zh_CN: 桌面外观选项；System 跟随平台默认。 */
enum class AppearanceTheme : std::uint8_t
{
    System,
    Light,
    Dark,
    HighContrast
};

/** en: Stored motion preference. On reduces motion, Off allows it, System follows the platform.
 * zh_CN: 保存的动效偏好。On 减少动效，Off 允许动效，System 跟随平台。 */
enum class ReducedMotion : std::uint8_t
{
    System,
    On,
    Off
};

/** en: Committed appearance values; absent database keys use these defaults.
 * zh_CN: 已提交的外观值；数据库缺键时使用这些默认值。 */
struct AppearancePreferences
{
    AppearanceTheme theme_{AppearanceTheme::System};
    ReducedMotion   motion_{ReducedMotion::System};
    /** en: Opt in to enhanced focus indicators and persistent stage controls, independently of OS assistive tools.
     * zh_CN: 显式启用增强焦点提示及常驻舞台控制栏，独立于操作系统辅助工具。 */
    bool accessibilityMode_{};

    bool operator==(const AppearancePreferences&) const = default;
};

/** en: Repeat One affects natural completion only; explicit navigation still follows queue order.
 * zh_CN: 单曲循环仅影响自然结束，显式导航仍按队列顺序。 */
enum class RepeatMode : std::uint8_t
{
    Off,
    All,
    One
};

/** en: Committed playback preferences; mute and zero volume are independent. Gains are finite in [0,1].
 * zh_CN: 已提交的播放设置，静音与零音量相互独立；增益为 [0,1] 内有限值。 */
struct PlaybackOptions
{
    RepeatMode repeat_{RepeatMode::Off};
    bool       shuffle_{};
    float      volume_{1.0F};
    bool       muted_{};
    float      lastNonzeroVolume_{0.5F};
    bool operator==(const PlaybackOptions&) const = default;
};

/** en: Explicit optional changes, applied atomically. A nonzero volume unmutes; unmuting zero restores the last nonzero gain.
 * zh_CN: 显式可选变更，原子应用；非零音量解除静音，取消零音量静音时恢复最近非零值。 */
struct PlaybackOptionsPatch
{
    std::optional<RepeatMode> repeat_{};
    std::optional<bool>       shuffle_{};
    std::optional<float>      volume_{};
    std::optional<bool>       muted_{};
};

/** en: Validate and apply a patch without mutation on error; no-op unmute preserves a deliberate zero volume.
 * zh_CN: 校验并应用变更，错误不修改原值；重复取消静音保留主动设置的零音量。 */
[[nodiscard]] inline Result<PlaybackOptions> apply_playback_options(PlaybackOptions before, PlaybackOptionsPatch patch)
{
    if ((patch.repeat_ && *patch.repeat_ != RepeatMode::Off && *patch.repeat_ != RepeatMode::All &&
         *patch.repeat_ != RepeatMode::One) ||
        (patch.volume_ && (!std::isfinite(*patch.volume_) || *patch.volume_ < 0 || *patch.volume_ > 1)))
        return std::unexpected(ServiceError{
            .code_ = ErrorCode::InvalidArgument, .messageKey_ = "player.invalidOptions", .safeDetails_ = {}});
    if (patch.repeat_)
        before.repeat_ = *patch.repeat_;
    if (patch.shuffle_)
        before.shuffle_ = *patch.shuffle_;
    if (patch.volume_)
    {
        before.volume_ = *patch.volume_;
        if (*patch.volume_ > 0)
        {
            before.lastNonzeroVolume_ = *patch.volume_;
            before.muted_             = false;
        }
    }
    if (patch.muted_)
    {
        if (!*patch.muted_ && before.muted_ && before.volume_ == 0)
            before.volume_ = before.lastNonzeroVolume_;
        before.muted_ = *patch.muted_;
    }
    return before;
}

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
