#include "toneferry/core/audio/pcm_ring_buffer.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace toneferry::core::audio {
namespace {

std::size_t checkedSlots(PcmFormat format, std::size_t capacity) {
    const auto stride = format.bytesPerFrame();
    if (format.sampleRate == 0 || stride == 0 || capacity == 0) {
        throw std::invalid_argument("invalid PCM ring format or capacity");
    }
    if (capacity >= std::vector<std::byte>{}.max_size() / stride) {
        throw std::length_error("PCM ring exceeds addressable storage");
    }
    return capacity + 1;
}

std::size_t occupied(std::size_t read, std::size_t write, std::size_t slots) noexcept {
    return write >= read ? write - read : slots - (read - write);
}

}  // namespace

PcmRingBuffer::PcmRingBuffer(PcmFormat format, std::size_t capacityFrames)
    : format_(format), stride_(format.bytesPerFrame()), slots_(checkedSlots(format, capacityFrames)),
      storage_(slots_ * stride_) {}

WriteResult PcmRingBuffer::write(PcmView pcm) noexcept {
    if (pcm.bytes.size() % stride_ != 0 || pcm.bytes.size() / stride_ != pcm.frameCount) {
        return {0, WriteStatus::InvalidArgument};
    }
    const auto write = write_.load(std::memory_order_relaxed);
    const auto read  = read_.load(std::memory_order_acquire);
    const auto free  = slots_ - 1 - occupied(read, write, slots_);
    const auto count = std::min(pcm.frameCount, free);
    if (count != 0) {
        const auto first = std::min(count, slots_ - write);
        std::memcpy(storage_.data() + write * stride_, pcm.bytes.data(), first * stride_);
        if (count > first) {
            std::memcpy(storage_.data(), pcm.bytes.data() + first * stride_, (count - first) * stride_);
        }
        // Publish both parts only after copying the complete prefix.
        write_.store((write + count) % slots_, std::memory_order_release);
    }
    return {count, count == pcm.frameCount ? WriteStatus::Ok : WriteStatus::WouldBlock};
}

std::size_t PcmRingBuffer::readableFrames() const noexcept {
    return occupied(read_.load(std::memory_order_relaxed), write_.load(std::memory_order_acquire), slots_);
}

PcmView PcmRingBuffer::peek() noexcept {
    const auto read = read_.load(std::memory_order_relaxed);
    offered_        = std::min(occupied(read, write_.load(std::memory_order_acquire), slots_), slots_ - read);
    return {std::span<const std::byte>{storage_}.subspan(read * stride_, offered_ * stride_), offered_};
}

bool PcmRingBuffer::consume(std::size_t frames) noexcept {
    if (frames > offered_) {
        return false;
    }
    const auto read = read_.load(std::memory_order_relaxed);
    read_.store((read + frames) % slots_, std::memory_order_release);
    offered_ = 0;
    return true;
}

void PcmRingBuffer::clear() noexcept {
    read_.store(0, std::memory_order_relaxed);
    write_.store(0, std::memory_order_relaxed);
    offered_ = 0;
}

}  // namespace toneferry::core::audio
