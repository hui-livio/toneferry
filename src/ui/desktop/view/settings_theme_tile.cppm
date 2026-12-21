module;

#include <QFrame>
#include <QHBoxLayout>
#include <FluentQt/components/basicinput/RadioButton.h>

module ToneFerry.UI.Desktop.SettingsPage:ThemeTile;

import ToneFerry.UI.Desktop.ViewSupport;

namespace tone_ferry::ui::desktop::view_detail
{
class ThemeChoice final : public fluent::basicinput::RadioButton
{
public:
    using fluent::basicinput::RadioButton::RadioButton;

private:
    /* en: Preserve the radio accessibility role while making the entire tile clickable.
       zh_CN: 保留单选控件的无障碍角色，同时让整个选项卡可点击。 */
    bool hitButton(const QPoint& position) const override
    {
        return rect().contains(position);
    }
};

/* en: The card owns the tile and its radio button. Return the borrowed button for grouping.
   zh_CN: 卡片持有主题块及其单选按钮，返回借用的按钮供页面分组。 */
ThemeChoice* make_theme_choice(const QString& title, QWidget* card)
{
    auto* tile{new QFrame{card}};
    tile->setProperty("toneferryThemeTile", true);
    auto* layout{new QHBoxLayout{tile}};
    layout->setContentsMargins(2, 2, 2, 2);
    auto* choice{
        new ThemeChoice{title, tile}
    };
    choice->setMinimumHeight(48);
    layout->addWidget(choice);
    QObject::connect(choice, &QRadioButton::toggled, tile,
                     [tile](bool checked) { set_frame_state(*tile, "toneferrySelected", checked); });
    return choice;
}
} /* namespace tone_ferry::ui::desktop::view_detail */
