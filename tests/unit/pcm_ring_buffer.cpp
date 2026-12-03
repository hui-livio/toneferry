#include "toneferry/core/audio/pcm_ring_buffer.hpp"

#include "mock_audio_output.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstdint>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
using namespace toneferry::core::audio;
constexpr PcmFormat format{.sampleRate = 48'000, .layout = ChannelLayout::Stereo, .sampleType = SampleType::Signed16};

const char* statusName(WriteStatus status) noexcept {
    switch (status) {
    case WriteStatus::Ok:
        return "Ok";
    case WriteStatus::WouldBlock:
        return "WouldBlock";
    case WriteStatus::InvalidState:
        return "InvalidState";
    case WriteStatus::InvalidArgument:
        return "InvalidArgument";
    case WriteStatus::DeviceUnavailable:
        return "DeviceUnavailable";
    case WriteStatus::Failed:
        return "Failed";
    }
    return "Unknown";
}

TEST_CASE("PCM ring preserves short writes across wrap and output backpressure", "[audio][ring]") {
    constexpr std::size_t                                  frames = 5;
    std::array<std::byte, frames * format.bytesPerFrame()> bytes{};
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        bytes[i] = static_cast<std::byte>(i + 1);
    }
    const auto            expected = bytes;
    PcmRingBuffer         ring{format, 3};
    test::MockAudioOutput output{
        frames, {2, 0, 2, 1}
    };
    REQUIRE(output.open({}, format));
    REQUIRE(output.start());
    REQUIRE(ring.peek().bytes.empty());
    const auto initial = ring.write({bytes, frames});
    REQUIRE(initial.acceptedFrames == 3);
    REQUIRE(initial.status == WriteStatus::WouldBlock);
    const PcmView tail{std::span{bytes}.subspan(3 * format.bytesPerFrame()), 2};
    std::ranges::fill(std::span{bytes}.first(3 * format.bytesPerFrame()), std::byte{});
    const auto full = ring.write(tail);
    REQUIRE(full.acceptedFrames == 0);
    REQUIRE(full.status == WriteStatus::WouldBlock);
    // Pump one contiguous prefix per scheduling attempt, never retry in a busy loop.
    const auto pump = [&](std::size_t available, std::size_t accepted, WriteStatus status) {
        const auto view = ring.peek();
        REQUIRE(view.frameCount == available);
        const auto written = output.submitPcm(view);
        REQUIRE(written.status == status);
        REQUIRE(written.acceptedFrames == accepted);
        REQUIRE(ring.consume(written.acceptedFrames));
    };
    pump(3, 2, WriteStatus::WouldBlock);
    const auto wrapped = ring.write(tail);
    REQUIRE(wrapped.acceptedFrames == 2);
    REQUIRE(wrapped.status == WriteStatus::Ok);
    std::ranges::fill(bytes, std::byte{});
    REQUIRE(ring.readableFrames() == 3);
    pump(2, 0, WriteStatus::WouldBlock);
    REQUIRE(ring.readableFrames() == 3);
    pump(2, 2, WriteStatus::Ok);
    pump(1, 1, WriteStatus::Ok);
    REQUIRE(ring.peek().frameCount == 0);
    REQUIRE(ring.readableFrames() == 0);
    REQUIRE(std::ranges::equal(output.capturedBytes(), expected));
}

TEST_CASE("PCM ring rejects invalid frames and clears only queued data", "[audio][ring]") {
    constexpr auto max = std::numeric_limits<std::size_t>::max();
    REQUIRE_THROWS_AS((PcmRingBuffer{format, 0}), std::invalid_argument);
    REQUIRE_THROWS_AS((PcmRingBuffer{PcmFormat{}, 1}), std::invalid_argument);
    REQUIRE_THROWS_AS((PcmRingBuffer{format, max}), std::length_error);
    PcmRingBuffer                                 ring{format, 1};
    std::array<std::byte, format.bytesPerFrame()> frame{};
    REQUIRE(ring.write({frame, max}).status == WriteStatus::InvalidArgument);
    REQUIRE(ring.write({std::span{frame}.first(1), 0}).status == WriteStatus::InvalidArgument);
    REQUIRE(ring.write({{}, 0}).status == WriteStatus::Ok);
    REQUIRE(ring.readableFrames() == 0);
    REQUIRE(ring.write({frame, 1}).status == WriteStatus::Ok);
    REQUIRE_FALSE(ring.consume(1));  // No borrowed prefix yet.
    REQUIRE(ring.peek().frameCount == 1);
    REQUIRE_FALSE(ring.consume(2));
    REQUIRE(ring.readableFrames() == 1);
    ring.clear();
    REQUIRE_FALSE(ring.consume(1));
    REQUIRE(ring.peek().frameCount == 0);
    frame.back() = std::byte{0xff};
    REQUIRE(ring.write({frame, 1}).acceptedFrames == 1);
    REQUIRE(std::ranges::equal(ring.peek().bytes, frame));
    REQUIRE(ring.consume(1));
}

