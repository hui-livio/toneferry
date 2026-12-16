module;

#include <QAction>
#include <QPushButton>
#include <FluentQt/components/basicinput/Button.h>
#include <FluentQt/components/dialogs_flyouts/ContentDialog.h>
#include <FluentQt/components/menus_toolbars/Menu.h>
#include <FluentQt/components/textfields/Label.h>

module ToneFerry.UI.Desktop.SettingsPage:AppMenu;

import std;
import ToneFerry.Core.Domain;
import ToneFerry.UI.Desktop.ViewSupport;

namespace tone_ferry::ui::desktop::view_detail
{
/* en: The settings content owns the menu. The window and its open action outlive that content.
 * zh_CN: 设置页内容持有菜单，窗口和打开按钮的生命周期覆盖设置页。 */
QPushButton* make_settings_menu(QWidget* content, QWidget& window, QPushButton& open)
{
    auto* more{
        new fluent::basicinput::Button{QStringLiteral("…"), content}
    };
    more->setObjectName(QStringLiteral("settingsAppMenu"));
    more->setAccessibleName(text("Application menu"));
    more->setToolTip(more->accessibleName());
    auto* menu{
        new fluent::menus_toolbars::FluentMenu{more->accessibleName(), more}
    };
    menu->addAction(open.text(), &open, &QPushButton::click);
    menu->addAction(text("About ToneFerry"), &window, [&window] {
        auto* about{new fluent::dialogs_flyouts::ContentDialog{&window}};
        about->setAttribute(Qt::WA_DeleteOnClose);
        about->setTitle(text("About ToneFerry"));
        about->setContent(new fluent::textfields::Label{
            text("ToneFerry %1").arg(QString::fromUtf8(core::domain::project_version())), about});
        about->setCloseButtonText(text("Close"));
        about->setDefaultButton(fluent::dialogs_flyouts::ContentDialog::Close);
        about->open();
    });
    menu->addSeparator();
    menu->addAction(text("Quit"), &window, &QWidget::close);
    QObject::connect(more, &QPushButton::clicked, more, [more, menu, &open] {
        menu->actions().first()->setEnabled(open.isEnabled());
        menu->popup(more->mapToGlobal(more->rect().bottomLeft()));
    });
    return more;
}

} /* namespace tone_ferry::ui::desktop::view_detail */
