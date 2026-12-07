#include <catch2/catch_test_macros.hpp>

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.Test.MockByteStream;

namespace
{
using namespace tone_ferry::core::audio;
using test::MockByteStream;
using tone_ferry::core::domain::ErrorCode;

constexpr std::byte kA{0xa1}, kB{0xb2}, kC{0xc3}, kUntouched{0xff};

TEST_CASE("scripted stream distinguishes short reads, stalls and EOF", "[audio][stream]")
{
    MockByteStream stream{
        {kA, kB, kC},
        {1, 0, 8, 0}
    };
    std::array buffer{kUntouched, kUntouched};
    const auto empty = stream.read({});
    REQUIRE_FALSE(empty);
    CHECK(empty.error().code_ == ErrorCode::InvalidArgument);
    const auto first = read_validated(stream, buffer);
    REQUIRE(first);
    CHECK(first->status_ == ReadStatus::Progress);
    CHECK(first->bytes_ == 1);
    CHECK(buffer == std::array{kA, kUntouched});

    const auto stalled = stream.read(buffer);
    REQUIRE(stalled);
    CHECK(stalled->status_ == ReadStatus::WouldBlock);
    CHECK(stalled->bytes_ == 0);
    CHECK(buffer == std::array{kA, kUntouched});
    const auto last = stream.read(buffer);
    REQUIRE(last);
    CHECK(last->status_ == ReadStatus::Progress);
    CHECK(last->bytes_ == 2);
    CHECK(buffer == std::array{kB, kC});
    for (int attempt = 0; attempt < 2; ++attempt)
    {
        const auto eof = stream.read(buffer);
        REQUIRE(eof);
        CHECK(eof->status_ == ReadStatus::EndOfStream);
        CHECK(eof->bytes_ == 0);
    }
    REQUIRE(stream.seek({SeekOrigin::Begin, 0}));
    // EOF and seek did not consume or rewind the remaining scripted stall.
    const auto resumed = stream.read(buffer);
    REQUIRE(resumed);
    CHECK(resumed->status_ == ReadStatus::WouldBlock);
    const auto unscripted = stream.read(buffer);
    REQUIRE(unscripted);
    CHECK(unscripted->bytes_ == 2);
    CHECK(buffer == std::array{kA, kB});
}

TEST_CASE("finite stream validates seeks without disturbing the cursor", "[audio][stream]")
{
    MockByteStream stream{
        {kA, kB, kC}
    };
    const auto caps = stream.capabilities();
    REQUIRE(caps.readable_);
    CHECK(caps.finite_);
    CHECK(caps.seekable_);
    CHECK(caps.size_ == 3);
    const auto end = stream.seek({SeekOrigin::End, 0});
    REQUIRE(end);
    CHECK(end->position_ == 3);
    const auto back = stream.seek({SeekOrigin::End, -1});
    REQUIRE(back);
    CHECK(back->position_ == 2);
    const auto relative = stream.seek({SeekOrigin::Current, -1});
    REQUIRE(relative);
    CHECK(relative->position_ == 1);
    for (auto offset : {std::numeric_limits<std::int64_t>::min(), std::int64_t{-2}, std::int64_t{3},
                        std::numeric_limits<std::int64_t>::max()})
    {
        const auto invalid = stream.seek({SeekOrigin::Current, offset});
        REQUIRE_FALSE(invalid);
        CHECK(invalid.error().code_ == ErrorCode::InvalidArgument);
    }
    std::array buffer{kUntouched};
    REQUIRE(stream.read(buffer));
    CHECK(buffer.front() == kB);
}

TEST_CASE("nonseekable stream can be cancelled after a stall", "[audio][stream]")
{
    MockByteStream stream{{kA}, {0}, false};
    std::array     buffer{kUntouched};
    REQUIRE_FALSE(stream.capabilities().seekable_);
    const auto unsupported = stream.seek({SeekOrigin::Begin, 0});
    REQUIRE_FALSE(unsupported);
    CHECK(unsupported.error().code_ == ErrorCode::Unsupported);
    const auto stalled = stream.read(buffer);
    REQUIRE(stalled);
    CHECK(stalled->status_ == ReadStatus::WouldBlock);

    std::jthread canceller{[&] { static_cast<void>(stream.cancel()); }};
    canceller.join();
    const auto read = stream.read(buffer);
    REQUIRE_FALSE(read);
    CHECK(read.error().code_ == ErrorCode::Cancelled);
    CHECK(buffer.front() == kUntouched);
    REQUIRE(stream.cancel());
    const auto seek = stream.seek({SeekOrigin::Begin, 0});
    REQUIRE_FALSE(seek);
    CHECK(seek.error().code_ == ErrorCode::Cancelled);
}
}  // namespace
