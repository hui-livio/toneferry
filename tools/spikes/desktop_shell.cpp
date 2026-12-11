#include <QApplication>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QPalette>
#include <QTest>
#include <QVBoxLayout>
#include <QWKWidgets/widgetwindowagent.h>

#include <FluentQt/components/basicinput/Button.h>
#include <FluentQt/components/basicinput/ComboBox.h>
#include <FluentQt/components/basicinput/Slider.h>
#include <FluentQt/components/foundation/ThemeRegistry.h>

#include <array>
#include <cstdlib>
#include <iterator>
#include <utility>

namespace
{
using fluent::FluentElement;
using fluent::basicinput::Button;
using fluent::basicinput::ComboBox;
using fluent::basicinput::Slider;

constexpr std::array kThemes{FluentElement::Light, FluentElement::Dark, FluentElement::HighContrast};

int check_controls(ComboBox& themes, Button& play, Slider& progress)
{
    QApplication::processEvents();
    if (themes.count() != std::ssize(kThemes))
    {
        qCritical("Expected light, dark and high-contrast choices");
        return EXIT_FAILURE;
    }
    QImage previous{};
    for (int index{}; index < themes.count(); ++index)
    {
        themes.setCurrentIndex(index);
        const auto theme = kThemes.at(index);
        auto       image = play.grab().toImage();
        if (play.effectiveTheme() != theme || progress.effectiveTheme() != theme || image.isNull() || image == previous)
        {
            qCritical("Fluent controls did not apply or repaint theme %d", index);
            return EXIT_FAILURE;
        }
        previous = std::move(image);
    }

    play.setFocus(Qt::TabFocusReason);
    QTest::keyClick(&play, Qt::Key_Space);
    if (!play.hasFocus() || !play.hasFocusVisual() || play.text() != QStringLiteral("Pause"))
    {
        qCritical("Playback button did not keep focus and respond to Space");
        return EXIT_FAILURE;
    }

    QTest::keyClick(&play, Qt::Key_Tab);
    if (!progress.hasFocus())
    {
        qCritical("Tab did not move focus to the progress slider");
        return EXIT_FAILURE;
    }
    QTest::keyClick(&progress, Qt::Key_Right);
    QTest::keyClick(&progress, Qt::Key_Tab, Qt::ShiftModifier);
    if (progress.value() != progress.singleStep() || !play.hasFocus())
    {
        qCritical("Right did not seek or Shift+Tab did not restore playback button focus");
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
}  // namespace

int main(int argc, char* argv[])
{
    QApplication app{argc, argv};
    QWidget      window{};
    window.setWindowTitle(QStringLiteral("ToneFerry U0 desktop probe"));
    window.resize(560, 200);

    QWidget     titleBar{&window};
    QLabel      title{window.windowTitle(), &titleBar};
    ComboBox    themes{&titleBar};
    Button      close{QStringLiteral("Close"), &titleBar};
    Button      play{QStringLiteral("Play"), &window};
    Slider      progress{Qt::Horizontal, &window};
    QHBoxLayout titleRow{&titleBar};
    QVBoxLayout layout{&window};
    QHBoxLayout playerRow{};

    themes.setAccessibleName(QStringLiteral("Theme"));
    themes.addItems({QStringLiteral("Light"), QStringLiteral("Dark"), QStringLiteral("High contrast")});
    progress.setAccessibleName(QStringLiteral("Playback progress"));
    close.setFocusVisual(true);
    play.setFocusVisual(true);
    play.setCheckable(true);

    titleRow.addWidget(&title, 1);
    titleRow.addWidget(&themes);
    titleRow.addWidget(&close);
    playerRow.addWidget(&play);
    playerRow.addWidget(&progress, 1);
    layout.addWidget(&titleBar);
    layout.addStretch();
    layout.addLayout(&playerRow);
    QWidget::setTabOrder({&themes, &close, &play, &progress});

    QWK::WidgetWindowAgent agent{};
    if (!agent.setup(&window))
    {
        qCritical("Could not attach QWindowKit to the probe window");
        return EXIT_FAILURE;
    }
    agent.setTitleBar(&titleBar);
    agent.setSystemButton(QWK::WidgetWindowAgent::Close, &close);
    /* en: The theme picker must receive clicks instead of starting a title-bar drag.
       zh_CN: 主题选框必须接收点击，不能把点击当作标题栏拖动。 */
    agent.setHitTestVisible(&themes);

    /* en: Use the same Fluent tokens on the plain Qt window and the Fluent controls.
       zh_CN: 让普通 Qt 窗口和 Fluent 控件使用同一套 Fluent 主题色。 */
    const auto applyTheme = [&window](int index) {
        const auto  theme  = kThemes.at(index);
        const auto& colors = fluent::ThemeRegistry::instance().colors(theme);
        auto        palette{window.palette()};
        palette.setColor(QPalette::Window, colors.bgCanvas);
        palette.setColor(QPalette::WindowText, colors.textPrimary);
        window.setPalette(palette);
        FluentElement::setTheme(theme);
    };
    QObject::connect(&themes, &QComboBox::currentIndexChanged, &window, applyTheme);
    QObject::connect(&close, &QPushButton::clicked, &window, &QWidget::close);
    QObject::connect(&play, &QPushButton::toggled, &play, [&play](bool playing) {
        play.setText(playing ? QStringLiteral("Pause") : QStringLiteral("Play"));
    });
    applyTheme(themes.currentIndex());

    window.show();
    qInfo("Qt %s, platform %s", qVersion(), qPrintable(QGuiApplication::platformName()));
    if (app.arguments().contains(QStringLiteral("--self-test")))
    {
        return check_controls(themes, play, progress);
    }
    return app.exec();
}
