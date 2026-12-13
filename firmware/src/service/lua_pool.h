#ifndef SERVICE_LUA_POOL_H
#define SERVICE_LUA_POOL_H

/**
 * @file lua_pool.h
 * @brief Fixed-size arena that replaces malloc for the Lua state.
 *
 * Blocks carry an 8-byte header and are first-fit with splitting, merging and
 * in-place shrinking. The arena lives in .bss, so the Lua VM never touches the
 * newlib heap.
 */

#include <cstddef>
#include <cstdint>

#include "service/lua_config.h"

class LuaPool {
public:
    static constexpr size_t kBytes = LUA_POOL_BYTES;

    LuaPool() noexcept { reset(); }

    /** @brief Drop every allocation and rebuild one free block. */
    void reset() noexcept;

    /** @brief lua_Alloc-compatible entry point. */
    void* alloc(void* ptr, size_t osize, size_t nsize) noexcept;

    size_t used() const noexcept;
    size_t peak() const noexcept { return peak_; }
    static constexpr size_t capacity() noexcept { return kBytes; }

private:
    struct Block {
        uint32_t size;   ///< Whole block in bytes, header included.
        uint32_t free;   ///< 1 when the block is on the free list.
    };

    static constexpr size_t kAlign     = 8u;
    static constexpr size_t kHeader    = sizeof(Block);
    static constexpr size_t kMinSplit  = kHeader + 8u;

    Block* first() noexcept { return reinterpret_cast<Block*>(arena_); }
    const Block* first() const noexcept { return reinterpret_cast<const Block*>(arena_); }

    static size_t round_up(size_t n) noexcept { return (n + kAlign - 1u) & ~(kAlign - 1u); }
    static size_t payload(const Block* b) noexcept { return b->size - kHeader; }

    void* allocate(size_t nsize) noexcept;
    void* resize(void* ptr, size_t osize, size_t nsize) noexcept;
    void  release(void* ptr) noexcept;
    void  merge_free() noexcept;
    size_t scan_used() const noexcept;

    alignas(kAlign) uint8_t arena_[kBytes];
    size_t peak_ = 0;
};

#endif // SERVICE_LUA_POOL_H
