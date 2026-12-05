#include <QApplication>
#include <QLabel>
#include <QTimer>
#include <QWidget>
#include <cstdlib>

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Domain;
import ToneFerry.Tools.SmokeSession;
import ToneFerry.UI.Desktop;

int main(int argc, char* argv[]) {
    const QApplication app{argc, argv};
    namespace core    = tone_ferry::core;
    namespace desktop = tone_ferry::ui::desktop;
    namespace tools   = tone_ferry::tools;
    using namespace std::chrono_literals;

    const auto arguments{QApplication::arguments()};
    if (arguments.size() != 2) {
        return EXIT_FAILURE;
    }
    const auto                  scenario{arguments.at(1)};
    const bool                  closePending{scenario == QStringLiteral("close_pending")};
    const bool                  expectSelection{scenario == QStringLiteral("success")};
    std::mutex                  gate;
    std::condition_variable_any wake;
    std::binary_semaphore       entered{0};
    bool                        stopped{};
    tools::SmokeSession         session;
    auto                        selection{session.selection()};
    if (scenario == QStringLiteral("missing_track")) {
        selection.asset_ = core::domain::LocalAssetId{core::domain::Uuid::random_v4()};
    }

    desktop::DesktopShell shell{session.root(), session.commands(), selection};
    if (!shell.start(tools::kProbeFormat)) {
        return EXIT_FAILURE;
    }
    const auto windows{QApplication::topLevelWidgets()};
    if (windows.size() != 1 || !windows.front()->isVisible()) {
        return EXIT_FAILURE;
    }
    auto&       window{*windows.front()};
    const auto* status{window.findChild<QLabel*>(QStringLiteral("playbackStatus"))};
    if (!status) {
        return EXIT_FAILURE;
    }
    const auto expected{closePending      ? QStringLiteral("Checking playback…")
                        : expectSelection ? QStringLiteral("Playback check passed.")
                                          : QStringLiteral("Test track unavailable.")};
    bool       closed{};
    QTimer     probe;
    QObject::connect(&probe, &QTimer::timeout, &window, [&] {
        if (status->text() == expected) {
            probe.stop();
            closed = window.close();
        }
    });
    if (closePending) {
        const core::domain::OperationContext blocker{
            .operationId_  = core::domain::OperationId{core::domain::Uuid::random_v4()},
            .deadline_     = core::domain::SteadyTimePoint::clock::now() + 5s,
            .cancellation_ = {},
            .retryBudget_  = {},
        };
        if (!session.root().post(
                core::application::WorkerDomain::Plugin, blocker,
                [&](const auto&, std::stop_token stop) -> core::application::Status {
                    std::unique_lock lock{gate};
                    entered.release();
                    wake.wait_for(lock, stop, 4s, [] { return false; });
                    if (!stop.stop_requested()) {
                        return std::unexpected(core::domain::ServiceError{
                            .code_ = core::domain::ErrorCode::DeadlineExceeded, .messageKey_ = {}, .safeDetails_ = {}});
                    }
                    return {};
                },
                [&](auto, core::application::Status result) noexcept { stopped = result.has_value(); }) ||
            !entered.try_acquire_for(2s)) {
            return EXIT_FAILURE;
        }
    }
    probe.start(1ms);
    QTimer::singleShot(5s, &app, [] { QApplication::exit(EXIT_FAILURE); });
    const auto exitCode{QApplication::exec()};
    if (!closed || session.root().accepts_commands() || !shell.shutdown()) {
        return EXIT_FAILURE;
    }
    return (!closePending || stopped) && session.has_saved_selection() == expectSelection ? exitCode : EXIT_FAILURE;
}
