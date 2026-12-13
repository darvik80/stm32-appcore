#ifndef KERNEL_CRC32_H
#define KERNEL_CRC32_H

/**
 * @file crc32.h
 * @brief CRC-32 (IEEE 802.3, reflected, as zlib.crc32) for the console transfer.
 *
 * Header-only and free of the RTOS, so host tests cover the checks the board runs.
 */

#include <cstddef>
#include <cstdint>

namespace kernel {

/** @brief Continue a CRC-32 over @p n bytes; start with 0xFFFFFFFF and finish with ~state. */
inline uint32_t crc32_update(uint32_t state, const uint8_t* p, size_t n) noexcept
{
    for (size_t i = 0; i < n; ++i) {
        state ^= p[i];
        for (int k = 0; k < 8; ++k)
            state = (state >> 1) ^ (0xEDB88320u & (0u - (state & 1u)));
    }
    return state;
}

/** @brief CRC-32 of a whole buffer, equal to zlib.crc32() of the same bytes. */
inline uint32_t crc32(const uint8_t* p, size_t n) noexcept
{
    return ~crc32_update(0xFFFFFFFFu, p, n);
}

} // namespace kernel

#endif
