/*
 * z80_recomp.c - statically-recompiled Genesis Z80 coprocessor adapter.
 *
 * Generated code comes from SmsRecomp --flat-step and operates on the same
 * packed-flag Z80State / z80_ops semantics from z80-recomp-core.
 * This adapter supplies the Genesis bus, explicit interrupt acceptance, and a
 * counted interpreter fallback for a PC outside the generated driver image.
 */
#include "z80_recomp.h"
#include "z80_interpreter_bridge.h"

#include "game_spec.h"
#include "video/genesis_machine.h"
#include "external/superzazu/z80.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>

Z80State g_z80;
#ifdef GENESIS_CONFIGURED_Z80_STEP
extern void GENESIS_CONFIGURED_Z80_STEP(void);
#endif

static uint64_t s_fallback_steps;
static uint64_t s_native_steps;
static uint32_t s_fallback_unique_pcs;
static uint8_t s_fallback_seen[0x10000 / 8];

void z80_recomp_mirror_to_interpreter(z80 *z)
{recomp_z80_to_interpreter(z,&g_z80);}
void z80_recomp_restore_from_interpreter(const z80 *z)
{recomp_z80_from_interpreter(&g_z80,z);}

uint8_t sms_read8(uint16_t addr)
{
    return gbus_z80_read(&g_machine.bus, addr);
}

void sms_write8(uint16_t addr, uint8_t value)
{
    gbus_z80_write(&g_machine.bus, addr, value);
}

uint8_t sms_io_in(uint8_t port)
{
    return gbus_z80_read(&g_machine.bus,
                         (uint16_t)((g_z80.b << 8) | port));
}

void sms_io_out(uint8_t port, uint8_t value)
{
    gbus_z80_write(&g_machine.bus,
                   (uint16_t)((g_z80.b << 8) | port), value);
}

/* Flat generated code has no bank mapper; these satisfy the shared runtime
 * interface and remain useful if a generated diagnostic calls them. */
int sms_slot_bank(uint16_t addr) { (void)addr; return 0; }
void sms_sync(void) {}
void sms_halt(void) { g_z80.halted = true; }
void sms_diff_abort(void) {}
void sms_diff_enter(uint16_t addr) { (void)addr; }

uint64_t g_sync_deadline = UINT64_MAX;
uint16_t g_enter_ring[SMS_ENTER_RING_SIZE];
uint32_t g_enter_pos;
uint16_t g_dbg_pc;
uint64_t g_frame_ic;
int g_diff_freeze;
uint64_t g_diff_icount;
int g_diff_active;

void sms_dispatch_miss(uint16_t addr)
{
#if GENESIS_QA_STOP
    fprintf(stderr,"[native Z80] unsupported code at %04X: %02X %02X %02X %02X\n",addr,
        sms_read8(addr),sms_read8((uint16_t)(addr+1)),sms_read8((uint16_t)(addr+2)),sms_read8((uint16_t)(addr+3)));
    const char* dump=getenv("GENESIS_Z80_MISS_DUMP");
    if(dump&&*dump){FILE*f=fopen(dump,"wb");if(f){fwrite(g_machine.bus.z80_ram,1,sizeof g_machine.bus.z80_ram,f);fclose(f);}}
    exit(3);
#endif

    unsigned byte = addr >> 3;
    uint8_t bit = (uint8_t)(1u << (addr & 7));
    if (!(s_fallback_seen[byte] & bit)) {
        s_fallback_seen[byte] |= bit;
        s_fallback_unique_pcs++;
        /* Inspect RAM directly: a diagnostic must not read mapped devices.
         * Capture before executing because the instruction may write itself. */
        if (addr < 0x4000) {
            const uint8_t *ram = g_machine.bus.z80_ram;
            fprintf(stderr, "[Z80-AOT] first_fallback_pc=%04X ram_bytes=%02X %02X %02X %02X\n",
                    addr, ram[addr & 0x1FFF], ram[(addr + 1) & 0x1FFF],
                    ram[(addr + 2) & 0x1FFF], ram[(addr + 3) & 0x1FFF]);
        } else {
            fprintf(stderr, "[Z80-AOT] first_fallback_pc=%04X outside_ram\n", addr);
        }
    }

    z80 *fallback = &g_machine.z80;
    recomp_z80_interpret_one(fallback,&g_z80);
    s_fallback_steps++;
}

static void push16(uint16_t value)
{
    g_z80.sp = (uint16_t)(g_z80.sp - 2);
    sms_write16(g_z80.sp, value);
}

