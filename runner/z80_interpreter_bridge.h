/* Shared packed-state bridge; the caller owns memory, I/O and IRQ timing. */
#ifndef RECOMP_Z80_INTERPRETER_BRIDGE_H
#define RECOMP_Z80_INTERPRETER_BRIDGE_H
#include "sms_runtime.h"
#include "external/superzazu/z80.h"
static inline uint8_t recomp_z80_pack_flags(const z80 *z)
{
    return (uint8_t)((z->sf << 7) | (z->zf << 6) | (z->yf << 5) |
                     (z->hf << 4) | (z->xf << 3) | (z->pf << 2) |
                     (z->nf << 1) | z->cf);
}

static inline void recomp_z80_unpack_flags(z80 *z, uint8_t f)
{
    z->sf=(f>>7)&1; z->zf=(f>>6)&1; z->yf=(f>>5)&1; z->hf=(f>>4)&1;
    z->xf=(f>>3)&1; z->pf=(f>>2)&1; z->nf=(f>>1)&1; z->cf=f&1;
}

static inline void recomp_z80_to_interpreter(z80 *z,const Z80State *state)
{
    z->cyc=(unsigned long)state->cyc;
    z->pc=state->pc; z->sp=state->sp; z->ix=state->ix; z->iy=state->iy;
    z->mem_ptr=state->wz;
    z->a=state->a; z->b=state->b; z->c=state->c; z->d=state->d;
    z->e=state->e; z->h=state->h; z->l=state->l;
    z->a_=state->a_; z->f_=state->f_; z->b_=state->b_; z->c_=state->c_;
    z->d_=state->d_; z->e_=state->e_; z->h_=state->h_; z->l_=state->l_;
    z->i=state->i; z->r=state->r; recomp_z80_unpack_flags(z,state->f);
    z->iff1=state->iff1; z->iff2=state->iff2;
    z->interrupt_mode=state->im; z->halted=state->halted;
    z->iff_delay=state->ei_block;
}

static inline void recomp_z80_from_interpreter(Z80State *state,const z80 *z)
{
    state->cyc=z->cyc;
    state->pc=z->pc; state->sp=z->sp; state->ix=z->ix; state->iy=z->iy;
    state->wz=z->mem_ptr;
    state->a=z->a; state->f=recomp_z80_pack_flags(z); state->b=z->b; state->c=z->c;
    state->d=z->d; state->e=z->e; state->h=z->h; state->l=z->l;
    state->a_=z->a_; state->f_=z->f_; state->b_=z->b_; state->c_=z->c_;
    state->d_=z->d_; state->e_=z->e_; state->h_=z->h_; state->l_=z->l_;
    state->i=z->i; state->r=z->r; state->iff1=z->iff1; state->iff2=z->iff2;
    state->im=z->interrupt_mode; state->halted=z->halted;
    state->ei_block=z->iff_delay;
}

/* Exactly one instruction. IRQ/NMI acceptance remains with the scheduler.
 * unsigned long wraps at32 bits on Windows; only its unsigned delta is used. */
static inline void recomp_z80_publish_interpreter(Z80State *state,const z80 *legacy,
    uint64_t before,unsigned long legacy_before)
{
    recomp_z80_from_interpreter(state,legacy);
    state->cyc=before+(unsigned long)(legacy->cyc-legacy_before);
}
static inline void recomp_z80_interpret_one(z80 *legacy,Z80State *state)
{
    uint64_t before=state->cyc;
    recomp_z80_to_interpreter(legacy,state);
    unsigned long legacy_before=legacy->cyc;
    int ei_boundary=z80_step_no_interrupts(legacy);
    recomp_z80_publish_interpreter(state,legacy,before,legacy_before);
    state->ei_block=(uint8_t)ei_boundary;
}
#endif
