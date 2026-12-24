/*
 * guest_return.c: what a return address on the guest stack means.
 *
 * Generated cartridge code calls these when a routine leaves more or fewer
 * longwords on the 68000 stack than it found. They only read guest memory
 * (glue_peek16/32) and dispatch; interrupts and fibers stay in glue.c, so the
 * tool tests compile this file as it is.
 */
#include "guest_return.h"
#include "genesis_runtime.h"
#include <stddef.h>

/* 1 when `pc` directly follows a JSR/BSR (a return address), or a TRAP (the
 * return PC of a TRAP's exception frame). */
int genesis_follows_call(uint32_t pc)
{
    pc &= 0xFFFFFFu;
    if (pc < 2 || (pc & 1u)) return 0;
    uint16_t w2 = glue_peek16(pc - 2u);
    if ((w2 & 0xFF00u) == 0x6100u && (w2 & 0xFFu) != 0 && (w2 & 0xFFu) != 0xFFu) return 1; /* BSR.S       */
    if ((w2 & 0xFFF8u) == 0x4E90u) return 1;                                            /* JSR (An)    */
    if ((w2 & 0xFFF0u) == 0x4E40u) return 1;                                            /* TRAP #n     */
    if (pc >= 4) {
        uint16_t w4 = glue_peek16(pc - 4u);
        if (w4 == 0x6100u || w4 == 0x4EB8u || w4 == 0x4EBAu || w4 == 0x4EBBu) return 1; /* BSR.W / JSR (xxx).W / d16(PC) / d8(PC,Xn) */
        if ((w4 & 0xFFF8u) == 0x4EA8u || (w4 & 0xFFF8u) == 0x4EB0u) return 1;         /* JSR d16(An) / d8(An,Xn) */
    }
    if (pc >= 6 && glue_peek16(pc - 6u) == 0x4EB9u) return 1;                           /* JSR (xxx).L */
    return 0;
}

/* Local change: 1 when `pc` directly follows a TRAP #n. */
int genesis_follows_trap(uint32_t pc)
{
    pc &= 0xFFFFFFu;
    return pc >= 2 && !(pc & 1u) && (glue_peek16(pc - 2u) & 0xFFF0u) == 0x4E40u;
}

/* Return addresses in the stack range [lo, hi): ROM addresses that directly
 * follow a JSR/BSR. Everything else there (saved registers, locals,
 * arguments) is data. */
static int count_return_slots(uint32_t lo, uint32_t hi)
{
    uint32_t rl = genesis_loaded_rom_limit();
    int n = 0;
    /* Local change: hi - a, not a + 4 <= hi. A7 holds 32 bits; with the stack
     * at the top of work RAM ($FFFFFFFC, Thunder Force IV's first boss)
     * a + 4 wrapped to 0 and the scan ran through the whole address space,
     * hanging the game. */
    for (uint32_t a = lo; a <= hi && hi - a >= 4u; ) {
        uint32_t w = glue_peek32(a) & 0xFFFFFFu;
        if (w < rl && genesis_follows_call(w)) { ++n; a += 4u; }
        else a += 2u;
    }
    return n;
}

/* An RTS whose routine popped `bytes` beyond its own frame skips the native
 * callers whose return slots were in that range. bytes / 4 treats popped
 * saved registers as return slots (Landstalker's $023080 exit pops one return
 * address plus 60 bytes of its caller's registers). Keep bytes / 4 when no
 * return address is found. */
int genesis_skipped_return_slots(int bytes)
{
    if (bytes < 4 || bytes > 0x400) return bytes >= 4 ? bytes / 4 : 0;
    uint32_t hi = g_cpu.A[7];
    int n = count_return_slots(hi - (uint32_t)bytes, hi);
    return n ? n : bytes / 4;
}

/* 1 when `addr` can be a return target: even, and in the loaded ROM past the
 * vector table or in work RAM. Generated JSR epilogues follow a rewritten
 * return slot only to such an address. */
int genesis_code_addr(uint32_t addr)
{
    addr &= 0xFFFFFFu;
    if (addr & 1u) return 0;
    return (addr >= 0x200u && addr < genesis_loaded_rom_limit()) || addr >= 0xFF0000u;
}

