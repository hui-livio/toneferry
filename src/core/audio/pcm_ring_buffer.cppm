export module ToneFerry.Core.Audio:PcmRingBuffer;

import std;
import :AudioOutput;

export namespace tone_ferry::core::audio
{

/**
 * @brief Preallocated whole-frame FIFO for one decoder and one output consumer.
 * zh_CN: 单生产者、单消费者可并发；读写路径不分配内存、不等待数据或空间。
 */
class PcmRingBuffer final
{
public:
    /**
     * @brief Allocate before starting the pipeline. Invalid format or zero capacity throws invalid_argument.
     * zh_CN: 容量单位为帧，不要求为二的幂；无法表示的容量抛出 length_error。
     */
    PcmRingBuffer(PcmFormat format, std::size_t capacityFrames);

    [[nodiscard]] PcmFormat format() const noexcept
    {
        return format_;
    }

    /**
     * @brief Producer only: copy the prefix that fits, reporting WouldBlock for an unaccepted tail.
     * zh_CN: 输入必须是指定格式的完整帧，且不得与本缓冲区重叠；非法输入不写入任何数据。
     */
    [[nodiscard]] WriteResult write(PcmView pcm) noexcept;

    /**
     * @brief Consumer only: sample the total readable frames, including both sides of a wrap.
     * zh_CN: 供消费者判断水位；空缓冲本身不表示解码结束。
     */
    [[nodiscard]] std::size_t readable_frames() const noexcept;
    /**
     * @brief Consumer only: borrow the first contiguous readable prefix; empty means no frames available.
     * zh_CN: 借用期间生产者可继续写入；调用 consume 或清空后不得再使用旧视图。
     */
    [[nodiscard]] PcmView peek() noexcept;
    /**
     * @brief Consumer only: release an accepted prefix of the last peek, then peek again.
     * zh_CN: 只提交后端实际接收的帧数；超出最近视图时返回 false 且不移动读指针。
     */
    [[nodiscard]] bool consume(std::size_t frames) noexcept;
    /**
     * @brief Discard queued frames only after both participants and borrowed views are quiescent.
     * zh_CN: 仅在两端停止且无视图在用时清空（例如 seek）；不重新分配存储。
     */
    void clear() noexcept;

private:
    const PcmFormat        format_;
    const std::size_t      stride_;
    const std::size_t      slots_; /* Includes one sentinel slot to distinguish full from empty. */
    std::vector<std::byte> storage_;
    std::atomic_size_t     read_{0};
    std::atomic_size_t     write_{0};
    std::size_t            offered_ = 0; /* Consumer only. */
};

} /* namespace tone_ferry::core::audio */
