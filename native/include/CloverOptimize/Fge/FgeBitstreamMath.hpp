#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace CloverOptimize::Fge {

struct BitReaderHeader {
    const std::uint8_t* data;
    std::size_t         size;
    std::uint64_t       bitBuf;
    std::uint32_t       bitCount;
    std::uint32_t       reserved;
    std::size_t         offset;
};

static_assert(offsetof(BitReaderHeader, data) == 0x00);
static_assert(offsetof(BitReaderHeader, size) == 0x08);
static_assert(offsetof(BitReaderHeader, bitBuf) == 0x10);
static_assert(offsetof(BitReaderHeader, bitCount) == 0x18);
static_assert(offsetof(BitReaderHeader, offset) == 0x20);

namespace Detail {

    [[nodiscard]] inline auto fastRefill(BitReaderHeader* const reader) noexcept -> bool {
        const std::size_t off = reader->offset;
        const std::size_t sz  = reader->size;
        if (off >= sz) [[unlikely]] {
            return false;
        }
        const std::uint8_t* const ptr = reader->data + off;
        const std::size_t         rem = sz - off;
        if (rem >= 8u) [[likely]] {
            std::uint64_t word = 0;
            std::memcpy(&word, ptr, 8u);
            reader->bitBuf   = word;
            reader->offset   = off + 8u;
            reader->bitCount = 64u;
        } else {

            std::uint64_t word = 0;
            if (rem >= 4u) {
                std::uint32_t lo = 0;
                std::memcpy(&lo, ptr, 4u);
                word = lo;
                if (rem >= 6u) {
                    std::uint16_t mid = 0;
                    std::memcpy(&mid, ptr + 4u, 2u);
                    word |= static_cast<std::uint64_t>(mid) << 32u;
                    if (rem == 7u) {
                        word |= static_cast<std::uint64_t>(ptr[6]) << 48u;
                    }
                } else if (rem == 5u) {
                    word |= static_cast<std::uint64_t>(ptr[4]) << 32u;
                }
            } else {
                if (rem >= 2u) {
                    std::uint16_t lo = 0;
                    std::memcpy(&lo, ptr, 2u);
                    word = lo;
                    if (rem == 3u) {
                        word |= static_cast<std::uint64_t>(ptr[2]) << 16u;
                    }
                } else {
                    word = ptr[0];
                }
            }
            reader->bitBuf   = word;
            reader->offset   = sz;
            reader->bitCount = static_cast<std::uint32_t>(rem * 8u);
        }
        return true;
    }

    template <class RefillFn, class AbortFn>
    [[nodiscard]] inline auto fastReadBits(BitReaderHeader* const reader,
                                           const std::uint32_t    nbits,
                                           RefillFn&&             refill,
                                           AbortFn&&              onUnderflow) noexcept -> std::uint64_t {
        const std::uint32_t avail = reader->bitCount;
        if (avail >= nbits) [[likely]] {
            const std::uint64_t buf  = reader->bitBuf;
            const std::uint64_t mask = (std::uint64_t{1} << nbits) - 1u;
            reader->bitBuf           = buf >> nbits;
            reader->bitCount         = avail - nbits;
            return buf & mask;
        }

        const std::uint64_t low  = (avail == 0u) ? 0u : reader->bitBuf;
        const std::uint32_t need = nbits - avail;
        refill(reader);

        const std::uint32_t newAvail = reader->bitCount;
        if (newAvail < need) [[unlikely]] {
            onUnderflow();
            return 0u;
        }

        const std::uint64_t newBuf = reader->bitBuf;
        const std::uint64_t mask   = (std::uint64_t{1} << need) - 1u;
        const std::uint64_t high   = newBuf & mask;
        reader->bitBuf             = newBuf >> need;
        reader->bitCount           = newAvail - need;
        return (high << avail) | low;
    }

    template <class RefillFn, class AbortFn>
    [[nodiscard]] inline auto fastReadVbr(BitReaderHeader* const reader,
                                          const std::uint32_t    width,
                                          RefillFn&&             refill,
                                          AbortFn&&              onUnderflow) noexcept -> std::uint32_t {
        const std::uint32_t k         = width - 1u;
        const std::uint32_t contBit   = std::uint32_t{1} << k;
        const std::uint32_t avail     = reader->bitCount;
        std::uint32_t       first     = 0u;

        if (avail >= width) [[likely]] {
            const std::uint64_t buf       = reader->bitBuf;
            const std::uint64_t chunkMask = (std::uint64_t{1} << width) - 1u;
            first                         = static_cast<std::uint32_t>(buf & chunkMask);
            reader->bitBuf                = buf >> width;
            reader->bitCount              = avail - width;
            if ((first & contBit) == 0u) [[likely]] {
                return first;
            }
        } else {
            first = static_cast<std::uint32_t>(fastReadBits(reader, width, refill, onUnderflow));
            if ((first & contBit) == 0u) [[likely]] {
                return first;
            }
        }

        const std::uint32_t mask  = contBit - 1u;
        std::uint32_t       acc   = first & mask;
        std::uint32_t       shift = k;
        for (;;) {
            const std::uint64_t chunk = fastReadBits(reader, width, refill, onUnderflow);
            acc |= (static_cast<std::uint32_t>(chunk) & mask) << (shift & 31u);
            shift += k;
            if ((chunk & contBit) == 0u) {
                return acc;
            }
        }
    }

}

}
