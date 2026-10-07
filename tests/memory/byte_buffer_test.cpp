#include "zeta/memory/byte_buffer.h"
#include "zeta/memory/resource_budget.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <limits>
#include <new>
#include <string_view>

TEST_CASE("ByteBuffer: appends text and binary data", "[memory][byte_buffer]") {
    zeta::ByteBuffer buffer;
    buffer.Reserve(16);
    buffer.Append("hello");

    const std::array<std::byte, 3> binary{
        std::byte{0x00}, std::byte{0x7f}, std::byte{0xff}};
    buffer.Append(binary);

    REQUIRE(buffer.Size() == 8);
    REQUIRE(!buffer.Empty());
    REQUIRE(buffer.ReadableBytes()[0] == std::byte{'h'});
    REQUIRE(buffer.ReadableBytes()[5] == std::byte{0x00});
    REQUIRE(buffer.ReadableBytes()[7] == std::byte{0xff});

    const zeta::ByteBufferView view = buffer.ReadableView();
    REQUIRE(view.Bytes().data() == buffer.ReadableBytes().data());
    REQUIRE(view.Subspan(5).AsStringView().size() == 3);
}

TEST_CASE("ByteBuffer: consumes a prefix and appends without losing data",
          "[memory][byte_buffer]") {
    zeta::ByteBuffer buffer;
    buffer.Append("prefix-payload");

    REQUIRE(buffer.Consume(7));
    REQUIRE(buffer.Size() == 7);
    REQUIRE(std::string_view(
                reinterpret_cast<const char*>(buffer.ReadableBytes().data()),
                buffer.Size()) == "payload");

    buffer.Append("-tail");
    REQUIRE(std::string_view(
                reinterpret_cast<const char*>(buffer.ReadableBytes().data()),
                buffer.Size()) == "payload-tail");
}

TEST_CASE("ByteBuffer: rejects consuming beyond readable data",
          "[memory][byte_buffer]") {
    zeta::ByteBuffer buffer;
    buffer.Append("data");

    REQUIRE_FALSE(buffer.Consume(5));
    REQUIRE(buffer.Size() == 4);
    REQUIRE(buffer.Consume(4));
    REQUIRE(buffer.Empty());

    buffer.Clear();
    REQUIRE(buffer.Empty());
}

TEST_CASE("ByteBuffer: appends its own readable bytes while compacting",
          "[memory][byte_buffer]") {
    zeta::ByteBuffer buffer(8);
    buffer.Append("abcdefgh");
    REQUIRE(buffer.Consume(2));

    buffer.Append(buffer.ReadableBytes());
    REQUIRE(buffer.ReadableView().AsStringView() == "cdefghcdefgh");
}

TEST_CASE("ByteBuffer: appends its own string slice while growing",
          "[memory][byte_buffer]") {
    zeta::ByteBuffer buffer(8);
    buffer.Append("abcdefgh");

    buffer.Append(buffer.ReadableView().Subspan(2, 4).AsStringView());
    REQUIRE(buffer.ReadableView().AsStringView() == "abcdefghcdef");
}

TEST_CASE("ByteBuffer: appends its own binary slice with spare capacity",
          "[memory][byte_buffer]") {
    zeta::ByteBuffer buffer(32);
    const std::array<std::byte, 4> binary{
        std::byte{0x00}, std::byte{0x7f}, std::byte{0x80}, std::byte{0xff}};
    buffer.Append(binary);
    REQUIRE(buffer.Consume(1));

    buffer.Append(buffer.ReadableBytes().subspan(1, 2));
    const std::array<std::byte, 5> expected{
        std::byte{0x7f}, std::byte{0x80}, std::byte{0xff},
        std::byte{0x80}, std::byte{0xff}};
    REQUIRE(std::equal(buffer.ReadableBytes().begin(),
                       buffer.ReadableBytes().end(), expected.begin(),
                       expected.end()));
}

TEST_CASE("ByteBuffer: enforces and releases shared memory budget",
          "[memory][byte_buffer][budget]") {
    zeta::ResourceBudget budget({8, 4, zeta::Duration::Infinite()});
    {
        zeta::ByteBuffer buffer(&budget);
        REQUIRE(buffer.TryAppend("abcd").ok());
        REQUIRE(budget.MemoryUsed() == 4);
        REQUIRE_FALSE(buffer.TryAppend("efghi").ok());
        REQUIRE(budget.MemoryUsed() == 4);
        REQUIRE_FALSE(buffer.TryReserve(9).ok());
        buffer.Clear();
        REQUIRE(budget.MemoryUsed() == 4);
    }
    REQUIRE(budget.MemoryUsed() == 0);
}

