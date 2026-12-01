#include "toneferry/core/application/composition_root.hpp"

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

Status CompositionRoot::shutdown() {
    if (state_ == State::Closed) {
        if (shutdownException_) {
            std::rethrow_exception(shutdownException_);
        }
        return shutdownResult_;
    }
    if (state_ == State::Created) {
        abandon();
        return {};
    }
    if (state_ != State::Running) {
        return error(domain::ErrorCode::InvalidState, "composition.shutdown_invalid_state");
    }

    if (dispatching_) {
        return error(domain::ErrorCode::Busy, "composition.command_in_flight");
    }
    quiesce(true);
    try {
        // 在设备、数据库都可用时保存状态；记录首个失败，但继续执行清理。
        // Save while device timing and storage remain available; keep the first failure and continue cleanup.
        auto result  = services_->savePlaybackState(*output_);
        auto stopped = output_->stop();
        closeOutput();
        auto checkpointed = services_->checkpointStorage();
        if (!result) {
            shutdownResult_ = std::move(result);
        } else if (!stopped) {
            shutdownResult_ = std::move(stopped);
        } else {
            shutdownResult_ = std::move(checkpointed);
        }
    } catch (...) {
        shutdownException_ = std::current_exception();
        releaseResources();
        throw;
    }
    // 返回值拷贝可能分配内存；在清理异常处理范围之外返回，避免重复释放。
    // Return outside the cleanup handler so a failed result copy cannot repeat cleanup.
    releaseResources();
    return shutdownResult_;
}

void CompositionRoot::quiesce(bool notify) noexcept {
    // 先收口所有入口，再通知外部并取消工作；防止关闭通知重入提交命令。
    // Close admission before notifying or cancelling so callbacks cannot submit new commands.
    state_ = State::Closing;
    if (notify) {
        services_->notifyClosing();
    }
    cancellation_.cancel();
    if (pluginsAttempted_) {
        services_->quiesceWork();
    }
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
    quiesce(false);
    releaseResources();
}

}  // namespace toneferry::core::application
