#include "toneferry/core/application/composition_root.hpp"

#include "toneferry/core/application/execution_domain.hpp"

#include <stdexcept>
#include <utility>

namespace toneferry::core::application {
namespace {

std::unexpected<domain::ServiceError> error(domain::ErrorCode code, const char* messageKey) {
    return std::unexpected(domain::ServiceError{.code = code, .messageKey = messageKey, .safeDetails = {}});
}

}  // namespace

CompositionRoot::CompositionRoot(std::unique_ptr<ICompositionServices> services,
                                 std::unique_ptr<audio::IAudioOutput>  output)
    : services_(std::move(services)), output_(std::move(output)) {
    if (!services_ || !output_) {
        throw std::invalid_argument("CompositionRoot requires lifecycle services and an audio output");
    }
}

CompositionRoot::~CompositionRoot() { abandon(); }

Status CompositionRoot::start(audio::PcmFormat format) {
    if (state_ != State::Created) {
        return error(domain::ErrorCode::InvalidState, "composition.start_invalid_state");
    }
    state_ = State::Starting;
    try {
        // 先记下已尝试的步骤，失败时也能回收部分初始化的资源。
        // Record attempted stages so partially initialized resources are cleaned up as well.
        storageAttempted_ = true;
        if (auto opened = services_->openStorage(); !opened) {
            abandon();
            return opened;
        }
        pluginsAttempted_ = true;
        if (auto started = services_->startPluginWorker(); !started) {
            abandon();
            return started;
        }
        audioAttempted_ = true;
        if (auto opened = output_->open(audio::DeviceSelection{}, format); !opened) {
            abandon();
            return std::unexpected(std::move(opened.error()));
        }
        state_ = State::Running;
        return {};
    } catch (...) {
        abandon();
        throw;
    }
}

bool CompositionRoot::acceptsCommands() const noexcept { return state_ == State::Running; }

Status CompositionRoot::dispatch(const std::function<Status()>& command) {
    if (!acceptsCommands()) {
        return error(domain::ErrorCode::InvalidState, "composition.command_admission_closed");
    }
    if (dispatching_) {
        return error(domain::ErrorCode::Busy, "composition.command_in_flight");
    }
    if (!command) {
        return error(domain::ErrorCode::InvalidArgument, "composition.empty_command");
    }
    struct DispatchGuard {
        bool& flag;
        ~DispatchGuard() { flag = false; }
    };
    dispatching_ = true;
    const DispatchGuard reset{dispatching_};
    return command();
}

domain::CancellationView CompositionRoot::workCancellation() const noexcept { return cancellation_.observe(); }

Status CompositionRoot::shutdown() { return shutdown(domain::SteadyTimePoint::clock::now() + defaultShutdownBudget); }

Status CompositionRoot::shutdown(domain::SteadyTimePoint deadline) {
    if (state_ == State::Closed) {
        if (shutdownException_) {
            std::rethrow_exception(shutdownException_);
        }
        return shutdownResult_;
    }
    const bool wasRunning = state_ == State::Running;
    if (!wasRunning && state_ != State::Created) {
        return error(domain::ErrorCode::InvalidState, "composition.shutdown_invalid_state");
    }

    if (dispatching_) {
        return error(domain::ErrorCode::Busy, "composition.command_in_flight");
    }
    // Preserve the first failure while continuing to join workers and release their resources.
    const auto finishStage = [&](Status status, const char* phase) {
        if (!shutdownResult_) {
            return;
        }
        if (!status) {
            if (status.error().code == domain::ErrorCode::DeadlineExceeded) {
                status.error().safeDetails.insert_or_assign("phase", phase);
            }
            shutdownResult_ = std::move(status);
        } else if (domain::SteadyTimePoint::clock::now() >= deadline) {
            shutdownResult_ = std::unexpected(domain::ServiceError{
                .code        = domain::ErrorCode::DeadlineExceeded,
                .messageKey  = "composition.shutdown_deadline_exceeded",
                .safeDetails = {{"phase", phase}},
            });
        }
    };
    auto quiesced = quiesce(wasRunning, deadline);
    try {
        const bool snapshotReady = quiesced.has_value();
        finishStage(std::move(quiesced), "quiesce");
        if (wasRunning) {
            if (snapshotReady) {
                finishStage(services_->savePlaybackState(*output_, deadline), "save");
            }
            finishStage(output_->stop(), "stop_audio");
            closeOutput();
            finishStage({}, "close_audio");
            finishStage(services_->checkpointStorage(deadline), "checkpoint");
        }
        releaseResources();
        finishStage({}, "release");
    } catch (...) {
        shutdownException_ = std::current_exception();
        if (state_ != State::Closed) {
            releaseResources();
        }
        throw;
    }
    return shutdownResult_;
}

Status CompositionRoot::quiesce(bool notify, domain::SteadyTimePoint deadline) noexcept {
    // 先收口所有入口，再通知外部并取消工作；防止关闭通知重入提交命令。
    // Close admission before notifying or cancelling so callbacks cannot submit new commands.
    state_ = State::Closing;
    if (notify) {
        services_->notifyClosing();
    }
    cancellation_.cancel();
    if (pluginsAttempted_) {
        return services_->quiesceWork(deadline);
    }
    return {};
}

void CompositionRoot::closeOutput() noexcept {
    if (audioAttempted_) {
        output_->close();
        audioAttempted_ = false;
    }
}

void CompositionRoot::releaseResources() noexcept {
    closeOutput();
    if (storageAttempted_) {
        services_->closeStorage();
        storageAttempted_ = false;
    }
    services_->releasePlatform();
    state_ = State::Closed;
}

void CompositionRoot::abandon() noexcept {
    if (state_ == State::Closed) {
        return;
    }
    static_cast<void>(quiesce(false, domain::SteadyTimePoint::clock::now() + defaultShutdownBudget));
    releaseResources();
}

}  // namespace toneferry::core::application
