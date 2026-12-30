#include <cstdlib>

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Domain;
import ToneFerry.Tools.SmokeSession;

namespace app    = tone_ferry::core::application;
namespace domain = tone_ferry::core::domain;
using domain::SteadyTimePoint;

int main()
{
    if (!tone_ferry::core::domain::Uuid::initialize_generation())
    {
        std::cerr << "UUID generator initialization failed\n";
        return EXIT_FAILURE;
    }
    using domain::Uuid;
    using enum app::HostOperation;
    std::optional<app::PlayerCommandReply>         reply{};
    std::optional<tone_ferry::tools::SmokeSession> session;
    if (!app::run_logged_host_operation(std::clog, Start, [&]() -> app::Status {
            const auto roundTrips{[](const Uuid& uuid) { return Uuid::parse(uuid.to_string()) == uuid; }};
            if (!roundTrips(Uuid::random_v4()) || !roundTrips(Uuid::time_v7()))
            {
                return std::unexpected(domain::ServiceError{
                    .code_ = domain::ErrorCode::Internal, .messageKey_ = "host.uuid_round_trip", .safeDetails_ = {}});
            }
            return session.emplace().root().start(tone_ferry::tools::kProbeFormat);
        }))
    {
        return EXIT_FAILURE;
    }
    auto&      root = session->root();
    const bool selected{app::run_logged_host_dispatch(std::clog, [&](domain::OperationId id) -> app::Status {
        const auto                     selection{session->selection()};
        const domain::OperationContext context{.operationId_  = id,
                                               .deadline_     = SteadyTimePoint::clock::now() + std::chrono::seconds{5},
                                               .cancellation_ = root.work_cancellation().child(),
                                               .retryBudget_  = {}};
        auto                           admitted{session->commands().submit(
            selection, context, [&](app::PlayerCommandReply result) noexcept { reply = std::move(result); })};
        if (!admitted)
        {
            return admitted;
        }
        while (!reply && root.deliver_one(true))
        {
        }
        if (!reply || reply->operation_ != context.operationId_)
        {
            return std::unexpected(domain::ServiceError{.code_        = domain::ErrorCode::Internal,
                                                        .messageKey_  = "host.selection_reply_missing",
                                                        .safeDetails_ = {}});
        }
        if (!reply->result_)
        {
            return std::unexpected(std::move(reply->result_.error().error_));
        }
        return {};
    })};
    const bool closed{app::run_logged_host_operation(std::clog, Shutdown, [&] { return root.shutdown(); })};
    if (!selected || !closed)
    {
        return EXIT_FAILURE;
    }
    if (!session->has_saved_selection())
    {
        std::cerr << "Final selection was not saved\n";
        return EXIT_FAILURE;
    }
    std::cout << domain::project_name() << ' ' << domain::project_version() << '\n';
    return EXIT_SUCCESS;
}