/* An RTS pops whatever is on top of the stack. A routine can push a code
 * address and leave through RTS, which then jumps there (Golden Axe's menus:
 * PEA $3CD8 then RTS). Generated RTS calls this when its stack accounting
 * says the routine pushed at least a longword more than it popped. It pops
 * and tail-jumps only to an even ROM code address that does not follow a
 * JSR/BSR; a real return address keeps the plain return.
 *
 * Local change: an address that follows a TRAP is taken too. A TRAP's own
 * return goes through its frame (m68k_trap_exception), so such an address
 * popped by RTS is a saved continuation: Aero Blasters' task scheduler
 * ($07ED9A) resumes a task by pushing the PC its TRAP #1 yield saved and
 * returning to it. Returning plainly instead handed the task to the
 * interpreter from inside the TRAP's native call. */
int genesis_rts_to_pushed_code(void)
{
    uint32_t rl = genesis_loaded_rom_limit();
    uint32_t t = glue_peek32(g_cpu.A[7]) & 0xFFFFFFu;
    if (t < 0x200u || t >= rl || (t & 1u) ||
        (genesis_follows_call(t) && !genesis_follows_trap(t)))
        return 0;
    g_cpu.A[7] += 4;
    recomp_tail_call(t);
    return 1;
}

/* A callee can return with code addresses it pushed still on the stack (PEA
 * continuations on paths that meet at a shared RTS; Golden Axe's player
 * routine at $7028). On a 68000 every RTS pops the next one. The call
 * epilogue calls this when the callee returned with A7 below its return slot:
 * if every extra longword is an even ROM code address that does not follow a
 * JSR/BSR, they run in order, and the return slot is then handled as usual. */
/* Local change: a pushed continuation may also be the return address of a
 * call the routine fakes: Sword of Vermilion's sound driver pushes $092A74
 * (the address after BSR $092A84 at $092A70) and branches into that
 * subroutine's body at $092A90, whose RTS then continues at $092A74. Such an
 * address is taken when it is a known code address (it is a return site). */
static int pushed_continuation_ok(uint32_t t, uint32_t rl)
{
    if (t < 0x200u || t >= rl || (t & 1u)) return 0;
    return !genesis_follows_call(t) || genesis_code_addr(t);
}

void genesis_run_pushed_continuations(uint32_t slot)
{
    if (g_rte_pending) return;
    uint32_t rl = genesis_loaded_rom_limit();
    uint32_t s = slot & 0xFFFFFFu, a7 = g_cpu.A[7] & 0xFFFFFFu;
    if (a7 >= s || s - a7 > 0x40u || ((s - a7) & 3u)) return;
    for (uint32_t p = a7; p < s; p += 4) {
        uint32_t t = glue_peek32(p) & 0xFFFFFFu;
        if (!pushed_continuation_ok(t, rl))
            return;
    }
    while ((g_cpu.A[7] & 0xFFFFFFu) < s && !g_rte_pending) {
        uint32_t t = glue_peek32(g_cpu.A[7]) & 0xFFFFFFu;
        if (!pushed_continuation_ok(t, rl))
            return;
        g_cpu.A[7] += 4;
        recomp_call_addr(t);
    }
}

/* Local change: the flag the last real RTE raised (generated, or the
 * interpreter's through genesis_rte_raised). g_rte_pending also carries
 * skipped-return counts (genesis_skipped_return_slots), which an exception
 * handler's RTS can set through the same pointer; m68k_trap_exception tells
 * the two apart with this. */
static int *s_rte_raised_for = NULL;
void genesis_rte_raised(void) { s_rte_raised_for = g_rte_pending_ptr; }
/* Swap the mark. Interrupt delivery saves it, because the handler's own RTE
 * would replace the mark of a TRAP handler it interrupted. */
int *genesis_rte_mark(int *mark)
{
    int *old = s_rte_raised_for;
    s_rte_raised_for = mark;
    return old;
}
/* A generated RTR that does not return to its own call site: it popped a PC, so
 * it unwinds like an RTE. A TRAP handler can end with one. */
void genesis_rtr_signal(void) { genesis_rte_raised(); g_rte_pending = 1; }

/* Local change: TRAP #n (vector $20-$2F) as a real 68000 exception: push the
 * return PC and SR on the supervisor stack, set S (clear T), and run the
 * vector's handler as a nested call that ends at its RTE. The generated RTE
 * pops SR and PC and raises g_rte_pending, which is redirected to a local
 * flag here so only this handler's call chain unwinds. Generated code
 * continues inline when the handler resumed at return_pc; a handler that
 * returned elsewhere (past an inline parameter, as Landstalker's TRAP #0
 * does) becomes a tail call (return value 1 tells the caller to return). */
