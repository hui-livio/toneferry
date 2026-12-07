#include <catch2/catch_test_macros.hpp>

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Test.MockAudioOutput;

namespace
{
using namespace tone_ferry::core::audio;
constexpr PcmFormat kFormat{
    .sampleRate_ = 48'000, .layout_ = ChannelLayout::Stereo, .sampleType_ = SampleType::Signed16};

const char* status_name(WriteStatus status) noexcept
{
    switch (status)
    {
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

TEST_CASE("PCM ring preserves short writes across wrap and output backpressure", "[audio][ring]")
{
    constexpr std::size_t                                      kFrames = 5;
    std::array<std::byte, kFrames * kFormat.bytes_per_frame()> bytes{};
    for (std::size_t i = 0; i < bytes.size(); ++i)
    {
        bytes[i] = static_cast<std::byte>(i + 1);
    }
    const auto            expected = bytes;
    PcmRingBuffer         ring{kFormat, 3};
    test::MockAudioOutput output{
        kFrames, {2, 0, 2, 1}
    };
    REQUIRE(output.open({}, kFormat));
    REQUIRE(output.start());
    REQUIRE(ring.peek().bytes_.empty());
    const auto initial = ring.write({bytes, kFrames});
    REQUIRE(initial.acceptedFrames_ == 3);
    REQUIRE(initial.status_ == WriteStatus::WouldBlock);
    const PcmView tail{std::span{bytes}.subspan(3 * kFormat.bytes_per_frame()), 2};
    std::ranges::fill(std::span{bytes}.first(3 * kFormat.bytes_per_frame()), std::byte{});
    const auto full = ring.write(tail);
    REQUIRE(full.acceptedFrames_ == 0);
    REQUIRE(full.status_ == WriteStatus::WouldBlock);
    // Pump one contiguous prefix per scheduling attempt, never retry in a busy loop.
    const auto pump = [&](std::size_t available, std::size_t accepted, WriteStatus status) {
        const auto view = ring.peek();
        REQUIRE(view.frameCount_ == available);
        const auto written = output.submit_pcm(view);
        REQUIRE(written.status_ == status);
        REQUIRE(written.acceptedFrames_ == accepted);
        REQUIRE(ring.consume(written.acceptedFrames_));
    };
    pump(3, 2, WriteStatus::WouldBlock);
    const auto wrapped = ring.write(tail);
    REQUIRE(wrapped.acceptedFrames_ == 2);
    REQUIRE(wrapped.status_ == WriteStatus::Ok);
    std::ranges::fill(bytes, std::byte{});
    REQUIRE(ring.readable_frames() == 3);
    pump(2, 0, WriteStatus::WouldBlock);
    REQUIRE(ring.readable_frames() == 3);
    pump(2, 2, WriteStatus::Ok);
    pump(1, 1, WriteStatus::Ok);
    REQUIRE(ring.peek().frameCount_ == 0);
    REQUIRE(ring.readable_frames() == 0);
    REQUIRE(std::ranges::equal(output.captured_bytes(), expected));
}

TEST_CASE("PCM ring rejects invalid frames and clears only queued data", "[audio][ring]")
{
    constexpr auto kMax = std::numeric_limits<std::size_t>::max();
    REQUIRE_THROWS_AS((PcmRingBuffer{kFormat, 0}), std::invalid_argument);
    REQUIRE_THROWS_AS((PcmRingBuffer{PcmFormat{}, 1}), std::invalid_argument);
    REQUIRE_THROWS_AS((PcmRingBuffer{kFormat, kMax}), std::length_error);
    PcmRingBuffer                                    ring{kFormat, 1};
    std::array<std::byte, kFormat.bytes_per_frame()> frame{};
    REQUIRE(ring.write({frame, kMax}).status_ == WriteStatus::InvalidArgument);
    REQUIRE(ring.write({std::span{frame}.first(1), 0}).status_ == WriteStatus::InvalidArgument);
    REQUIRE(ring.write({{}, 0}).status_ == WriteStatus::Ok);
    REQUIRE(ring.readable_frames() == 0);
    REQUIRE(ring.write({frame, 1}).status_ == WriteStatus::Ok);
    REQUIRE_FALSE(ring.consume(1));  // No borrowed prefix yet.
    REQUIRE(ring.peek().frameCount_ == 1);
    REQUIRE_FALSE(ring.consume(2));
    REQUIRE(ring.readable_frames() == 1);
    ring.clear();
    REQUIRE_FALSE(ring.consume(1));
    REQUIRE(ring.peek().frameCount_ == 0);
    frame.back() = std::byte{0xff};
    REQUIRE(ring.write({frame, 1}).acceptedFrames_ == 1);
    REQUIRE(std::ranges::equal(ring.peek().bytes_, frame));
    REQUIRE(ring.consume(1));
}

TEST_CASE("PCM ring resumes after underrun without exposing unaccepted frames", "[audio][ring]")
{
    PcmRingBuffer                                    ring{kFormat, 2};
    std::array<std::byte, kFormat.bytes_per_frame()> frame{};
    REQUIRE(ring.write({frame, 1}).acceptedFrames_ == 1);
    REQUIRE(ring.peek().frameCount_ == 1);
    REQUIRE(ring.consume(1));
    REQUIRE(ring.peek().bytes_.empty());

    frame.front() = std::byte{42};
    REQUIRE(ring.write({frame, 1}).acceptedFrames_ == 1);
    REQUIRE_FALSE(ring.consume(1));  // The empty peek cannot acknowledge newly published frames.
    const auto resumed = ring.peek();
    REQUIRE(resumed.frameCount_ == 1);
    REQUIRE(std::ranges::equal(resumed.bytes_, frame));
    REQUIRE(ring.consume(1));
}

TEST_CASE("PCM ring hands frames between one producer and one consumer", "[audio][ring]")
{
    constexpr std::size_t kRounds = 1024;
    const auto            frame   = [](std::size_t i) {
        return std::array{static_cast<std::byte>(i & 255), static_cast<std::byte>(i >> 8)};
    };
    constexpr PcmFormat kMono{
        .sampleRate_ = 48'000, .layout_ = ChannelLayout::Mono, .sampleType_ = SampleType::Signed16};
    PcmRingBuffer ring{kMono, 2};
    REQUIRE(ring.write({frame(0), 1}).acceptedFrames_ == 1);
    std::barrier boundary{2};
    bool         producerOk = true;
    std::jthread producer{[&] {
        for (std::size_t i = 1; i <= kRounds; ++i)
        {
            if (ring.write({frame(i), 1}).acceptedFrames_ != 1)
            {
                producerOk = false;
            }
            boundary.arrive_and_wait();
        }
    }};
    bool         consumerOk = true;
    for (std::size_t i = 0; i < kRounds; ++i)
    {
        const auto view = ring.peek();
        if (view.frameCount_ == 0 || !std::ranges::equal(view.bytes_.first(kMono.bytes_per_frame()), frame(i)) ||
            !ring.consume(1))
        {
            consumerOk = false;
        }
        boundary.arrive_and_wait();
    }
    producer.join();
    REQUIRE(producerOk);
    REQUIRE(consumerOk);
    REQUIRE(std::ranges::equal(ring.peek().bytes_, frame(kRounds)));
}

TEST_CASE("PCM ring publishes ordered frames without per-batch synchronization", "[audio][ring][spsc]")
{
    using Clock                     = std::chrono::steady_clock;
    constexpr std::size_t kCapacity = 13, kWriteBatch = 19, kReadBatch = 7;
    constexpr std::size_t kFrames = 65537;
    static_assert(sizeof(std::uint32_t) == kFormat.bytes_per_frame());
    std::vector<std::uint32_t> sequence(kFrames);
    std::ranges::iota(sequence, std::uint32_t{0});
    const auto    source = std::span<const std::uint32_t>{sequence};
    PcmRingBuffer ring{kFormat, kCapacity};
    const auto    deadline = Clock::now() + std::chrono::seconds{10};

    // The ring alone publishes each payload and frees each slot. No per-batch handshake.
    std::atomic_bool writeFailed{false};  // Failure notification only; never publishes PCM.
    std::size_t      sent = 0;
    WriteResult      invalidResult{};  // Like sent, inspected only after join.
    std::jthread     producer{[&](std::stop_token stop) {
        while (sent < kFrames && !stop.stop_requested() && Clock::now() < deadline)
        {
            const auto batch  = source.subspan(sent, std::min(kWriteBatch, kFrames - sent));
            const auto result = ring.write({std::as_bytes(batch), batch.size()});
            if (result.acceptedFrames_ > batch.size() ||
                result.status_ != (result.acceptedFrames_ == batch.size() ? WriteStatus::Ok : WriteStatus::WouldBlock))
            {
                invalidResult = result;
                writeFailed.store(true, std::memory_order_relaxed);
                return;
            }
            sent += result.acceptedFrames_;
            if (result.acceptedFrames_ == 0)
            {
                std::this_thread::yield();
            }
        }
    }};

    std::size_t received = 0;
    while (received < kFrames && !writeFailed.load(std::memory_order_relaxed) && Clock::now() < deadline)
    {
        const auto view = ring.peek();
        if (view.frameCount_ == 0)
        {
            std::this_thread::yield();
            continue;
        }
        REQUIRE(view.frameCount_ <= std::min(kCapacity, kFrames - received));
        REQUIRE(view.bytes_.size() == view.frameCount_ * kFormat.bytes_per_frame());
        const auto count    = std::min(kReadBatch, view.frameCount_);
        const auto expected = std::as_bytes(source.subspan(received, count));
        CAPTURE(received);
        REQUIRE(std::ranges::equal(view.bytes_.first(expected.size()), expected));
        REQUIRE(ring.consume(count));
        received += count;
    }
    producer.join();
    if (writeFailed.load(std::memory_order_relaxed))
    {
        FAIL("Invalid ring.write result: frameOffset=" << sent
                                                       << ", requestedFrames=" << std::min(kWriteBatch, kFrames - sent)
                                                       << ", acceptedFrames=" << invalidResult.acceptedFrames_
                                                       << ", status=" << status_name(invalidResult.status_) << " ("
                                                       << static_cast<unsigned>(invalidResult.status_) << ")");
    }
    if (sent != kFrames || received != kFrames)
    {
        FAIL("PCM transfer timed out: sent=" << sent << ", received=" << received << ", total=" << kFrames);
    }
    REQUIRE(ring.readable_frames() == 0);
}
}  // namespace
