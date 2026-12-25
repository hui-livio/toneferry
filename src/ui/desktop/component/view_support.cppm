export module ToneFerry.UI.Desktop.ViewSupport;

import std;
import ToneFerry.Core.Domain;

import ToneFerry.UI.Desktop.ViewTypes;

export namespace tone_ferry::ui::desktop::view_detail
{
/** en: Bind one or two read-only Fluent lists once on the UI thread. The first owns the
 * returned model and must outlive the optional second view. Update labels through the model.
 * Each view keeps independent selection, local focus colors and motion policy connections.
 * zh_CN: 在 UI 线程一次绑定一至两个只读 Fluent 列表。首个视图拥有返回的模型，须比可选的第二个视图长寿。
 * 通过模型更新曲名。各视图独立管理选择、局部焦点颜色和动效策略连接。 */
[[nodiscard]] QStringListModel& bind_track_lists(fluent::collections::ListView& first, const QString& name,
                                                 fluent::collections::ListView* second = nullptr);

/** en: UI-thread binding for a single recent plays list. The view owns its model and signal connections.
 * zh_CN: 在 UI 线程绑定一份最近播放列表。视图拥有模型和信号连接。 */
class RecentPlayRows
{
public:
    /** en: Bind once to a borrowed Fluent view that outlives this object. Update its model only through this binding.
     * zh_CN: 仅绑定一次，借用的 Fluent 视图须比本对象长寿。绑定后只能通过本对象更新模型。 */
    explicit RecentPlayRows(fluent::collections::ListView& view);
    RecentPlayRows(const RecentPlayRows&)            = delete;
    RecentPlayRows& operator=(const RecentPlayRows&) = delete;

    /** en: Copy up to 50 ordered, distinct tracks on the UI thread. Restore only the same selected ID.
     * An empty span forgets the reading position. No playback or focus change is requested.
     * zh_CN: 在 UI 线程复制最多 50 首已排序且去重的曲目，仅恢复相同标识的选中项。
     * 空列表清除阅读位置，不请求播放或改变焦点。 */
    void update(std::span<const core::domain::LocalLibraryTrack> tracks);

