#pragma once
#include <recomp_compression.h>
#include <string.h>

/* Publish only a complete, nonempty result to the caller's fixed buffer. */
static inline size_t genesis_decode_extent(enum rcc_format format, const uint8_t *src, size_t size,
                                    uint8_t *out, size_t capacity, size_t *consumed) {
    rcc_buffer decoded;
    if (rcc_decode_v1(format, src, size, capacity, SIZE_MAX, 0, &decoded) != RCC_OK)
        return 0;
    size_t length = decoded.size;
    memcpy(out, decoded.data, length);
    if (consumed) *consumed = decoded.consumed;
    rcc_release_v1(&decoded);
    return length;
}

static inline size_t genesis_decode(enum rcc_format format, const uint8_t *src, size_t size,
                                    uint8_t *out, size_t capacity) {
    return genesis_decode_extent(format, src, size, out, capacity, NULL);
}

/* Tile indices are big-endian on the wire. Base is a title-owned VRAM offset. */
static inline int genesis_decode_enigma(const uint8_t *src, size_t size, uint16_t *out,
                                        size_t words, unsigned base) {
    if (words > SIZE_MAX / 2) return 0;
    rcc_buffer decoded;
    if (rcc_decode_v1(RCC_ENIGMA, src, size, words * 2, words * 2, 0, &decoded) != RCC_OK)
        return 0;
    for (size_t i = 0; i < words; ++i)
        out[i] = (uint16_t)(base + ((unsigned)decoded.data[2*i] << 8) + decoded.data[2*i+1]);
    rcc_release_v1(&decoded);
    return 1;
}
