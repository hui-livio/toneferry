export module ToneFerry.UI.Desktop.RouteNavigation;

import std;
import ToneFerry.UI.Desktop.ViewTypes;

export namespace tone_ferry::ui::desktop::view_detail
{
/** en: UI-thread selection visuals for a vertical group of independently focusable route buttons.
    zh_CN: 在 UI 线程管理一组可独立聚焦的纵向路由按钮的选中效果。 */
class RouteNavigation
{
public:
    /** en: Destroy on the UI thread before the host and buttons.
        zh_CN: 在 UI 线程中先于宿主和按钮销毁。 */
    virtual ~RouteNavigation() = default;

    /** en: Reflect a committed route using a registered button. Reselecting keeps the current transition.
        zh_CN: 用已登记的按钮反映已提交的路由。重复选中时保留当前过渡。 */
    virtual void select(QPushButton& button) = 0;

    /** en: Finish the transition immediately before changing the rail layout.
        zh_CN: 改变导航布局前立即完成过渡。 */
    virtual void settle() = 0;
};

/** en: On the UI thread, borrow direct child buttons and their host until the returned component is destroyed.
    zh_CN: 在 UI 线程借用宿主及其直接子按钮，直至返回的组件销毁。 */
[[nodiscard]] std::unique_ptr<RouteNavigation> make_route_navigation(QWidget&                      host,
                                                                     std::span<QPushButton* const> buttons);
}  // namespace tone_ferry::ui::desktop::view_detail
