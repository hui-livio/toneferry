#include <catch2/catch_test_macros.hpp>

import std;
import toneferry.core.audio;
import toneferry.core.domain;
import toneferry.test.mock_byte_stream;

namespace {
using namespace toneferry::core::audio;
using test::MockByteStream;
using toneferry::core::domain::ErrorCode;

constexpr std::byte a{0xa1}, b{0xb2}, c{0xc3}, untouched{0xff};

TEST_CASE("scripted stream distinguishes short reads, stalls and EOF", "[audio][stream]") {
    MockByteStream stream{
        {a, b, c},
        {1, 0, 8, 0}
    };
    std::array buffer{untouched, untouched};
    const auto empty = stream.read({});
    REQUIRE_FALSE(empty);
    CHECK(empty.error().code == ErrorCode::InvalidArgument);
    const auto first = readValidated(stream, buffer);
    REQUIRE(first);
    CHECK(first->status == ReadStatus::Progress);
    CHECK(first->bytes == 1);
    CHECK(buffer == std::array{a, untouched});

    const auto stalled = stream.read(buffer);
    REQUIRE(stalled);
    CHECK(stalled->status == ReadStatus::WouldBlock);
    CHECK(stalled->bytes == 0);
    CHECK(buffer == std::array{a, untouched});
    const auto last = stream.read(buffer);
    REQUIRE(last);
    CHECK(last->status == ReadStatus::Progress);
    CHECK(last->bytes == 2);
    CHECK(buffer == std::array{b, c});
    for (int attempt = 0; attempt < 2; ++attempt) {
        const auto eof = stream.read(buffer);
        REQUIRE(eof);
        CHECK(eof->status == ReadStatus::EndOfStream);
        CHECK(eof->bytes == 0);
    }
    REQUIRE(stream.seek({SeekOrigin::Begin, 0}));
    // EOF and seek did not consume or rewind the remaining scripted stall.
    const auto resumed = stream.read(buffer);
    REQUIRE(resumed);
    CHECK(resumed->status == ReadStatus::WouldBlock);
    const auto unscripted = stream.read(buffer);
    REQUIRE(unscripted);
    CHECK(unscripted->bytes == 2);
    CHECK(buffer == std::array{a, b});
}

TEST_CASE("finite stream validates seeks without disturbing the cursor", "[audio][stream]") {
    MockByteStream stream{
        {a, b, c}
    };
    const auto caps = stream.capabilities();
    REQUIRE(caps.readable);
    CHECK(caps.finite);
    CHECK(caps.seekable);
    CHECK(caps.size == 3);
    const auto end = stream.seek({SeekOrigin::End, 0});
    REQUIRE(end);
    CHECK(end->position == 3);
    const auto back = stream.seek({SeekOrigin::End, -1});
    REQUIRE(back);
    CHECK(back->position == 2);
    const auto relative = stream.seek({SeekOrigin::Current, -1});
    REQUIRE(relative);
    CHECK(relative->position == 1);
    for (auto offset : {std::numeric_limits<std::int64_t>::min(), std::int64_t{-2}, std::int64_t{3},
                        std::numeric_limits<std::int64_t>::max()}) {
        const auto invalid = stream.seek({SeekOrigin::Current, offset});
        REQUIRE_FALSE(invalid);
        CHECK(invalid.error().code == ErrorCode::InvalidArgument);
    }
    std::array buffer{untouched};
    REQUIRE(stream.read(buffer));
    CHECK(buffer.front() == b);
}

TEST_CASE("nonseekable stream can be cancelled after a stall", "[audio][stream]") {
    MockByteStream stream{{a}, {0}, false};
    std::array     buffer{untouched};
    REQUIRE_FALSE(stream.capabilities().seekable);
    const auto unsupported = stream.seek({SeekOrigin::Begin, 0});
    REQUIRE_FALSE(unsupported);
    CHECK(unsupported.error().code == ErrorCode::Unsupported);
    const auto stalled = stream.read(buffer);
    REQUIRE(stalled);
    CHECK(stalled->status == ReadStatus::WouldBlock);

    std::jthread canceller{[&] { static_cast<void>(stream.cancel()); }};
    canceller.join();
    const auto read = stream.read(buffer);
    REQUIRE_FALSE(read);
    CHECK(read.error().code == ErrorCode::Cancelled);
    CHECK(buffer.front() == untouched);
    REQUIRE(stream.cancel());
    const auto seek = stream.seek({SeekOrigin::Begin, 0});
    REQUIRE_FALSE(seek);
    CHECK(seek.error().code == ErrorCode::Cancelled);
}
}  // namespace