TEST_CASE("ByteBuffer: copies and moves budget ownership safely",
          "[memory][byte_buffer][budget]") {
    zeta::ResourceBudget budget({16, 4, zeta::Duration::Infinite()});
    zeta::ByteBuffer source(8, &budget);
    source.Append("payload");
    REQUIRE(budget.MemoryUsed() == 8);

    {
        zeta::ByteBuffer copy(source);
        const auto used = source.Capacity() + copy.Capacity();
        REQUIRE(budget.MemoryUsed() == used);
        zeta::ByteBuffer moved(std::move(copy));
        REQUIRE(budget.MemoryUsed() == used);
        REQUIRE(moved.ReadableView().AsStringView() == "payload");
    }
    REQUIRE(budget.MemoryUsed() == 8);
}

TEST_CASE("ByteBuffer: retains its readable address when tail capacity suffices",
          "[memory][byte_buffer]") {
    zeta::ByteBuffer buffer(32);
    buffer.Append("abcdef");
    REQUIRE(buffer.Consume(2));
    const auto* readable = buffer.ReadableBytes().data();
    buffer.Append("gh");
    REQUIRE(buffer.ReadableBytes().data() == readable);
    REQUIRE(buffer.ReadableView().AsStringView() == "cdefgh");
}

TEST_CASE("ByteBuffer: growth includes old and new allocations in its budget",
          "[memory][byte_buffer][budget]") {
    zeta::ResourceBudget budget({10});
    zeta::ByteBuffer buffer(4, &budget);
    buffer.Append("abcd");
    REQUIRE(buffer.TryReserve(8).code() == zeta::StatusCode::kResourceExhausted);
    REQUIRE(buffer.Capacity() == 4);
    REQUIRE(budget.MemoryUsed() == buffer.Capacity());
    REQUIRE(buffer.ReadableView().AsStringView() == "abcd");
    REQUIRE(buffer.TryReserve(std::numeric_limits<std::size_t>::max()).code() ==
            zeta::StatusCode::kResourceExhausted);
    REQUIRE(budget.MemoryUsed() == 4);
}

TEST_CASE("ByteBuffer: alias snapshots also require memory budget",
          "[memory][byte_buffer][budget]") {
    zeta::ResourceBudget budget({4});
    zeta::ByteBuffer buffer(4, &budget);
    buffer.Append("abcd");
    REQUIRE(buffer.Consume(2));
    REQUIRE(buffer.TryAppend(buffer.ReadableBytes()).code() ==
            zeta::StatusCode::kResourceExhausted);
    REQUIRE(buffer.ReadableView().AsStringView() == "cd");
    REQUIRE(budget.MemoryUsed() == 4);
    REQUIRE(buffer.TryAppend("xy").ok());
    REQUIRE(buffer.ReadableView().AsStringView() == "cdxy");
    REQUIRE(budget.MemoryUsed() == 4);
}

TEST_CASE("ByteBuffer: failed copy assignment leaves both budgets intact",
          "[memory][byte_buffer][budget]") {
    zeta::ResourceBudget source_budget({8});
    zeta::ResourceBudget target_budget({8});
    zeta::ByteBuffer source(8, &source_budget);
    source.Append("payload");
    zeta::ByteBuffer target(4, &target_budget);
    target.Append("data");
    REQUIRE_THROWS_AS(target = source, std::bad_alloc);
    REQUIRE(target.ReadableView().AsStringView() == "data");
    REQUIRE(target.budget() == &target_budget);
    REQUIRE(target_budget.MemoryUsed() == 4);
    REQUIRE(source_budget.MemoryUsed() == 8);

    target = std::move(source);
    REQUIRE(target_budget.MemoryUsed() == 0);
    REQUIRE(source_budget.MemoryUsed() == 8);
    REQUIRE(target.budget() == &source_budget);
    REQUIRE(target.ReadableView().AsStringView() == "payload");
    REQUIRE(source.Empty());
}
