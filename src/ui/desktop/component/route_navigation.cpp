module;

#include <QEvent>
#include <QFrame>
#include <QPushButton>
#include <QVariantAnimation>
#include <FluentQt/components/foundation/MotionPolicy.h>
#include <FluentQt/design/Animation.h>

module ToneFerry.UI.Desktop.RouteNavigation;

import std;

namespace tone_ferry::ui::desktop::view_detail
{
namespace
{
class VerticalNavigation final : public QObject, public RouteNavigation
{
public:
    VerticalNavigation(QWidget& host, std::span<QPushButton* const> buttons);

    ~VerticalNavigation() override
    {
        for (auto* button : buttons_)
            button->removeEventFilter(this);
    }

    void select(QPushButton& button) override
    {
        /* en: Keep each Tab stop independent. Only committed route changes move the marker.
           zh_CN: 保留各按钮独立的 Tab 焦点。只在路由提交后移动标记。 */
        for (auto* row : buttons_)
            row->setChecked(row == &button);
        if (selected_ == &button)
            return;
        selected_ = &button;
        position_indicator(true);
    }

    void settle() override
    {
        position_indicator(false);
    }

private:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void position_indicator(bool animate);
    void render_transition(qreal progress);
    QFrame indicator_;

    QFrame                    fill_;
    std::vector<QPushButton*> buttons_;
    QVariantAnimation         slide_{&indicator_};
    std::uint64_t             transitionRevision_{};
    QRect                     origin_{};
    QRect                     destination_{};
    QPushButton*              selected_{};
};

VerticalNavigation::VerticalNavigation(QWidget& host, std::span<QPushButton* const> buttons)
    : indicator_{&host}, fill_{&host}, buttons_{buttons.begin(), buttons.end()}
{
    fill_.setObjectName(QStringLiteral("routeSelectionFill"));
    fill_.setAttribute(Qt::WA_TransparentForMouseEvents);
    fill_.lower();
    fill_.hide();
    indicator_.setObjectName(QStringLiteral("routeSelectionIndicator"));
    indicator_.setFixedSize(3, 20);
    indicator_.setAttribute(Qt::WA_TransparentForMouseEvents);
    indicator_.hide();
    slide_.setObjectName(QStringLiteral("routeSelectionMotion"));
    slide_.setEasingCurve(Animation::getEasing(Animation::EasingType::Decelerate));
    slide_.setStartValue(0.0);
    slide_.setEndValue(1.0);
    connect(&slide_, &QVariantAnimation::valueChanged, this,
            [this](const QVariant& value) { render_transition(value.toReal()); });
    /* en: Settle the layers even when the final tick brings no distinct interpolated value.
       zh_CN: 即使末帧没有产生不同的插值，也要将各层明确置于终态。 */
    connect(&slide_, &QVariantAnimation::finished, this, [this] { render_transition(1.0); });
    connect(&fluent::MotionPolicy::instance(), &fluent::MotionPolicy::modeChanged, this,
            [this] { position_indicator(false); });
    for (auto* button : buttons)
    {
        button->installEventFilter(this);
        button->setProperty("toneferryRoute", true);
        button->setCheckable(true);
    }
}

bool VerticalNavigation::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == selected_)
    {
        switch (event->type())
        {
        case QEvent::Move:
        case QEvent::Resize:
        case QEvent::FontChange:
        case QEvent::Show:
        case QEvent::Hide:
            position_indicator(false);
            break;
        default:
            break;
        }
    }
    return false;
}

void VerticalNavigation::position_indicator(bool animate)
{
    /* en: Stop at the displayed position before retargeting. Old coordinates expire on reflow.
       zh_CN: 改换目标前停在当前显示位置。重排后旧坐标失效。 */
    /* en: Geometry changes can synchronously retarget the indicator. A superseded
       frame must not restart its clock after cancellation.
       zh_CN: 几何变化可同步触发指示条重新定位。被取代的帧不得在取消后重启时钟。 */
    const auto revision{++transitionRevision_};
    slide_.stop();
    if (!selected_ || !selected_->isVisible())
    {
        indicator_.hide();
        fill_.hide();
        return;
    }
    origin_      = fill_.geometry();
    destination_ = selected_->geometry();
    const int duration{fluent::MotionPolicy::instance().resolvedDuration(Animation::Duration::Fast,
                                                                         animate && indicator_.isVisible())};
    if (duration == 0 || origin_ == destination_)
    {
        render_transition(1.0);
        fill_.show();
        indicator_.show();
        return;
    }
    slide_.setDuration(duration);
    render_transition(0.0);
    if (revision == transitionRevision_)
        slide_.start();
}

void VerticalNavigation::render_transition(qreal progress)
{
    /* en: Derive both visuals from the same interpolated row, including on a mid-slide reversal.
       zh_CN: 底色和竖条共用同一个插值行矩形，中途反向时也保持对齐。 */
    const auto  revision{transitionRevision_};
    const auto  interpolate{[progress](QPoint from, QPoint to) { return from + (to - from) * progress; }};
    const QRect row{interpolate(origin_.topLeft(), destination_.topLeft()),
                    interpolate(origin_.bottomRight(), destination_.bottomRight())};
    fill_.setGeometry(row);
    if (revision == transitionRevision_)
        indicator_.move(row.left() + 3, row.center().y() - indicator_.rect().center().y());
}

} /* namespace */

std::unique_ptr<RouteNavigation> make_route_navigation(QWidget& host, std::span<QPushButton* const> buttons)
{
    return std::make_unique<VerticalNavigation>(host, buttons);
}

}  // namespace tone_ferry::ui::desktop::view_detail
