export module ToneFerry.Test.VirtualClock;

import std;
import ToneFerry.Core.Domain;

export namespace tone_ferry::test
{

/**
 * @brief Manually driven monotonic clock shared by the threads of one fixture.
 * zh_CN: 每个实例从单调时钟原点开始，仅在显式推进时改变，不依赖真实时间。
 */
class VirtualClock
{
public:
    [[nodiscard]] core::domain::SteadyTimePoint now() const noexcept
    {
        const std::lock_guard lock{mutex_};
        return now_;
    }

    /**
     * @brief Move to an exact test deadline; reject backwards motion.
     * zh_CN: 推进到指定时刻，拒绝回拨并保持原值。
     */
    void advance_to(core::domain::SteadyTimePoint target)
    {
        const std::lock_guard lock{mutex_};
        if (target < now_)
        {
            throw std::invalid_argument{"virtual clock cannot move backwards"};
        }
        now_ = target;
    }

    /**
     * @brief Advance by a nonnegative duration without wrapping around.
     * zh_CN: 按时长推进，负值或溢出不会改变时钟。
     */
    void advance_by(core::domain::SteadyDuration delta)
    {
        const std::lock_guard lock{mutex_};
        if (delta < core::domain::SteadyDuration::zero())
        {
            throw std::invalid_argument{"virtual clock cannot move backwards"};
        }
        if (delta > core::domain::SteadyTimePoint::max() - now_)
        {
            throw std::overflow_error{"virtual clock range exceeded"};
        }
        now_ += delta;
    }

private:
    mutable std::mutex            mutex_;
    core::domain::SteadyTimePoint now_{};
};

} /* namespace tone_ferry::test */