static void accept_interrupts(void)
{
    /* EI blocks the accept slot immediately following EI. Generated EI sets
     * iff1/iff2 and this one-boundary latch; clear it after declining once. */
    if (g_z80.ei_block) { g_z80.ei_block = 0; return; }
    if (!g_machine.z80.int_pending || !g_z80.iff1) return;

    g_machine.z80.int_pending = 0;
    g_z80.halted = false;
    g_z80.iff1 = g_z80.iff2 = false;
    g_z80.r = (uint8_t)((g_z80.r & 0x80) | ((g_z80.r + 1) & 0x7F));
    switch (g_z80.im) {
    case 0:
        /* Genesis drivers use IM1. IM0's data bus is normally $FF (RST 38),
         * so model that hardware value explicitly rather than decode at run. */
        g_z80.cyc += 13; push16(g_z80.pc); g_z80.pc = 0x0038; break;
    case 1:
        g_z80.cyc += 13; push16(g_z80.pc); g_z80.pc = 0x0038; break;
    case 2: {
        uint16_t vector=(uint16_t)((g_z80.i << 8) | 0xFFu);
        uint16_t target=sms_read16(vector);
        g_z80.cyc += 19; push16(g_z80.pc); g_z80.pc=target; break;
    }
    }
    g_z80.wz=g_z80.pc;
}

void z80_recomp_init(void)
{
    memset(&g_z80,0,sizeof(g_z80));
    g_z80.a=0xFF; g_z80.f=0xFF; g_z80.sp=0xFFFF;
    z80_recomp_reset();
    s_fallback_steps=0;
    s_native_steps=0;
    s_fallback_unique_pcs=0;
    memset(s_fallback_seen, 0, sizeof(s_fallback_seen));
}

void z80_recomp_reset(void)
{
    g_z80.pc=0; g_z80.iff1=g_z80.iff2=false; g_z80.halted=false;
    g_z80.im=0; g_z80.ei_block=0;
    g_machine.z80.int_pending=0; g_machine.z80.nmi_pending=0;
}

static uint32_t step_architecture(void)
{
    uint64_t before=g_z80.cyc;
    if (g_z80.halted) {
        g_z80.cyc += 4;
        g_z80.r=(uint8_t)((g_z80.r&0x80u)|((g_z80.r+1u)&0x7fu));
    }
    else {
        uint64_t fallbacks_before=s_fallback_steps;
        if (g_game_spec.z80_step) g_game_spec.z80_step();
#ifdef GENESIS_CONFIGURED_Z80_STEP
        else GENESIS_CONFIGURED_Z80_STEP();
#else
        else sms_dispatch_miss(g_z80.pc);
#endif
        if(s_fallback_steps==fallbacks_before)s_native_steps++;
    }
    accept_interrupts();
    return (uint32_t)(g_z80.cyc-before);
}

uint32_t z80_recomp_step_one(void)
{
    uint32_t cycles=step_architecture();
    z80_recomp_mirror_to_interpreter(&g_machine.z80);
    return cycles;
}

uint32_t z80_recomp_run_slice(uint32_t done,uint32_t target,
                              uint32_t *master_offset,uint32_t master_per_cycle)
{
    /* The cartridge scheduler has already settled reset/BUSREQ and runs no
     * other CPU until this slice ends. Keep EVERY instruction's live guards,
     * bus operations, start stamp and IRQ acceptance; only defer the legacy
     * representation that ordinary observers consume at the slice edge.
     * Fallback explicitly materializes before entering the interpreter. */
    while(done<target){
        *master_offset=done*master_per_cycle;
        done+=step_architecture();
#ifdef GEN_DEV_TRACE
        /* Bus trace callbacks observe the previous completed instruction's
         * legacy PC. Preserve that diagnostic contract in traced builds. */
        z80_recomp_mirror_to_interpreter(&g_machine.z80);
#endif
    }
    z80_recomp_mirror_to_interpreter(&g_machine.z80);
    return done;
}

void z80_recomp_assert_irq(void) { g_machine.z80.int_pending=1; }
uint16_t z80_recomp_pc(void) { return g_z80.pc; }
uint64_t z80_recomp_cycles(void) { return g_z80.cyc; }
int z80_recomp_irq_pending(void) { return g_machine.z80.int_pending ? 1:0; }
int z80_recomp_iff1(void) { return g_z80.iff1 ? 1:0; }
uint64_t z80_recomp_fallback_steps(void) { return s_fallback_steps; }
uint64_t z80_recomp_native_steps(void) { return s_native_steps; }
uint32_t z80_recomp_fallback_unique_pcs(void) { return s_fallback_unique_pcs; }
