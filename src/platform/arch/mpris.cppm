export module ToneFerry.Platform.Arch.Mpris;

import std;
import ToneFerry.Core.Domain;

export namespace tone_ferry::platform::arch
{
/** en: Public playback status, including the application intent during transitions.
 * zh_CN: 对外播放状态，过渡阶段包含应用层的播放意图。 */
enum class MprisStatus
{
    Stopped,
    Playing,
    Paused
};

/** en: Owned projection for one application snapshot. Supply only public display text. A missing
 * duration is unknown. Change seekSerial_ only for a completed discontinuity, with its new position.
 * zh_CN: 持有一次应用快照的投影。只传公开显示文本。缺少时长表示未知。
 * 仅在位置跳变已完成时变更 seekSerial_，同时提供新位置。 */
struct MprisState
{
    MprisStatus                              status_{MprisStatus::Stopped};
    std::optional<core::domain::QueueItemId> item_{};
    std::string                              title_{};
    std::optional<std::uint32_t>             durationMs_{};
    std::uint32_t                            positionMs_{};
    core::domain::PlaybackOptions            options_{};
    bool                                     canControl_{};
    bool                                     canPlay_{};
    bool                                     canPause_{};
    bool                                     canSeek_{};
    bool                                     canGoNext_{};
    bool                                     canGoPrevious_{};
    std::uint64_t                            seekSerial_{};

    /** en: Compare the complete projection including position and discontinuity.
     * zh_CN: 比较完整投影，含位置及跳变序号。 */
    bool operator==(const MprisState&) const = default;
};

/** en: Root, player and writable property requests, all delivered on the Qt owner thread.
 * zh_CN: 基础接口、播放接口和可写属性请求，均在 Qt 拥有者线程交付。 */
enum class MprisAction
{
    Raise,
    Quit,
    Play,
    Pause,
    PlayPause,
    Stop,
    Next,
    Previous,
    Seek,
    SetPosition,
    OpenUri,
    Options
};

/** en: Seek carries a signed delta. SetPosition carries the requested queue ID and absolute time.
 * The owner checks capability, identity and bounds atomically. OpenUri still needs local file validation.
 * Options carries one typed change.
 * zh_CN: Seek 携带有符号偏移，SetPosition 携带目标队列项和绝对位置。
 * 拥有者在同一操作中复核能力、身份和边界。OpenUri 仍须校验本地文件。Options 仅携带一项变更。 */
struct MprisCommand
{
    MprisAction                              action_;
    std::int64_t                             microseconds_{};
    std::optional<core::domain::QueueItemId> item_{};
    std::string                              uri_{};
    core::domain::PlaybackOptionsPatch       options_{};
};

/** en: Session bus service independent of the instance lock. Own and destroy on the Qt application thread.
 * zh_CN: 独立于实例锁的会话总线服务，在 Qt 应用线程持有和销毁。 */
class Mpris
{
public:
    /** en: Register without queuing. Missing bus or a name conflict disables only this service.
     * Both callbacks run synchronously on the owner, must not block or destroy this object, and
     * must keep borrowed dependencies alive through stop_accepting().
     * zh_CN: 不排队注册。总线缺失或名称冲突只停用此服务。两个回调均在拥有者线程同步运行，
     * 不得阻塞或销毁此对象，借用的依赖须存活到 stop_accepting() 完成。 */
    [[nodiscard]] static core::domain::Result<std::unique_ptr<Mpris>>
    listen(std::function<MprisState()> read, std::function<core::domain::Result<void>(MprisCommand)> dispatch);

    /** en: After owner-thread delivery, publish changed properties and completed seeks. No extra polling.
     * zh_CN: 拥有者线程交付后发布变化属性和已完成的定位，不另行轮询。 */
    void refresh();

    /** en: Before shutdown reject subsequent requests and stop reading the projection. Idempotent.
     * zh_CN: 关停前拒绝后续请求并停止读取投影。可重复调用。 */
    void stop_accepting() noexcept;

    /** en: Unregister the service and release callbacks before destroying the application.
     * zh_CN: 在销毁应用前注销服务并释放回调。 */
    ~Mpris();
    Mpris(const Mpris&)            = delete;
    Mpris& operator=(const Mpris&) = delete;

private:
    struct Listener;
    explicit Mpris(std::unique_ptr<Listener> listener);
    std::unique_ptr<Listener> listener_;
};
} /* namespace tone_ferry::platform::arch */