TEST_CASE("PCM ring resumes after underrun without exposing unaccepted frames", "[audio][ring]") {
    PcmRingBuffer                                 ring{format, 2};
    std::array<std::byte, format.bytesPerFrame()> frame{};
    REQUIRE(ring.write({frame, 1}).acceptedFrames == 1);
    REQUIRE(ring.peek().frameCount == 1);
    REQUIRE(ring.consume(1));
    REQUIRE(ring.peek().bytes.empty());

    frame.front() = std::byte{42};
    REQUIRE(ring.write({frame, 1}).acceptedFrames == 1);
    REQUIRE_FALSE(ring.consume(1));  // The empty peek cannot acknowledge newly published frames.
    const auto resumed = ring.peek();
    REQUIRE(resumed.frameCount == 1);
    REQUIRE(std::ranges::equal(resumed.bytes, frame));
    REQUIRE(ring.consume(1));
}

TEST_CASE("PCM ring hands frames between one producer and one consumer", "[audio][ring]") {
    constexpr std::size_t rounds = 1024;
    const auto            frame  = [](std::size_t i) {
        return std::array{static_cast<std::byte>(i & 255), static_cast<std::byte>(i >> 8)};
    };
    constexpr PcmFormat mono{.sampleRate = 48'000, .layout = ChannelLayout::Mono, .sampleType = SampleType::Signed16};
    PcmRingBuffer       ring{mono, 2};
    REQUIRE(ring.write({frame(0), 1}).acceptedFrames == 1);
    std::barrier boundary{2};
    bool         producerOk = true;
    std::jthread producer{[&] {
        for (std::size_t i = 1; i <= rounds; ++i) {
            if (ring.write({frame(i), 1}).acceptedFrames != 1) {
                producerOk = false;
            }
            boundary.arrive_and_wait();
        }
    }};
    bool         consumerOk = true;
    for (std::size_t i = 0; i < rounds; ++i) {
        const auto view = ring.peek();
        if (view.frameCount == 0 || !std::ranges::equal(view.bytes.first(mono.bytesPerFrame()), frame(i)) ||
            !ring.consume(1)) {
            consumerOk = false;
        }
        boundary.arrive_and_wait();
    }
    producer.join();
    REQUIRE(producerOk);
    REQUIRE(consumerOk);
    REQUIRE(std::ranges::equal(ring.peek().bytes, frame(rounds)));
}

TEST_CASE("PCM ring publishes ordered frames without per-batch synchronization", "[audio][ring][spsc]") {
    using Clock                    = std::chrono::steady_clock;
    constexpr std::size_t capacity = 13, writeBatch = 19, readBatch = 7;
    constexpr std::size_t frames = 65537;
    static_assert(sizeof(std::uint32_t) == format.bytesPerFrame());
    std::vector<std::uint32_t> sequence(frames);
    std::iota(sequence.begin(), sequence.end(), std::uint32_t{0});
    const auto    source = std::span<const std::uint32_t>{sequence};
    PcmRingBuffer ring{format, capacity};
    const auto    deadline = Clock::now() + std::chrono::seconds{10};

    // The ring alone publishes each payload and frees each slot. No per-batch handshake.
    std::atomic_bool writeFailed{false};  // Failure notification only; never publishes PCM.
    std::size_t      sent = 0;
    WriteResult      invalidResult{};  // Like sent, inspected only after join.
    std::jthread     producer{[&](std::stop_token stop) {
        while (sent < frames && !stop.stop_requested() && Clock::now() < deadline) {
            const auto batch  = source.subspan(sent, std::min(writeBatch, frames - sent));
            const auto result = ring.write({std::as_bytes(batch), batch.size()});
            if (result.acceptedFrames > batch.size() ||
                result.status != (result.acceptedFrames == batch.size() ? WriteStatus::Ok : WriteStatus::WouldBlock)) {
                invalidResult = result;
                writeFailed.store(true, std::memory_order_relaxed);
                return;
            }
            sent += result.acceptedFrames;
            if (result.acceptedFrames == 0) {
                std::this_thread::yield();
            }
        }
    }};

    std::size_t received = 0;
    while (received < frames && !writeFailed.load(std::memory_order_relaxed) && Clock::now() < deadline) {
        const auto view = ring.peek();
        if (view.frameCount == 0) {
            std::this_thread::yield();
            continue;
        }
        REQUIRE(view.frameCount <= std::min(capacity, frames - received));
        REQUIRE(view.bytes.size() == view.frameCount * format.bytesPerFrame());
        const auto count    = std::min(readBatch, view.frameCount);
        const auto expected = std::as_bytes(source.subspan(received, count));
        CAPTURE(received);
        REQUIRE(std::ranges::equal(view.bytes.first(expected.size()), expected));
        REQUIRE(ring.consume(count));
        received += count;
    }
    producer.join();
    if (writeFailed.load(std::memory_order_relaxed)) {
        FAIL("Invalid ring.write result: frameOffset="
             << sent << ", requestedFrames=" << std::min(writeBatch, frames - sent)
             << ", acceptedFrames=" << invalidResult.acceptedFrames << ", status=" << statusName(invalidResult.status)
             << " (" << static_cast<unsigned>(invalidResult.status) << ")");
    }
    if (sent != frames || received != frames) {
        FAIL("PCM transfer timed out: sent=" << sent << ", received=" << received << ", total=" << frames);
    }
    REQUIRE(ring.readableFrames() == 0);
}
}  // namespace
