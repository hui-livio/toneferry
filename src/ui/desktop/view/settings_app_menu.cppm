module ToneFerry.UI.Desktop.SettingsPage:AppMenu;

import ToneFerry.UI.Desktop.ViewTypes;

namespace tone_ferry::ui::desktop::view_detail
{
/* en: The settings content owns the menu. The window and its open action outlive that content.
 * zh_CN: 设置页内容持有菜单，窗口和打开按钮的生命周期覆盖设置页。 */
QPushButton* make_settings_menu(QWidget* content, QWidget& window, QPushButton& open);
} /* namespace tone_ferry::ui::desktop::view_detail */
