#include "doctest.h"

#include <cstring>

#include "service/lua_pool.h"

TEST_SUITE("lua_pool") {

TEST_CASE("allocations are aligned, tracked and reusable")
{
    static LuaPool pool;
    pool.reset();
    CHECK(pool.used() == 0);

    auto* a = static_cast<uint8_t*>(pool.alloc(nullptr, 0, 100));
    REQUIRE(a != nullptr);
    CHECK((reinterpret_cast<uintptr_t>(a) % 8u) == 0);
    std::memset(a, 0xA5, 100);
    CHECK(pool.used() >= 100);
    CHECK(pool.peak() >= pool.used());

    auto* b = static_cast<uint8_t*>(pool.alloc(nullptr, 0, 512));
    REQUIRE(b != nullptr);
    CHECK((reinterpret_cast<uintptr_t>(b) % 8u) == 0);

    pool.alloc(b, 512, 0);
    auto* c = static_cast<uint8_t*>(pool.alloc(nullptr, 0, 512));
    CHECK(c == b);   // freed block is reused

    pool.alloc(a, 100, 0);
    pool.alloc(c, 512, 0);
    CHECK(pool.used() == 0);
}

TEST_CASE("realloc preserves contents and can grow through a freed neighbour")
{
    static LuaPool pool;
    pool.reset();

    auto* a = static_cast<uint8_t*>(pool.alloc(nullptr, 0, 256));
    auto* b = static_cast<uint8_t*>(pool.alloc(nullptr, 0, 2048));
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);
    for (size_t i = 0; i < 256; ++i) a[i] = static_cast<uint8_t>(i);

    pool.alloc(b, 2048, 0);
    auto* grown = static_cast<uint8_t*>(pool.alloc(a, 256, 1024));
    REQUIRE(grown != nullptr);
    CHECK(grown == a);   // adjacent free block was merged in place
    for (size_t i = 0; i < 256; ++i) CHECK(grown[i] == static_cast<uint8_t>(i));

    auto* shrunk = static_cast<uint8_t*>(pool.alloc(grown, 1024, 32));
    REQUIRE(shrunk != nullptr);
    CHECK(shrunk == grown);
    for (size_t i = 0; i < 32; ++i) CHECK(shrunk[i] == static_cast<uint8_t>(i));

    pool.alloc(shrunk, 32, 0);
    CHECK(pool.used() == 0);
}

TEST_CASE("a request larger than the arena fails cleanly and reset recovers")
{
    static LuaPool pool;
    pool.reset();

    CHECK(pool.alloc(nullptr, 0, LuaPool::kBytes) == nullptr);
    CHECK(pool.alloc(nullptr, 0, LuaPool::kBytes * 4) == nullptr);

    auto* small = pool.alloc(nullptr, 0, 64);
    REQUIRE(small != nullptr);
    pool.reset();
    CHECK(pool.used() == 0);
    CHECK(pool.alloc(nullptr, 0, 4096) != nullptr);
}

} // TEST_SUITE
