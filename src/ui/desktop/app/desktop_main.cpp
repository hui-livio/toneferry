#include <QApplication>
#include <cstdlib>

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Application;
import ToneFerry.Tools.SmokeSession;
import ToneFerry.UI.Desktop;

int main(int argc, char* argv[])
{
    if (!tone_ferry::core::domain::Uuid::initialize_generation())
    {
        std::cerr << "UUID generator initialization failed\n";
        return EXIT_FAILURE;
    }
    const QApplication app{argc, argv};
    QApplication::setApplicationName(QStringLiteral("ToneFerry"));
    using tone_ferry::core::application::HostOperation;
    using tone_ferry::core::application::run_logged_host_operation;
    std::optional<tone_ferry::tools::SmokeSession>       session;
    std::optional<tone_ferry::ui::desktop::DesktopShell> shell;
    if (!run_logged_host_operation(std::clog, HostOperation::Start, [&] {
            session.emplace();
            shell.emplace(session->root(), session->commands(), session->selection());
            return shell->start(tone_ferry::tools::kProbeFormat);
        }))
    {
        return EXIT_FAILURE;
    }
    const auto result{QApplication::exec()};
    return run_logged_host_operation(std::clog, HostOperation::Shutdown, [&] { return shell->shutdown(); })
               ? result
               : EXIT_FAILURE;
}
