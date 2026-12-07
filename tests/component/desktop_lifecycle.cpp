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

int main(int argc, char* argv[])
{
    const QApplication app{argc, argv};
    namespace core        = tone_ferry::core;
    namespace application = core::application;
    namespace domain      = core::domain;
    namespace desktop     = tone_ferry::ui::desktop;
    namespace tools       = tone_ferry::tools;
    using namespace std::chrono_literals;

    const auto arguments{QApplication::arguments()};
    if (arguments.size() != 2)
    {
        return EXIT_FAILURE;
    }
    const auto scenario{arguments.at(1)};
    const bool closePending{scenario == QStringLiteral("close_pending")};
    const bool shutdownFromCompletion{scenario == QStringLiteral("shutdown_from_completion")};
    const bool closeFromCompletion{scenario == QStringLiteral("close_from_completion")};
    const bool expectSelection{scenario == QStringLiteral("success") || shutdownFromCompletion || closeFromCompletion};
    std::mutex gate;
    std::condition_variable_any        wake;
    std::binary_semaphore              entered{0};
    bool                               stopped{};
    bool                               followUpPassed{};
    unsigned                           followUpReplies{};
    bool                               reentrantRequestDeferred{};
    std::optional<application::Status> afterBusy{};
    tools::SmokeSession                session;
    auto                               selection{session.selection()};
    if (scenario == QStringLiteral("missing_track"))
    {
        selection.asset_ = core::domain::LocalAssetId{core::domain::Uuid::random_v4()};
    }

    desktop::DesktopShell shell{session.root(), session.commands(), selection};
    if (!shell.start(tools::kProbeFormat))
    {
        return EXIT_FAILURE;
    }
    const auto windows{QApplication::topLevelWidgets()};
    if (windows.size() != 1 || !windows.front()->isVisible())
    {
        return EXIT_FAILURE;
    }
    auto&       window{*windows.front()};
    const auto* status{window.findChild<QLabel*>(QStringLiteral("playbackStatus"))};
    if (!status)
    {
        return EXIT_FAILURE;
    }
    const auto expected{closePending      ? QStringLiteral("Checking playback…")
                        : expectSelection ? QStringLiteral("Playback check passed.")
                                          : QStringLiteral("Test track unavailable.")};
    const auto makeContext{[] {
        return domain::OperationContext{.operationId_  = domain::OperationId{domain::Uuid::random_v4()},
                                        .deadline_     = domain::SteadyTimePoint::clock::now() + 5s,
                                        .cancellation_ = {},
                                        .retryBudget_  = {}};
    }};
    bool       acceptedSelection{};
    bool       followUpSubmitted{};
    bool       closed{};
    QTimer     probe;
    if (closeFromCompletion)
    {
        /* 保持事件循环运行，验证桌面壳自行关停，而不是由退出流程补做关停。 */
        QApplication::setQuitOnLastWindowClosed(false);
    }
    QObject::connect(&probe, &QTimer::timeout, &window, [&] {
        if (status->text() != expected)
        {
            return;
        }
        if (closePending)
        {
            /* 状态文字先于提交更新。通过命令端口的在途拒绝确认选择已获准。 */
            const auto reply{
                session.commands().submit(application::PlayerCommand{application::StopCommand{}}, makeContext())};
            acceptedSelection =
                !reply.result_ && reply.result_.error().error_.messageKey_ == "player.selection_in_progress";
        }
        else if (!followUpSubmitted)
        {
            const auto context{makeContext()};
            const auto work{[](const auto&, std::stop_token) -> application::Status { return {}; }};
            followUpSubmitted =
                session.root()
                    .post(application::WorkerDomain::Plugin, context, work,
                          [&, work, expectedId = context.operationId_](auto id, application::Status result) noexcept {
                              ++followUpReplies;
                              followUpPassed = id == expectedId && result.has_value();
                              if (closeFromCompletion)
                              {
                                  reentrantRequestDeferred = !window.close() && window.isVisible();
                              }
                              else if (shutdownFromCompletion)
                              {
                                  const auto busy{shell.shutdown()};
                                  reentrantRequestDeferred = !busy && busy.error().code_ == domain::ErrorCode::Busy;
                                  try
                                  {
                                      auto admitted{session.root().post(application::WorkerDomain::Plugin,
                                                                        makeContext(), work,
                                                                        [&](auto, application::Status reply) noexcept {
                                                                            afterBusy = std::move(reply);
                                                                        })};
                                      if (!admitted)
                                      {
                                          afterBusy = std::move(admitted);
                                      }
                                  }
                                  catch (...)
                                  {
                                      QApplication::exit(EXIT_FAILURE);
                                  }
                              }
                          })
                    .has_value();
            if (!followUpSubmitted)
            {
                QApplication::exit(EXIT_FAILURE);
            }
            return;
        }
        else if (!followUpReplies)
        {
            return;
        }
        if (closeFromCompletion)
        {
            if (!reentrantRequestDeferred || !window.isVisible())
            {
                closed = !window.isVisible();
                probe.stop();
                QApplication::exit(reentrantRequestDeferred && !session.root().accepts_commands() ? EXIT_SUCCESS
                                                                                                  : EXIT_FAILURE);
            }
            return;
        }
        if (shutdownFromCompletion && !afterBusy)
        {
            return;
        }
        probe.stop();
        closed = window.close();
    });
    if (closePending)
    {
        if (!session.root().post(
                application::WorkerDomain::Plugin, makeContext(),
                [&](const auto&, std::stop_token stop) -> core::application::Status {
                    std::unique_lock lock{gate};
                    entered.release();
                    wake.wait_for(lock, stop, 4s, [] { return false; });
                    if (!stop.stop_requested())
                    {
                        return std::unexpected(core::domain::ServiceError{
                            .code_ = core::domain::ErrorCode::DeadlineExceeded, .messageKey_ = {}, .safeDetails_ = {}});
                    }
                    return {};
                },
                [&](auto, core::application::Status result) noexcept { stopped = result.has_value(); }) ||
            !entered.try_acquire_for(2s))
        {
            return EXIT_FAILURE;
        }
    }
    probe.start(1ms);
    QTimer::singleShot(5s, &app, [] { QApplication::exit(EXIT_FAILURE); });
    const auto exitCode{QApplication::exec()};
    if (!closed || session.root().accepts_commands() || !shell.shutdown())
    {
        if (followUpSubmitted && !closed)
        {
            std::cerr << "Desktop did not deliver follow-up work before closing\n";
        }
        return EXIT_FAILURE;
    }
    const bool verified{closePending ? acceptedSelection && stopped : followUpPassed && followUpReplies == 1};
    const bool shutdownRecovered{!shutdownFromCompletion || (reentrantRequestDeferred && *afterBusy)};
    return verified && shutdownRecovered && session.has_saved_selection() == expectSelection ? exitCode : EXIT_FAILURE;
}