int m68k_trap_exception(uint8_t vec, uint32_t return_pc)
{
    const uint16_t sr = g_cpu.SR;
    if (!(sr & 0x2000u)) {   /* Local change: user mode, the frame goes on the SSP */
        uint32_t t = g_cpu.A[7]; g_cpu.A[7] = g_cpu.USP; g_cpu.USP = t;
    }
    const uint32_t handler = m68k_read32((uint32_t)vec * 4u) & 0xFFFFFFu;
    g_cpu.A[7] -= 4; m68k_write32(g_cpu.A[7], return_pc & 0xFFFFFFu);
    g_cpu.A[7] -= 2; m68k_write16(g_cpu.A[7], sr);
    g_cpu.SR = (uint16_t)((sr | 0x2000u) & ~0x8000u);
    int trap_rte = 0;
    int *saved_rte_ptr = g_rte_pending_ptr;
    g_rte_pending_ptr = &trap_rte;
    const uint32_t frame_sp = g_cpu.A[7];
    int saved_split = g_split_sp_popped; g_split_sp_popped = 0;
    int *const saved_raised = s_rte_raised_for; s_rte_raised_for = NULL;   /* Local change */
    recomp_call_addr(handler);
    /* Local change: the handler left through RTS past its own frame when
     * trap_rte is a skipped-return count, not an RTE (see s_rte_raised_for).
     * Aero Blasters' TRAP #1 handler pops SR, PC and an argument, then returns
     * through the scheduler's RTS; taking that for an RTE resumed at a stale PC
     * ($000000) and restarted the game. */
    if (trap_rte && s_rte_raised_for != &trap_rte) trap_rte = 0;
    /* A helper the handler called can drop its own return address and run the
     * RTE (ADDQ.L #4,A7; RTE). The helper's call site then consumed the flag;
     * the popped frame shows that the exception did return. */
    const uint32_t ssp = (g_cpu.SR & 0x2000u) ? g_cpu.A[7] : g_cpu.USP;
    if (s_rte_raised_for == &trap_rte && ((ssp ^ (frame_sp + 6u)) & 0xFFFFFFu) == 0)
        trap_rte = 1;
    s_rte_raised_for = saved_raised;
    g_split_sp_popped = saved_split;
    g_rte_pending_ptr = saved_rte_ptr;
    /* A handler may return with RTS instead of RTE, using TRAP as a plain
     * subroutine call or a yield. Aero Blasters' TRAP #2 ($07EE0C) drops only
     * the saved SR (ADDQ.L #2,A7), leaving the RTS slot for the caller to
     * pop. Aero Blasters' TRAP #1 ($07EDDE) - a cooperative task scheduler -
     * also consumes the return PC (stashing it in the task frame it reads at
     * $FFF408) plus the caller's argument long, so A7 is frame_sp+10 at its
     * RTS; it may also tail-RS to a resumed task's continuation. Emulate the
     * 68000 faithfully for any stack shape: RTS pops [A7] into PC and A7
     * advances past the slot. The interpreter floor does exactly this (its
     * MN_RTS pops [A7] with no shape check), so the native and interpreted
     * paths now agree. */
    /* Local change: an RTS to another real return address (one after a
     * JSR/BSR) returns to a native caller further out, whose return slot this
     * is: Aero Blasters' TRAP #1 handler finishes the scheduler's loop and
     * leaves through the scheduler's own RTS, to the V-int's JSR $07ED9A at
     * $000462. Leave the slot on the stack and unwind the generated frames to
     * that call, which then pops it and continues there natively. Running it
     * from here in the interpreter as well ran the V-int's MOVEM/RTE tail
     * twice: the native return then popped a stale frame, called $000000 and
     * restarted the game. */
    if (!trap_rte) {
        const uint32_t ret = m68k_read32(g_cpu.A[7]) & 0xFFFFFFu;
        if (!genesis_code_addr(ret))   /* no code to return to: leave it to the caller */
            return 1;
        if (ret != (return_pc & 0xFFFFFFu) &&
            genesis_follows_call(ret) && !genesis_follows_trap(ret))
            return 1;
        g_cpu.A[7] += 4u;
        if (ret == (return_pc & 0xFFFFFFu))
            return 0;
        return genesis_trap_continue_at(ret);
    }
    if ((g_cpu.PC & 0xFFFFFFu) == (return_pc & 0xFFFFFFu))
        return 0;
    return genesis_trap_continue_at(g_cpu.PC);
}
