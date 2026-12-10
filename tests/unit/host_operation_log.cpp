#include <catch2/catch_test_macros.hpp>

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Domain;

namespace
{
using namespace tone_ferry::core;
using namespace std::chrono_literals;
using application::format_host_operation_log;
using application::HostOperation;

TEST_CASE("host lifecycle log records UTC milliseconds and monotonic duration", "[application][log]")
{
    const auto id = domain::Uuid::parse("01234567-89ab-4def-8012-3456789abcde");
    REQUIRE(id);
    const auto line = format_host_operation_log(HostOperation::Start, domain::OperationId{*id},
                                                domain::UtcTimePoint{} + 12345ms, 2999us, {});
    CHECK(line == R"({"timestamp":12345,"requestId":"01234567-89ab-4def-8012-3456789abcde","providerId":null,)"
                  R"("accountRef":null,"operation":"host.start","resultCode":"Ok","durationMs":2})");
}

TEST_CASE("host failure log never serializes free text or error scope", "[application][log]")
{
    const domain::OperationId  requestId{domain::Uuid{domain::Uuid::Bytes{}}};
    const domain::Result<void> failure = std::unexpected(domain::ServiceError{
        .code_        = domain::ErrorCode::StorageFailure,
        .messageKey_  = "failed to open /home/user/private.flac\nforged log entry",
        .provider_    = domain::ProviderId{"untrusted-provider"},
        .safeDetails_ = {{"token", "private-value"}},
    });
    const auto                 line = format_host_operation_log(HostOperation::Shutdown, requestId, {}, 0ms, failure);
    CHECK(line == R"({"timestamp":0,"requestId":"00000000-0000-0000-0000-000000000000","providerId":null,)"
                  R"("accountRef":null,"operation":"host.shutdown","resultCode":"StorageFailure","durationMs":0})");
}

TEST_CASE("dispatch log uses the submitted operation id on failure", "[application][log]")
{
    const domain::OperationId id{domain::Uuid::random_v4()};
    std::ostringstream        log;
    REQUIRE_FALSE(
        application::run_logged_host_operation(log, HostOperation::Dispatch, id, []() -> domain::Result<void> {
            return std::unexpected(domain::ServiceError{
                .code_ = domain::ErrorCode::NotFound, .messageKey_ = "test.missing", .safeDetails_ = {}});
        }));
    CHECK(log.str().contains(std::format(R"("requestId":"{}")", id.value().to_string())));
    CHECK(log.str().contains(R"("operation":"host.dispatch","resultCode":"NotFound")"));
}
} /* namespace */
