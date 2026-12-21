export module ToneFerry.UI.Desktop.SettingsPage;

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.LocalPlaybackSession;

import ToneFerry.UI.Desktop.ViewTypes;

export namespace tone_ferry::ui::desktop::view_detail
{

/** en: The UI thread owns the host and its references for the page's entire lifetime. All callbacks
 * run synchronously on that thread. Apply callbacks update window-wide effects only; the settings
 * page owns persistence, focus recovery and its own controls. The menu is populated before setup.
 * zh_CN: 宿主及借用对象在页面存活期间由 UI 线程持有。所有回调在该线程同步执行。应用偏好的回调
 * 仅负责窗口级效果，设置页负责持久化、焦点恢复及其控件。初始化页面前须填充菜单。 */
struct SettingsHost
{
    platform::arch::LocalPlaybackSession&                    session_;
    QWidget&                                                 window_;
    QPushButton&                                             open_;
    QPushButton&                                             toggle_;
    QPushButton&                                             openDevices_;
    QPushButton&                                             skin_;
    QComboBox&                                               fontScale_;
    QLabel&                                                  fontScaleStatus_;
    QLabel&                                                  status_;
    QCheckBox&                                               reduceStageMotion_;
    std::array<QAction*, 4>&                                 themeActions_;
    std::function<void()>                                    showSettings_;
    std::function<void()>                                    pollIfIdle_;
    std::function<void()>                                    pollDiagnosticsIfIdle_;
    std::function<void()>                                    arrangePlayer_;
    std::function<void()>                                    parkFocus_;
    std::function<void(const QString&)>                      showStatus_;
    std::function<void(const QString&)>                      setSourceSummary_;
    std::function<void(core::domain::AppearancePreferences)> applyAppearance_;
    std::function<void(int)>                                 applyScale_;
    std::function<bool()>                                    outputUnavailable_;
    std::function<bool()>                                    sourcePending_;
};

/** en: UI-thread-only page. Destroy it before the containing window and its tab host.
 * zh_CN: 仅在 UI 线程使用；在窗口及其页签容器之前销毁本页面。 */
class SettingsPage
{
public:
    /** en: Releases page widgets; call stop before the session is shut down.
     * zh_CN: 释放页面控件；会话关停前调用 stop。 */
    virtual ~SettingsPage() = default;

    /** en: Borrow the page root for mounting; the caller must never delete it.
     * zh_CN: 借用页面根控件用于挂载，调用方不得删除。 */
    [[nodiscard]] virtual QWidget& widget() = 0;

    /** en: Bind the host and build all four categories once, after the home and menu controls are ready.
     * zh_CN: 首页及菜单控件就绪后，绑定宿主并构造四个分类，仅调用一次。 */
    virtual void setup_settings() = 0;

    /** en: Apply startup availability before restoring persisted values.
     * zh_CN: 在恢复持久化设置前应用启动可用状态。 */
    virtual void set_startup(bool started, bool canEditScale) = 0;

    /** en: Stop polling and ignore late receipts. Safe to repeat on shutdown.
     * zh_CN: 停止轮询并忽略迟到回执，关停时可重复调用。 */
    virtual void stop() = 0;

    /** en: Show category 0–3 and focus its entry; ignore invalid categories or shutdown.
     * zh_CN: 打开分类 0 至 3 并聚焦入口，忽略无效分类及关停期间的请求。 */
    virtual void open_settings(int category) = 0;

    /** en: Refresh device details and refresh diagnostics if that category is active.
     * zh_CN: 更新设备详情；诊断分类处于活动状态时顺带刷新。 */
    virtual void refresh_device_settings() = 0;

    /** en: Refresh the bounded diagnostic summary from the current session snapshot.
     * zh_CN: 根据当前会话快照刷新限定字段的诊断摘要。 */
    virtual void refresh_diagnostics() = 0;

    /** en: Show registration failures in Diagnostics on the UI thread. Never include bus data in copied text.
     * zh_CN: 在 UI 线程将注册失败显示在诊断页，复制摘要不含总线信息。 */
    virtual void set_bus_availability(bool forwarding, bool media) = 0;

    /** en: Project provider availability to the settings page and the host's source summary.
     * zh_CN: 将音源可用状态投影到设置页及宿主摘要。 */
    virtual void refresh_settings_source() = 0;

    /** en: Apply an already committed snapshot without saving it again.
     * zh_CN: 应用已提交快照，不重复写入。 */
    virtual void apply_appearance(core::domain::AppearancePreferences committed) = 0;

    /** en: Request an asynchronous theme change by menu index 0–3; invalid indices are ignored.
     * zh_CN: 按菜单序号 0 至 3 异步请求主题修改，无效序号被忽略。 */
    virtual void choose_theme(int index) = 0;

    /** en: Mirror resolved motion policy without changing the stored preference.
     * zh_CN: 显示解析后的动效策略，不改写偏好。 */
    virtual void sync_motion(bool disabled) = 0;

    /** en: Refresh both switch captions using the host's active foreground color.
     * zh_CN: 使用宿主当前的前景色更新两个开关的状态文案。 */
    virtual void apply_caption_color(const QColor& foreground) = 0;

    /** en: Recompute control typography after a window font change.
     * zh_CN: 窗口字体变化后重新计算控件字号。 */
    virtual void update_settings_fonts() = 0;

    /** en: Apply a saved or preview scale of 100–200 percent without posting a write.
     * zh_CN: 应用已保存或预览的 100 至 200 百分比字号，不提交写请求。 */
    virtual void apply_font_scale(int percent) = 0;

    /** en: Save the selected scale and report errors on the initiating surface.
     * After a failed startup, only preview the scale for the lifetime of this window.
     * zh_CN: 保存选中的字号，在发起操作的界面报告失败。启动失败后仅在当前窗口内预览字号。 */
    virtual void save_font_scale(int percent) = 0;
};

/** en: Construct an unmounted page on the UI thread. The caller owns the result; the page
 * stores the host by value and borrows all referenced objects until destruction.
 * zh_CN: 在 UI 线程创建未挂载页面。返回值归调用方所有；页面按值保存宿主并借用其引用对象直至销毁。 */
[[nodiscard]] std::unique_ptr<SettingsPage> make_settings_page(SettingsHost host);

} /* namespace tone_ferry::ui::desktop::view_detail */
