#pragma once

#include "toneferry/core/domain/operation_context.hpp"

#include <chrono>
#include <cstddef>
#include <string>
#include <string_view>

namespace toneferry::core::application {

/// Limits apply to ordinary pending work owned by ToneFerry, excluding the running operation.
struct ExecutionDomainPolicy {
    std::string_view name;
    std::size_t      queueCapacity;

    /// Producer must check and enqueue ordinary work under the same queue lock.
    /// Check context again before starting the work. Every accepted operation must reserve capacity
    /// for its terminal result; that result must reach the owner even after cancellation, expiry,
    /// or ordinary admission closure and bypasses this check.
    [[nodiscard]] domain::Result<void> checkAdmission(const domain::OperationContext& context,
                                                      domain::SteadyTimePoint now, std::size_t queueDepth,
                                                      bool accepting) const {
        if (auto active = context.checkActive(now); !active) {
            return active;
        }
        if (accepting && queueDepth < queueCapacity) {
            return {};
        }
        return std::unexpected(domain::ServiceError{
            .code       = accepting ? domain::ErrorCode::Busy : domain::ErrorCode::InvalidState,
            .messageKey = accepting ? "execution.queue_full" : "execution.admission_closed",
            .retryable  = accepting,
            .provider   = context.provider,
            .operation  = context.operationId,
            .safeDetails =
                {
                              {"domain", std::string{name}},
                              {"queueDepth", std::to_string(queueDepth)},
                              {"queueCapacity", std::to_string(queueCapacity)},
                              },
        });
    }
};

inline constexpr ExecutionDomainPolicy uiDomain{"ui", 64};
inline constexpr ExecutionDomainPolicy musicDomain{"music", 128};
inline constexpr ExecutionDomainPolicy audioDomain{"audio", 32};
inline constexpr ExecutionDomainPolicy databaseDomain{"database", 64};
inline constexpr ExecutionDomainPolicy pluginDomain{"plugin", 16};

inline constexpr auto defaultShutdownBudget = std::chrono::seconds{5};

}  // namespace toneferry::core::application
