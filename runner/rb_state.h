#ifndef GENESIS_RB_STATE_H
#define GENESIS_RB_STATE_H
/*
 * rb_state.h -- the rollback state of one Genesis machine, as ONE section
 * table that drives both the in-memory snapshot and the partitioned digest.
 *
 * A snapshot taken between ticks (the game fiber suspended, the scheduler on
 * the main fiber) and loaded back makes the next genesis_sim_step() behave
 * exactly as it did the first time. Sections, in blob order:
 *
 *   exec    the suspended game fiber (registers + live stack) and the
 *           generated tail-frame head that points into it   [host addresses]
 *   cpu     g_cpu (68K registers)
 *   sched   glue.c scheduler state: cycle budget, IRQ debt, V-int latches,
 *           yield flags, busy-wait streaks, frame counters (glue_rb_sched_*)
 *   ram     68K work RAM (64 KB)
 *   machine VDP (VRAM/CRAM/VSRAM/regs/FSM), bus (Z80 RAM, SRAM, I/O, pads,
 *           YM timer B), superzazu Z80, the YM timer clock g_snd_frame and
 *           the owed VDP DMA stall; host pointers zeroed
 *   fm      ymfm YM2612 chip + wrapper sample clock/LPF + undrained samples
 *   psg     SN76489 + sample clock + undrained samples
 *   evq     the cycle-stamped audio event queue, compact (queued events only)
 *   input   the sealed GenesisSimInput and the tick counter
 *   game    GameSpec.rb_state_save/load (adapter statics), if provided
 *
 * DIGEST DOMAIN. Every section's digest covers exactly the bytes
 * its snapshot writes, except exec, whose bytes are host addresses: exec is
 * digested address-free (yield site, running flag, resume PC, the guest-
 * visible tail-frame chain) and its raw stack is compared in-process by the
 * determinism probe (GENESIS_RB_PROBE) instead. Digesting only reads state:
 * it never goes through the emulated bus, so observing cannot perturb the
 * guest (the lesson of finding A, docs/NETPLAY.md).
 *
 * Partitions are finer than sections so a fork names what differs: the
 * machine section digests as vdp / bus / z80.
 * The build-fixed byte checksum is portable XXH64 (or the reference FNV-1a
 * build option). Exec remains address-free FNV-1a; the partition fold remains
 * FNV-1a. No state bytes are omitted. Existing exact executable identity
 * checks exclude peers compiled with a different algorithm.
 */
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum GenesisRbPart {
    GENESIS_RB_PART_EXEC = 0,
    GENESIS_RB_PART_CPU,
    GENESIS_RB_PART_SCHED,
    GENESIS_RB_PART_RAM,
    GENESIS_RB_PART_VDP,
    GENESIS_RB_PART_BUS,
    GENESIS_RB_PART_Z80,
    GENESIS_RB_PART_FM,
    GENESIS_RB_PART_PSG,
    GENESIS_RB_PART_EVQ,
    GENESIS_RB_PART_INPUT,
    GENESIS_RB_PART_GAME,
    GENESIS_RB_PART_COUNT
} GenesisRbPart;

typedef struct GenesisRbDigest {
    uint64_t master;                        /* fold of every partition */
    uint64_t part[GENESIS_RB_PART_COUNT];
} GenesisRbDigest;

const char *genesis_rb_part_name(int part);

/* Bytes a snapshot of the CURRENT state needs (the exec and evq sections
 * vary with the live stack depth and queue fill). */
size_t genesis_rb_bound(void);
/* Save into dst; returns bytes written, 0 if cap < bound or a section
 * failed. Must be called between ticks, from the scheduler fiber. */
size_t genesis_rb_save(void *dst, size_t cap);
/* Restore a blob produced by genesis_rb_save IN THIS PROCESS. Validates the
 * framing (magic, section count, lengths that add up) before changing
 * anything; 1 on success. Each section loader checks its own length and
 * contents, so a loader that rejects after the framing passed leaves the
 * machine partially restored and 0 is returned; that also marks the session
 * torn (genesis_rb_load_torn). */
int genesis_rb_load(const void *src, size_t len);
/* 0 while the machine is whole, else the torn episode's number (from 1). Set
 * when a section loader rejects inside genesis_rb_load, and again when a
 * capture taken while torn is loaded (genesis_rb_load_tagged); cleared only by
 * a genesis_rb_load that loaded every section. While it is set the runner
 * stores no battery save (runner_sram_flush and the autosave). */
unsigned genesis_rb_load_torn(void);
/* A whole state was restored without genesis_rb_load (a state file in the
 * GROWNS4 or host_state.h format): clears the torn mark. The runner refuses
 * state saves while torn, so a slot saved in this session holds a whole
 * machine. */
void genesis_rb_load_whole(void);
#define GENESIS_RB_HAS_LOAD_TORN 1
/* genesis_rb_load for a blob captured in this process. A snapshot holder
 * records genesis_rb_load_torn() when it captures and passes it as torn: a
 * capture taken while torn holds the part-restored machine, so after a
 * successful load the session is marked torn again (with that episode). The
 * mark lives with the holder; the blob format is unchanged. */
int genesis_rb_load_tagged(const void *src, size_t len, unsigned torn);

/* Partitioned digest of the live state (reads only). */
void genesis_rb_digest(GenesisRbDigest *out);
const char *genesis_rb_digest_implementation(void);
/* Replay H partitions, byte-identical to hashing a full snapshot's replay
 * parts. Reads RAM directly and serializes other sections into one reused
 * scratch, without capturing EXEC or constructing a rollback blob. The
 * limit bounds the same complete snapshot size as the recording API. */
int genesis_rb_replay_hashes(uint32_t hashes[4], size_t limit);
/* 32-bit folds for the wire (recomp-net RNetRbDigestParts). */
uint32_t genesis_rb_fold32(uint64_t h);

/* RbeSnapCaptureFn: only unpublished owned capacity may be passed here. */
int genesis_rb_capture(void *ctx, uint32_t tick, uint8_t **data,
                       size_t *capacity, size_t *size);

/* Mutation self-test over the section table: for every section, a flipped
 * byte must change that section's partition(s) and no other, and loading
 * the original snapshot must restore the original digest exactly. Prints one
 * line per section; returns the number of failures. Offline only. */
int genesis_rb_selftest(void);

/* glue.c halves (not for general use). */
size_t   glue_rb_sched_save(void *dst, size_t cap);
int      glue_rb_sched_load(const void *src, size_t len);
size_t   glue_rb_exec_save(void *dst, size_t cap);
int      glue_rb_exec_load(const void *src, size_t len);
uint64_t glue_rb_exec_digest(uint64_t h);
int      glue_rb_fiber_stack_range(uintptr_t *lo, uintptr_t *top);

#ifdef __cplusplus
}
#endif

#endif /* GENESIS_RB_STATE_H */
