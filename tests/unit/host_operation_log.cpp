#include <catch2/catch_test_macros.hpp>

import std;
import toneferry.core.application;
import toneferry.core.domain;

namespace {
using namespace toneferry::core;
using namespace std::chrono_literals;
using application::formatHostOperationLog;
using application::HostOperation;

TEST_CASE("host lifecycle log records UTC milliseconds and monotonic duration", "[application][log]") {
    const auto id = domain::Uuid::parse("01234567-89ab-4def-8012-3456789abcde");
    REQUIRE(id);
    const auto line = formatHostOperationLog(HostOperation::Start, domain::OperationId{*id},
                                             domain::UtcTimePoint{} + 12345ms, 2999us, {});
    CHECK(line == R"({"timestamp":12345,"requestId":"01234567-89ab-4def-8012-3456789abcde","providerId":null,)"
                  R"("accountRef":null,"operation":"host.start","resultCode":"Ok","durationMs":2})");
}

TEST_CASE("host failure log never serializes free text or error scope", "[application][log]") {
    const domain::OperationId  requestId{domain::Uuid{domain::Uuid::Bytes{}}};
    const domain::Result<void> failure = std::unexpected(domain::ServiceError{
        .code        = domain::ErrorCode::StorageFailure,
        .messageKey  = "failed to open /home/user/private.flac\nforged log entry",
        .provider    = domain::ProviderId{"untrusted-provider"},
        .safeDetails = {{"token", "private-value"}},
    });
    const auto                 line    = formatHostOperationLog(HostOperation::Shutdown, requestId, {}, 0ms, failure);
    CHECK(line == R"({"timestamp":0,"requestId":"00000000-0000-0000-0000-000000000000","providerId":null,)"
                  R"("accountRef":null,"operation":"host.shutdown","resultCode":"StorageFailure","durationMs":0})");
}
TEST_CASE("dispatch log uses the submitted operation id on failure", "[application][log]") {
    const domain::OperationId id{domain::Uuid::randomV4()};
    std::ostringstream        log;
    REQUIRE_FALSE(application::runLoggedHostOperation(log, HostOperation::Dispatch, id, []() -> domain::Result<void> {
        return std::unexpected(
            domain::ServiceError{.code = domain::ErrorCode::NotFound, .messageKey = "test.missing", .safeDetails = {}});
    }));
    CHECK(log.str().contains(std::format(R"("requestId":"{}")", id.value().toString())));
    CHECK(log.str().contains(R"("operation":"host.dispatch","resultCode":"NotFound")"));
}
} /* namespace */
