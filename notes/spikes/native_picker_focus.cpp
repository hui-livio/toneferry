/* en: Standalone KDE integration probe. Only the focused in-process file dialog receives Escape.
   zh_CN: 独立 KDE 集成探针。仅向本进程已获焦的文件对话框发送 Esc。 */
#include <QApplication>
#include <QFileDialog>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QWindow>
#include <algorithm>
#include <print>

int main(int argc, char** argv)
{
    const QApplication app{argc, argv};
    QTemporaryDir      directory;
    if (!directory.isValid() || QApplication::platformName() != "wayland")
        return 2;

    QWidget host;
    host.setWindowTitle(QStringLiteral("ToneFerry picker focus probe"));
    host.resize(420, 200);
    QPushButton open{QStringLiteral("Open local FLAC"), &host};
    open.move(24, 24);
    QPushButton other{QStringLiteral("Other focus target"), &host};
    other.move(24, 80);
    QFileDialog picker{&host, QStringLiteral("ToneFerry picker focus probe"), directory.path()};
    picker.setWindowModality(Qt::WindowModal);
    picker.setFileMode(QFileDialog::ExistingFiles);
    picker.setNameFilter(QStringLiteral("FLAC with optional LRC lyrics (*.flac *.FLAC *.lrc)"));
    QObject::connect(&open, &QPushButton::clicked, &picker, [&] { picker.open(); });
    int rejected{};
    int accepted{};
    QObject::connect(&picker, &QDialog::rejected, &host, [&] { ++rejected; });
    QObject::connect(&picker, &QDialog::accepted, &host, [&] { ++accepted; });
    host.show();
    open.setFocus();
    for (int round : {1, 2})
    {
        if (!QTest::qWaitFor([&] { return host.isActiveWindow() && open.hasFocus(); }))
        {
            std::println("No initial host focus");
            return 1;
        }
        QTest::keyClick(&open, Qt::Key_Space);
        /* en: QFileDialog alone cannot prove KDE integration. Require its actual KFileWidget host.
           zh_CN: QFileDialog 本身无法证明使用了 KDE 集成，须确认实际承载 KFileWidget 的窗口。 */
        const auto isNativePicker{[&] {
            auto* window{QApplication::activeWindow()};
            return window && window != &host && window != &picker && window->isVisible() && window->windowHandle() &&
                   window->windowHandle() == QApplication::focusWindow() &&
                   std::ranges::any_of(window->findChildren<QWidget*>(),
                                       [](QWidget* child) { return child->inherits("KFileWidget"); });
        }};
        if (!QTest::qWaitFor(isNativePicker))
        {
            std::println("No focused KDE file picker");
            return 2;
        }
        auto*      dialog{QApplication::activeWindow()};
        const bool parented{dialog->windowHandle()->transientParent() == host.windowHandle()};
        std::println("round {} backend {} parented {}", round, dialog->metaObject()->className(), parented);
        QTest::keyClick(dialog, Qt::Key_Escape);
        const bool restored{QTest::qWaitFor(
            [&] { return rejected == round && !picker.isVisible() && host.isActiveWindow() && open.hasFocus(); })};
        std::println("rejected {} accepted {} host {} open {} restored {}", rejected, accepted, host.isActiveWindow(),
                     open.hasFocus(), restored);
        if (!parented || !restored || accepted != 0)
            return 1;
    }
    return 0;
}
