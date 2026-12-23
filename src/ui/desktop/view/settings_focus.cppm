module;

#include <QApplication>
#include <QFrame>
#include <QHBoxLayout>

module ToneFerry.UI.Desktop.SettingsPage:Focus;

import ToneFerry.UI.Desktop.ViewSupport;

namespace tone_ferry::ui::desktop::view_detail
{
QFrame* settings_focus_frame(QWidget& control, QWidget* parent)
{
    /* en: Reserve the ring outside native and Fluent painting so focus never resizes the control.
       zh_CN: 在原生和 Fluent 绘制区域外预留焦点环，避免聚焦时控件尺寸变化。 */
    auto* frame{new QFrame{parent}};
    frame->setProperty("toneferrySettingsFocus", true);
    frame->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Maximum);
    auto* layout{new QHBoxLayout{frame}};
    layout->setContentsMargins(1, 1, 1, 1);
    layout->addWidget(&control);
    QObject::connect(qApp, &QApplication::focusChanged, frame, [frame, &control](QWidget* from, QWidget* to) {
        if (from == &control || to == &control)
            set_frame_state(*frame, "toneferryFocused", to == &control);
    });
    return frame;
}
} /* namespace tone_ferry::ui::desktop::view_detail */
