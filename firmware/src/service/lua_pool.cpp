#include "service/lua_pool.h"

#include <cstring>

void LuaPool::reset() noexcept
{
    Block* b = first();
    b->size = static_cast<uint32_t>(kBytes);
    b->free = 1;
    peak_ = 0;
}

void* LuaPool::allocate(size_t nsize) noexcept
{
    const size_t need = round_up(nsize) + kHeader;
    auto* p = reinterpret_cast<uint8_t*>(arena_);
    const uint8_t* end = arena_ + kBytes;

    while (p < end) {
        auto* b = reinterpret_cast<Block*>(p);
        if (b->free && b->size >= need) {
            if (b->size - need >= kMinSplit) {
                auto* rest = reinterpret_cast<Block*>(p + need);
                rest->size = b->size - static_cast<uint32_t>(need);
                rest->free = 1;
                b->size = static_cast<uint32_t>(need);
            }
            b->free = 0;
            const size_t u = scan_used();
            if (u > peak_) peak_ = u;
            return b + 1;
        }
        p += b->size;
    }
    return nullptr;
}

void* LuaPool::resize(void* ptr, size_t osize, size_t nsize) noexcept
{
    auto* b = static_cast<Block*>(ptr) - 1;
    if (b < first() || reinterpret_cast<const uint8_t*>(b) >= arena_ + kBytes) return nullptr;

    const size_t need = round_up(nsize) + kHeader;
    if (need <= b->size) {
        if (b->size - need >= kMinSplit) {
            auto* rest = reinterpret_cast<Block*>(reinterpret_cast<uint8_t*>(b) + need);
            rest->size = b->size - static_cast<uint32_t>(need);
            rest->free = 1;
            b->size = static_cast<uint32_t>(need);
            merge_free();
        }
        return ptr;
    }

    auto* next = reinterpret_cast<Block*>(reinterpret_cast<uint8_t*>(b) + b->size);
    if (reinterpret_cast<const uint8_t*>(next) < arena_ + kBytes && next->free &&
        b->size + next->size >= need) {
        b->size += next->size;
        if (b->size - need >= kMinSplit) {
            auto* rest = reinterpret_cast<Block*>(reinterpret_cast<uint8_t*>(b) + need);
            rest->size = b->size - static_cast<uint32_t>(need);
            rest->free = 1;
            b->size = static_cast<uint32_t>(need);
        }
        const size_t u = scan_used();
        if (u > peak_) peak_ = u;
        return ptr;
    }

    void* fresh = allocate(nsize);
    if (!fresh) return nullptr;
    std::memcpy(fresh, ptr, osize < nsize ? osize : nsize);
    release(ptr);
    return fresh;
}

void LuaPool::release(void* ptr) noexcept
{
    if (!ptr) return;
    auto* b = static_cast<Block*>(ptr) - 1;
    if (b < first() || reinterpret_cast<const uint8_t*>(b) >= arena_ + kBytes) return;
    b->free = 1;
    merge_free();
}

void LuaPool::merge_free() noexcept
{
    auto* p = reinterpret_cast<uint8_t*>(arena_);
    const uint8_t* end = arena_ + kBytes;
    while (p < end) {
        auto* b = reinterpret_cast<Block*>(p);
        auto* next = reinterpret_cast<uint8_t*>(b) + b->size;
        if (b->free) {
            while (next < end) {
                auto* nb = reinterpret_cast<Block*>(next);
                if (!nb->free) break;
                b->size += nb->size;
                next += nb->size;
            }
        }
        p = next;
    }
}

size_t LuaPool::scan_used() const noexcept
{
    size_t used = 0;
    const auto* p = reinterpret_cast<const uint8_t*>(arena_);
    const uint8_t* end = arena_ + kBytes;
    while (p < end) {
        const auto* b = reinterpret_cast<const Block*>(p);
        if (!b->free) used += payload(b);
        if (b->size == 0) break;
        p += b->size;
    }
    return used;
}

void* LuaPool::alloc(void* ptr, size_t osize, size_t nsize) noexcept
{
    if (nsize == 0) {
        release(ptr);
        return nullptr;
    }
    if (!ptr) {
        void* p = allocate(nsize);
        return p;
    }
    return resize(ptr, osize, nsize);
}

size_t LuaPool::used() const noexcept
{
    return scan_used();
}