    /** en: On the UI thread hide the outgoing list, forget its focus and clear its tracks.
     * Keep empty rows available to pending accessibility queries until the next update.
     * zh_CN: 在 UI 线程隐藏离开页面的列表，清除焦点记录和曲目信息。
     * 保留空行供尚未完成的无障碍查询使用，直至下次更新。 */
    void leave_page();

private:
    fluent::collections::ListView&     view_;
    QStringListModel* const            model_;
    std::vector<core::domain::TrackId> ids_;
};

/** en: Attach or update a Fluent hint on a borrowed UI-thread widget. Empty text clears the hint.
 * zh_CN: 在 UI 线程为借用控件挂载或更新 Fluent 提示，空文本清除提示。 */
void set_tooltip(QWidget& target, const QString& message);

/** en: Apply a bundled SVG to a borrowed Fluent button on the UI thread. Keep text if loading fails.
 * zh_CN: 在 UI 线程为借用的 Fluent 按钮应用内置 SVG，加载失败时保留文字。 */
void playback_icon(QPushButton& button, const char* name, bool active = false);

/** en: Translate a non-null literal in the local player's context on the UI thread.
    zh_CN: 在 UI 线程按本地播放器上下文翻译非空字符串常量。 */
[[nodiscard]] QString text(const char* message);

/** en: Create a window-owned Fluent menu on the UI thread. The anchor lives in that window.
 * Before each opening, prepare updates action availability and returns the initial menu action.
 * zh_CN: 在 UI 线程创建窗口持有的 Fluent 菜单，锚点属于该窗口。
 * 每次展开前由 prepare 更新操作可用性并返回初始高亮项。 */
[[nodiscard]] QMenu* make_anchored_menu(QWidget& window, QPushButton& anchor, std::function<QAction*(QMenu&)> prepare);

/** en: Format elapsed milliseconds as minutes and seconds.
    zh_CN: 将已播放毫秒数格式化为分秒。 */
[[nodiscard]] QString playback_time(std::uint32_t milliseconds);

/** en: Update a borrowed status label on the UI thread and announce its message to assistive technology.
 * zh_CN: 在界面线程更新借用的状态标签，并向辅助技术播报消息。 */
void announce_status(QLabel& label, const QString& message);

/** en: Only a missing or changed local file should redirect focus to reselection.
    zh_CN: 仅本地文件缺失或变化时将焦点转向重新选择。 */
[[nodiscard]] bool needs_file_reselection(core::domain::ErrorCode code, std::string_view messageKey);

/** en: Map a service failure to a UI message without exposing the original path.
    zh_CN: 将服务失败映射到界面提示，不暴露原文件路径。 */
[[nodiscard]] QString playback_error(core::domain::ErrorCode code, std::string_view messageKey = {},
                                     bool canRestartSaved = false);

/** en: Set the borrowed Fluent button's role on the UI thread.
    zh_CN: 在 UI 线程设置借用的 Fluent 按钮角色。 */
void accent_button(fluent::basicinput::Button& button, bool primary = true);

/** en: Return a parent-owned route button with separate keyboard and accessibility focus visuals.
    zh_CN: 返回由父控件拥有、区分键盘和无障碍焦点样式的路由按钮。 */
[[nodiscard]] QPushButton* make_route_button(const QString& title, QWidget* parent);

/** en: Create a Fluent card owned by its UI parent.
    zh_CN: 创建由界面父控件拥有的 Fluent 卡片。 */
[[nodiscard]] QFrame* card(QWidget* parent);

/** en: Create a parent-owned subtitle or page title using the current Fluent font scale.
    zh_CN: 按当前 Fluent 字号创建由父控件拥有的副标题或页面标题。 */
[[nodiscard]] QLabel* section_title(const QString& title, QWidget* parent, bool large = false);

/** en: Refresh a borrowed frame after changing its boolean style property on the UI thread.
    zh_CN: 在 UI 线程修改借用控件的布尔样式属性后刷新。 */
void set_frame_state(QWidget& frame, const char* property, bool value);

/** en: On the UI thread scale the window and Fluent roles from the original font at 100–200 percent.
    zh_CN: 在 UI 线程按 100% 至 200% 比例从原始字体缩放窗口和 Fluent 字体角色。 */
void scale_window_font(QWidget& window, const QFont& baseline, int percent);

/** en: Resolve labels, buttons and menu metrics after the window font changes. Both widgets are borrowed.
    zh_CN: 窗口字体变化后刷新标签、按钮和菜单度量。两个控件均为借用。 */
void refresh_control_fonts(QWidget& window, QWidget& stage);

/** en: Apply the active UI theme and return the matching palette for child components.
    zh_CN: 应用当前界面主题，并返回供子组件使用的调色板。 */
[[nodiscard]] QPalette apply_desktop_theme(QWidget& window, const QString& name, bool stageVisible);

/** en: UI-thread lifetime of the stage's event filter and fade animation.
    zh_CN: 在 UI 线程管理舞台事件过滤器和淡出动画的生命周期。 */
class StageControls
{
public:
    virtual ~StageControls() = default;
    /** en: Leaving the stage immediately restores the controls.
        zh_CN: 退出舞台时立即恢复控制栏。 */
    virtual void set_active(bool active) = 0;
    /** en: Pin the strip while a pending action or an error needs attention.
        zh_CN: 待完成操作或错误需要关注时保持控制栏可见。 */
    virtual void keep_for_status(bool keep) = 0;
    /** en: Apply the saved accessibility preference independently of OS tools.
        zh_CN: 应用已保存的无障碍偏好，与系统辅助工具独立。 */
    virtual void set_accessibility_mode(bool enabled) = 0;
};

/** en: Build after mounting the stage. A checked motion button keeps controls visible. Destroy before borrowed widgets.
    zh_CN: 挂载舞台后创建，动效按钮选中时保持控制栏可见，在借用控件之前销毁。 */
[[nodiscard]] std::unique_ptr<StageControls> make_stage_controls(QWidget& owner, QWidget& slot, QWidget& frame,
                                                                 QWidget& stage, std::array<QWidget*, 3> panels,
                                                                 QPushButton& reduceMotion);
} /* namespace tone_ferry::ui::desktop::view_detail */
