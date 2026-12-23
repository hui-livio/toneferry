module ToneFerry.Core.Application;

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;

namespace tone_ferry::core::application
{
namespace
{

std::unexpected<domain::ServiceError> error(domain::ErrorCode code, const char* messageKey)
{
    return std::unexpected(domain::ServiceError{.code_ = code, .messageKey_ = messageKey, .safeDetails_ = {}});
}

class ScopedFlag
{
public:
    explicit ScopedFlag(bool& flag) : flag_{flag}
    {
        flag_ = true;
    }

    ~ScopedFlag()
    {
        flag_ = false;
    }

    ScopedFlag(const ScopedFlag&)            = delete;
    ScopedFlag& operator=(const ScopedFlag&) = delete;

private:
    bool& flag_;
};

} /* namespace */

CompositionRoot::CompositionRoot(std::unique_ptr<ICompositionServices> services,
                                 std::unique_ptr<audio::IAudioOutput>  output)
    : services_{std::move(services)}, output_{std::move(output)}
{
    if (!services_ || !output_)
    {
        throw std::invalid_argument("CompositionRoot requires lifecycle services and an audio output");
    }
}

CompositionRoot::~CompositionRoot()
{
    abandon();
}

Status CompositionRoot::start(audio::PcmFormat format, audio::DeviceSelection selection)
{
    if (state_ != State::Created)
    {
        return error(domain::ErrorCode::InvalidState, "composition.start_invalid_state");
    }
    state_ = State::Starting;
    try
    {
        /* 先记下已尝试的步骤，失败时也能回收部分初始化的资源。 */
        workers_.start();
        storageAttempted_ = true;
        if (auto opened{workers_.run_lifecycle(WorkerDomain::Database,
                                               [this, &selection] {
                                                   auto ready{services_->open_storage()};
                                                   return ready ? services_->resolve_output(selection) : ready;
                                               })};
            !opened)
        {
            abandon();
            return opened;
        }
        pluginsAttempted_ = true;
        if (auto started{
                workers_.run_lifecycle(WorkerDomain::Plugin, [this] { return services_->start_plugin_worker(); })};
            !started)
        {
            abandon();
            return started;
        }
        audioAttempted_ = true;
        if (auto opened{workers_.run_lifecycle(WorkerDomain::Audio,
                                               [&] -> Status {
                                                   auto negotiated{output_->open(selection, format)};
                                                   if (!negotiated)
                                                   {
                                                       return std::unexpected(std::move(negotiated.error()));
                                                   }
                                                   /* en: Capture the negotiated route on Audio before admission; the
                                                      owner never queries hardware to present these details.
                                                      zh_CN: 在准入前由 Audio 捕获协商后的路由；拥有者呈现时不查询硬件。 */
                                                   route_       = std::move(selection);
                                                   openedAudio_ = {output_->opened_device_name(), *negotiated};
                                                   return {};
                                               })};
            !opened)
        {
            abandon();
            return opened;
        }
        workers_.open_admission();
        state_ = State::Running;
        return {};
    }
    catch (...)
    {
        abandon();
        throw;
    }
}

bool CompositionRoot::accepts_commands() const noexcept
{
    return state_ == State::Running;
}

const OpenAudioOutput* CompositionRoot::opened_audio_output() const noexcept
{
    return accepts_commands() ? &openedAudio_ : nullptr;
}

std::shared_ptr<const audio::OutputDeviceView> CompositionRoot::linked_device() const noexcept
{
    return accepts_commands() ? output_->linked_device() : nullptr;
}

Status CompositionRoot::dispatch(const std::function<Status()>& command)
{
    if (!accepts_commands())
    {
        return error(domain::ErrorCode::InvalidState, "composition.command_admission_closed");
    }
    if (dispatching_)
    {
        return error(domain::ErrorCode::Busy, "composition.command_in_flight");
    }
    if (!command)
    {
        return error(domain::ErrorCode::InvalidArgument, "composition.empty_command");
    }
    const ScopedFlag guard{dispatching_};
    return command();
}

Status CompositionRoot::post(WorkerDomain target, domain::OperationContext context, DomainWork work,
                             DomainCompletion completion)
{
    return workers_.post(target, std::move(context), std::move(work), std::move(completion));
}

Status CompositionRoot::post_database_reply(domain::OperationContext context, DomainWork work, DomainCompletion reply)
{
    return workers_.post(WorkerDomain::Database, std::move(context), std::move(work), std::move(reply), true);
}

Status CompositionRoot::post_audio(domain::OperationContext context, AudioWork work, DomainCompletion completion)
{
    if (!work)
    {
        return error(domain::ErrorCode::InvalidArgument, "composition.empty_audio_work");
    }
    return post(
        WorkerDomain::Audio, std::move(context),
        [this, work = std::move(work)](const domain::OperationContext& operation, std::stop_token stop) mutable {
            /* en: The serial Audio worker owns reopen state. Never replay a failed task or let
             * a newly negotiated format invalidate the startup PCM contract.
             * zh_CN: 串行 Audio 工作线程持有重开状态。不重放失败任务，也不让新协商格式改变启动时的 PCM 契约。 */
            if (reopenOutput_)
            {
                const auto opened{output_->open(route_, openedAudio_.format_)};
                if (!opened || *opened != openedAudio_.format_)
                {
                    output_->close();
                    return Status{error(domain::ErrorCode::AudioDeviceUnavailable, "audio.device_unavailable")};
                }
                reopenOutput_ = false;
            }
            auto result{work(*output_, openedAudio_.format_, operation, stop)};
            if (!result && result.error().code_ == domain::ErrorCode::AudioDeviceUnavailable &&
                route_.mode_ == audio::DeviceRouteMode::Fixed)
            {
                output_->close();
                reopenOutput_ = true;
            }
            return result;
        },
        std::move(completion));
}

bool CompositionRoot::deliver_one(bool wait)
{
    if (!accepts_commands() || dispatching_ || delivering_)
    {
        return false;
    }
    const ScopedFlag guard{delivering_};
    return workers_.deliver_one(wait);
}

domain::CancellationView CompositionRoot::work_cancellation() const noexcept
{
    return cancellation_.observe();
}

Status CompositionRoot::shutdown()
{
    return shutdown(domain::SteadyTimePoint::clock::now() + kDefaultShutdownBudget);
}

Status CompositionRoot::shutdown(domain::SteadyTimePoint deadline)
{
    if (state_ == State::Closed)
    {
        if (shutdownException_)
        {
            std::rethrow_exception(shutdownException_);
        }
        return shutdownResult_;
    }
    const bool wasRunning{state_ == State::Running};
    if (!wasRunning && state_ != State::Created)
    {
        return error(domain::ErrorCode::InvalidState, "composition.shutdown_invalid_state");
    }

    if (dispatching_ || delivering_)
    {
        return error(domain::ErrorCode::Busy, "composition.command_in_flight");
    }
    /* Preserve the first failure while continuing to join workers and release their resources. */
    const auto finishStage{[&](Status status, const char* phase) {
        if (!shutdownResult_)
        {
            return;
        }
        if (!status)
        {
            if (status.error().code_ == domain::ErrorCode::DeadlineExceeded)
            {
                status.error().safeDetails_.insert_or_assign("phase", phase);
            }
            shutdownResult_ = std::move(status);
        }
        else if (domain::SteadyTimePoint::clock::now() >= deadline)
        {
            shutdownResult_ = std::unexpected(domain::ServiceError{
                .code_        = domain::ErrorCode::DeadlineExceeded,
                .messageKey_  = "composition.shutdown_deadline_exceeded",
                .safeDetails_ = {{"phase", phase}},
            });
        }
    }};
    auto       quiesced{quiesce(wasRunning, deadline)};
    try
    {
        const bool snapshotReady{quiesced.has_value()};
        finishStage(std::move(quiesced), "quiesce");
        finishStage(stop_plugins(deadline), "stop_plugin");
        if (wasRunning)
        {
            if (snapshotReady)
            {
                audio::OutputTiming timing{};
                bool                released{};
                auto                sampled{workers_.run_lifecycle(WorkerDomain::Audio, [&] -> Status {
                    /* en: A released fixed output has no clock to sample. Preserve the confirmed
                     * checkpoint without reporting an expected absence as a new shutdown failure.
                     * zh_CN: 已释放的固定输出没有可采样时钟。保留已确认断点，不把预期的缺失上报为新的关停故障。 */
                    if (reopenOutput_)
                    {
                        released = true;
                        return {};
                    }
                    auto current{output_->query_timing()};
                    if (!current)
                    {
                        return std::unexpected(std::move(current.error()));
                    }
                    timing = *current;
                    return {};
                })};
                auto                observation{std::move(sampled).transform([&] { return timing; })};
                finishStage(observation ? Status{} : Status{std::unexpected(observation.error())}, "sample_audio");
                if (released)
                    observation = error(domain::ErrorCode::AudioDeviceUnavailable, "audio.device_unavailable");
                auto checkpoint{services_->capture_playback_state(observation, deadline)};
                if (checkpoint)
                {
                    finishStage(workers_.run_lifecycle(
                                    WorkerDomain::Database,
                                    [&] { return services_->save_playback_state(std::move(*checkpoint), deadline); }),
                                "save");
                }
                else
                {
                    finishStage(std::unexpected(std::move(checkpoint.error())), "save");
                }
            }
            finishStage(workers_.run_lifecycle(WorkerDomain::Audio,
                                               [this] { return reopenOutput_ ? Status{} : output_->stop(); }),
                        "stop_audio");
            close_output();
            finishStage({}, "close_audio");
            finishStage(
                workers_.run_lifecycle(WorkerDomain::Database, [&] { return services_->checkpoint_storage(deadline); }),
                "checkpoint");
        }
        release_resources(deadline);
        finishStage({}, "release");
    }
    catch (...)
    {
        shutdownException_ = std::current_exception();
        if (state_ != State::Closed)
        {
            release_resources(deadline);
        }
        throw;
    }
    return shutdownResult_;
}

Status CompositionRoot::quiesce(bool notify, domain::SteadyTimePoint deadline) noexcept
{
    /* 先收口所有入口，再通知外部并取消工作，防止关闭通知重入提交命令。 */
    workers_.close_admission();
    state_ = State::Closing;
    if (notify)
    {
        services_->notify_closing();
    }
    cancellation_.cancel();
    workers_.cancel_and_drain();
    if (pluginsAttempted_)
    {
        return services_->quiesce_work(deadline);
    }
    return {};
}

Status CompositionRoot::stop_plugins(domain::SteadyTimePoint deadline)
{
    if (!std::exchange(pluginsAttempted_, false))
    {
        return {};
    }
    const auto stop{[&] { return services_->stop_plugin_worker(deadline); }};
    return workers_.run_lifecycle(WorkerDomain::Plugin, std::cref(stop));
}

void CompositionRoot::close_output() noexcept
{
    if (audioAttempted_)
    {
        const auto close{[this]() noexcept -> Status {
            output_->close();
            return {};
        }};
        static_cast<void>(workers_.run_lifecycle(WorkerDomain::Audio, std::cref(close)));
        audioAttempted_ = false;
    }
}

void CompositionRoot::release_resources(domain::SteadyTimePoint deadline) noexcept
{
    try
    {
        static_cast<void>(stop_plugins(deadline));
    }
    catch (...)
    {
        /* Keep unwinding the remaining services after a plugin cleanup exception. */
    }
    close_output();
    if (storageAttempted_)
    {
        const auto close{[this]() noexcept -> Status {
            services_->close_storage();
            return {};
        }};
        /* Reference wrapping keeps the noexcept cleanup callback allocation-free. */
        static_cast<void>(workers_.run_lifecycle(WorkerDomain::Database, std::cref(close)));
        storageAttempted_ = false;
    }
    workers_.join();
    services_->release_platform();
    state_ = State::Closed;
}

void CompositionRoot::abandon() noexcept
{
    if (state_ == State::Closed)
    {
        return;
    }
    const auto deadline{domain::SteadyTimePoint::clock::now() + kDefaultShutdownBudget};
    static_cast<void>(quiesce(false, deadline));
    release_resources(deadline);
}

} /* namespace tone_ferry::core::application */
