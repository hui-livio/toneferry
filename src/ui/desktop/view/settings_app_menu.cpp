module;

#include <QAction>
#include <QMenu>
#include <QPushButton>
#include <FluentQt/components/basicinput/Button.h>
#include <FluentQt/components/dialogs_flyouts/ContentDialog.h>
#include <FluentQt/components/textfields/Label.h>

module ToneFerry.UI.Desktop.SettingsPage;

import :AppMenu;

import std;
import ToneFerry.Core.Domain;
import ToneFerry.UI.Desktop.ViewSupport;

namespace tone_ferry::ui::desktop::view_detail
{
QPushButton* make_settings_menu(QWidget* content, QWidget& window, QPushButton& open)
{
    auto* more{
        new fluent::basicinput::Button{QStringLiteral("…"), content}
    };
    more->setObjectName(QStringLiteral("settingsAppMenu"));
    more->setAccessibleName(text("Application menu"));
    set_tooltip(*more, more->accessibleName());
    auto* menu{make_anchored_menu(window, *more, [&open](QMenu& popup) {
        const auto actions{popup.actions()};
        actions.first()->setEnabled(open.isEnabled());
        return open.isEnabled() ? actions.first() : actions.at(1);
    })};
    menu->setObjectName(QStringLiteral("settingsApplicationMenu"));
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
    return more;
}

} /* namespace tone_ferry::ui::desktop::view_detail */
