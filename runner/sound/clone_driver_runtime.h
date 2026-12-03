#ifndef GENESIS_CLONE_DRIVER_RUNTIME_H
#define GENESIS_CLONE_DRIVER_RUNTIME_H
#include <stddef.h>
#include <stdint.h>

enum { GENESIS_CLONE_BIND_COPY, GENESIS_CLONE_BIND_ZERO, GENESIS_CLONE_BIND_WORDS };
typedef struct GenesisCloneRuntimeBinding {
    uint32_t kind, destination, source, bytes, multiplier, divisor;
    int32_t add;
    uint32_t clamp;
    uint32_t little_endian, first_index, cycle_words;
    int32_t index_bias;
    uint32_t index_mask, cycle_or_shift;
} GenesisCloneRuntimeBinding;

/* All table locations and transformations are title data. Source bytes are
 * the player's loaded cartridge (or its decoded sound image), never a file
 * patched on disk. Validate every span before writing any program data. */
#ifdef __cplusplus
extern "C" {
#endif
int genesis_clone_bind_runtime(uint8_t *program,size_t program_bytes,
    const uint8_t *source,size_t source_bytes,
    const GenesisCloneRuntimeBinding *bindings,size_t count);
#ifdef __cplusplus
}
#endif
#endif
