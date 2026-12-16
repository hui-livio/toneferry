export module ToneFerry.UI.Desktop.PlaybackStage;

import std;
import ToneFerry.UI.Desktop.PlaybackViewModel;
import ToneFerry.Platform.Arch.LocalPlaybackSession;

extern "C++"
{
    class QWidget;
    class QBrush;
    class QSlider;
    class QPushButton;
    class QCheckBox;
    class QTimer;
    class QVBoxLayout;
    class QBoxLayout;
    class QString;
}

export namespace tone_ferry::ui::desktop::view_detail
{
/** en: The stage borrows the shell and shared VM on the UI thread. Bind all callbacks before setup;
 * the queue must be available by setup, and no callback may destroy the stage synchronously.
 * zh_CN: 舞台在 UI 线程借用窗口和共享 VM。装配前须绑定全部回调并准备好队列，
 * 回调不得同步销毁舞台。 */
struct StageHost
{
    QWidget&                                                 window_;
    PlaybackViewModel<platform::arch::LocalPlaybackSession>& playback_;
    QSlider&                                                 progress_;
    QPushButton&                                             pause_;
    QTimer&                                                  pump_;
    const bool&                                              closing_;
    std::function<QWidget&()>                                queuePanel_;
    std::function<void(bool, bool)>                          showStageQueue_;
    std::function<void(bool)>                                setStageActive_;
    std::function<void()>                                    pollSnapshot_;
    std::function<void(const QString&)>                      showStatus_;
};

/** en: All calls run on the UI thread. Widget references are borrowed until destruction.
 * zh_CN: 所有调用均在 UI 线程执行。控件引用只借用至舞台销毁。 */
class PlaybackStage
{
public:
    /** en: Release stage controls before the parent window.
     * zh_CN: 在父窗口销毁之前释放舞台控件。 */
    virtual ~PlaybackStage() = default;

    /** en: The stage root, shared with shell layout and focus management.
     * zh_CN: 舞台根控件，供窗口布局与焦点管理借用。 */
    virtual QWidget& widget() = 0;
    /** en: The content disabled while the queue overlay is open.
     * zh_CN: 队列浮层打开期间需禁用的内容区。 */
    virtual QWidget& content() = 0;
    /** en: The nonmodal source panel, used to pin playback controls.
     * zh_CN: 非模态来源面板，供判断播放栏是否保持可见。 */
    virtual QWidget& source_panel() = 0;
    /** en: The nonmodal lyrics panel, shared with queue and playback controls.
     * zh_CN: 非模态歌词面板，供队列与播放栏借用。 */
    virtual QWidget& lyrics_panel() = 0;
    /** en: The stage entry mounted on the shared transport strip.
     * zh_CN: 安装在共享控制栏上的舞台入口。 */
    virtual QPushButton& open_button() = 0;
    /** en: Safe focus target when the active item disappears.
     * zh_CN: 当前项消失时可供焦点回退的入口。 */
    virtual QPushButton& close_button() = 0;
    /** en: Borrow the reduced-motion editor for appearance synchronization.
     * zh_CN: 借用减少动效控件以同步外观偏好。 */
    virtual QCheckBox& reduce_motion() = 0;
    /** en: Mount once after constructing the queue. Both layouts must outlive this component.
     * zh_CN: 队列构造后挂载一次，两个布局均须长于组件寿命。 */
    virtual void setup_fullscreen(QVBoxLayout& shell, QBoxLayout& player) = 0;
    /** en: Change the playback view without changing playback. Borrow opener for focus restoration.
     * zh_CN: 只切换播放视图，不改变播放；借用入口以恢复焦点。 */
    virtual void show_fullscreen(bool visible, QWidget* opener = nullptr) = 0;
    /** en: Hide or reveal the local source, optionally restoring focus to the source button.
     * zh_CN: 显隐本地来源，按需恢复焦点至来源按钮。 */
    virtual void show_stage_source(bool visible, bool restoreFocus = true) = 0;
    /** en: Dismiss lyrics controls and restore focus before another panel opens.
     * zh_CN: 其他面板打开前收起歌词控件并恢复焦点。 */
    virtual void close_lyrics_settings() = 0;
    /** en: Replace the source summary with the latest application message.
     * zh_CN: 用应用最新消息替换来源摘要。 */
    virtual void set_source_state(const QString& summary) = 0;
    /** en: Display one saved queue source or clear the previous source when saved is false.
     * zh_CN: 显示一条已保存队列来源，未保存时清除上一条来源。 */
    virtual void set_queue_source(bool saved, const QString& title) = 0;
    /** en: Copy the resolved display title, hiding the source entry if no track exists.
     * zh_CN: 复制已解析的显示标题，无曲目时隐藏来源入口。 */
    virtual void set_title(const QString& displayTitle, bool hasTrack) = 0;
    /** en: Recompute elision after font or geometry changes.
     * zh_CN: 字体或尺寸变化后重新计算标题省略。 */
    virtual void update_stage_title() = 0;
    /** en: Refresh lyrics from the committed VM state; schedule polling only for admitted requests.
     * zh_CN: 按已提交的 VM 状态更新歌词，仅为已受理请求安排轮询。 */
    virtual void refresh_fullscreen() = 0;
    /** en: Apply the current theme brushes to the active lyric.
     * zh_CN: 将当前主题画刷应用于高亮歌词。 */
    virtual void set_highlight(const QBrush& ink, const QBrush& surface) = 0;
    /** en: Recompute lyrics size from the window font and the independent reader scale.
     * zh_CN: 从窗口字体和独立阅读比例重新计算歌词字号。 */
    virtual void update_lyrics_font() = 0;
    /** en: Stop lyric following before the session stops. Safe to repeat.
     * zh_CN: 会话停止前终止歌词跟随，可重复调用。 */
    virtual void shutdown() = 0;
};

/** en: Construct on the UI thread. The caller owns the result; borrowed host objects outlive it.
 * zh_CN: 在 UI 线程构造，调用者拥有返回对象，借用的宿主对象须比舞台长寿。 */
[[nodiscard]] std::unique_ptr<PlaybackStage> make_playback_stage(StageHost host);
} /* namespace tone_ferry::ui::desktop::view_detail */
