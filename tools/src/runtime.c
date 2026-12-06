/* runtime.c - implementation of the helpers used by recompiled 65816 code. */
#include "snes_cpu.h"
#include "hw.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

Bus g_bus;
uint32_t g_enter_at;
void (*g_trap_cb)(uint32_t addr24, const char *what);

/* ------------------------------------------------------------------ bus */
static uint8_t rom_read(uint32_t off) {
    if (!g_bus.rom || g_bus.rom_size == 0) return 0xFF;
    return g_bus.rom[off % g_bus.rom_size];
}

uint8_t rd8(uint32_t a) {
    a &= 0xFFFFFF;
    if (g_hw_active) return hw_bus_read(a);
    uint8_t b = (uint8_t)(a >> 16);
    uint16_t o = (uint16_t)(a & 0xFFFF);
    if (b == 0x7E || b == 0x7F) return g_bus.wram[((uint32_t)(b & 1) << 16) | o];
    if ((b & 0x7F) < 0x40) {
        if (o < 0x2000) return g_bus.wram[o];
        if (o < 0x6000) return g_bus.hw_read ? g_bus.hw_read(o) : g_bus.hw[o];
        if (o < 0x8000) { g_bus.unmapped_reads++; return 0; }
        return rom_read(((uint32_t)(b & 0x3F) << 15) | (o & 0x7FFF));
    }
    if ((b >= 0x40 && b < 0x70) || (b >= 0xC0 && b < 0xF0))
        return rom_read(((uint32_t)(b & 0x3F) << 15) | (o & 0x7FFF));
    g_bus.unmapped_reads++;
    return 0;
}

void wr8(uint32_t a, uint8_t v) {
    a &= 0xFFFFFF;
    if (g_hw_active) { hw_bus_write(a, v); return; }
    uint8_t b = (uint8_t)(a >> 16);
    uint16_t o = (uint16_t)(a & 0xFFFF);
    if (b == 0x7E || b == 0x7F) { g_bus.wram[((uint32_t)(b & 1) << 16) | o] = v; return; }
    if ((b & 0x7F) < 0x40) {
        if (o < 0x2000) { g_bus.wram[o] = v; return; }
        if (o < 0x6000) {
            g_bus.hw[o] = v;
            if (g_bus.hw_write) g_bus.hw_write(o, v);
            return;
        }
    }
    g_bus.unmapped_writes++;   /* writes to ROM / unmapped areas are ignored */
}

uint16_t rd16(uint32_t a) { return (uint16_t)(rd8(a) | (rd8(a + 1) << 8)); }
uint32_t rd24(uint32_t a) { return rd8(a) | (rd8(a + 1) << 8) | ((uint32_t)rd8(a + 2) << 16); }

uint32_t rd(Cpu *c, uint32_t a, int w) {
    (void)c;
    return (w == 1) ? rd8(a) : (uint32_t)(rd8(a) | (rd8(a + 1) << 8));
}

void wr(Cpu *c, uint32_t a, uint32_t v, int w) {
    (void)c;
    wr8(a, (uint8_t)v);
    if (w == 2) wr8(a + 1, (uint8_t)(v >> 8));
}

/* ------------------------------------------------- effective addresses */
uint32_t ea_dp(Cpu *c, uint8_t off)  { return (uint16_t)(c->D + off); }
uint32_t ea_dpx(Cpu *c, uint8_t off) { return (uint16_t)(c->D + off + c->X); }
uint32_t ea_dpy(Cpu *c, uint8_t off) { return (uint16_t)(c->D + off + c->Y); }
uint32_t ea_ind(Cpu *c, uint8_t off)  { return ((uint32_t)c->DB << 16) | rd16(ea_dp(c, off)); }
uint32_t ea_indx(Cpu *c, uint8_t off) { return ((uint32_t)c->DB << 16) | rd16(ea_dpx(c, off)); }
uint32_t ea_indy(Cpu *c, uint8_t off) {
    return ((((uint32_t)c->DB << 16) | rd16(ea_dp(c, off))) + c->Y) & 0xFFFFFF;
}
uint32_t ea_indl(Cpu *c, uint8_t off)  { return rd24(ea_dp(c, off)); }
uint32_t ea_indly(Cpu *c, uint8_t off) { return (rd24(ea_dp(c, off)) + c->Y) & 0xFFFFFF; }
uint32_t ea_sr(Cpu *c, uint8_t off)    { return (uint16_t)(c->S + off); }
uint32_t ea_sriy(Cpu *c, uint8_t off) {
    return ((((uint32_t)c->DB << 16) | rd16((uint16_t)(c->S + off))) + c->Y) & 0xFFFFFF;
}
uint32_t ea_abs(Cpu *c, uint16_t a)  { return ((uint32_t)c->DB << 16) | a; }
uint32_t ea_absx(Cpu *c, uint16_t a) { return ((((uint32_t)c->DB << 16) | a) + c->X) & 0xFFFFFF; }
uint32_t ea_absy(Cpu *c, uint16_t a) { return ((((uint32_t)c->DB << 16) | a) + c->Y) & 0xFFFFFF; }
uint32_t ea_longx(Cpu *c, uint32_t a) { return (a + c->X) & 0xFFFFFF; }

/* ---------------------------------------------------------- loads / ALU */
static inline uint32_t wmask(int w) { return (w == 1) ? 0xFFu : 0xFFFFu; }
static inline uint32_t wsign(int w) { return (w == 1) ? 0x80u : 0x8000u; }

void set_nz(Cpu *c, uint32_t v, int w) {
    v &= wmask(w);
    c->P &= (uint8_t)~(FLG_N | FLG_Z);
    if (v == 0) c->P |= FLG_Z;
    if (v & wsign(w)) c->P |= FLG_N;
}

static inline void put_a(Cpu *c, uint32_t r, int w) {
    if (w == 1) c->A = (uint16_t)((c->A & 0xFF00) | (r & 0xFF));
    else        c->A = (uint16_t)r;
}

void ld_a(Cpu *c, uint32_t v, int w) { v &= wmask(w); put_a(c, v, w); set_nz(c, v, w); }
void ld_x(Cpu *c, uint32_t v, int w) { v &= wmask(w); c->X = (uint16_t)v; set_nz(c, v, w); }
void ld_y(Cpu *c, uint32_t v, int w) { v &= wmask(w); c->Y = (uint16_t)v; set_nz(c, v, w); }

static void set_flag(Cpu *c, uint8_t f, int on) {
    if (on) c->P |= f; else c->P &= (uint8_t)~f;
}

void alu_adc(Cpu *c, uint32_t v, int w) {
    uint32_t mask = wmask(w), sign = wsign(w);
    uint32_t a = c->A & mask;
    v &= mask;
    uint32_t cin = c->P & FLG_C, r, carry, bin;
    bin = (a + v + cin) & mask;   /* binary result, used for V */
    if (c->P & FLG_D) {
        uint32_t cy = cin;
        r = 0;
        for (int i = 0; i < w * 2; i++) {
            uint32_t d = ((a >> (4 * i)) & 0xF) + ((v >> (4 * i)) & 0xF) + cy;
            if (d > 9) d += 6;
            cy = d > 0xF;
            r |= (d & 0xF) << (4 * i);
        }
        carry = cy;
    } else {
        r = a + v + cin;
        carry = r > mask;
        r &= mask;
    }
    set_flag(c, FLG_C, carry);
    set_flag(c, FLG_V, (~(a ^ v) & (a ^ bin) & sign) != 0);
    put_a(c, r, w);
    set_nz(c, r, w);
}

void alu_sbc(Cpu *c, uint32_t v, int w) {
    uint32_t mask = wmask(w), sign = wsign(w);
    uint32_t a = c->A & mask;
    v &= mask;
    uint32_t cin = c->P & FLG_C, r, carry;
    uint32_t vi = (~v) & mask;
    uint32_t bin = (a + vi + cin) & mask;
    if (c->P & FLG_D) {
        int borrow = !cin;
        r = 0;
        for (int i = 0; i < w * 2; i++) {
            int d = (int)((a >> (4 * i)) & 0xF) - (int)((v >> (4 * i)) & 0xF) - borrow;
            if (d < 0) { d += 10; borrow = 1; } else borrow = 0;
            r |= ((uint32_t)d & 0xF) << (4 * i);
        }
        carry = !borrow;
    } else {
        r = a + vi + cin;
        carry = r > mask;
        r &= mask;
    }
    set_flag(c, FLG_C, carry);
    set_flag(c, FLG_V, (~(a ^ vi) & (a ^ bin) & sign) != 0);
    put_a(c, r, w);
    set_nz(c, r, w);
}

void alu_and(Cpu *c, uint32_t v, int w) { uint32_t r = (c->A & v) & wmask(w); put_a(c, r, w); set_nz(c, r, w); }
void alu_ora(Cpu *c, uint32_t v, int w) { uint32_t r = ((c->A & wmask(w)) | v) & wmask(w); put_a(c, r, w); set_nz(c, r, w); }
void alu_eor(Cpu *c, uint32_t v, int w) { uint32_t r = ((c->A & wmask(w)) ^ v) & wmask(w); put_a(c, r, w); set_nz(c, r, w); }

void alu_cmp(Cpu *c, uint32_t reg, uint32_t v, int w) {
    uint32_t mask = wmask(w);
    reg &= mask;
    v &= mask;
    set_flag(c, FLG_C, reg >= v);
    set_nz(c, (reg - v) & mask, w);
}

void alu_bit(Cpu *c, uint32_t v, int w, int immediate) {
    uint32_t mask = wmask(w);
    v &= mask;
    set_flag(c, FLG_Z, ((c->A & mask) & v) == 0);
    if (!immediate) {
        set_flag(c, FLG_N, (v & wsign(w)) != 0);
        set_flag(c, FLG_V, (v & (wsign(w) >> 1)) != 0);
    }
}

static uint32_t shift_val(Cpu *c, uint32_t v, int kind, int w) {
    uint32_t mask = wmask(w), sign = wsign(w), r, carry;
    v &= mask;
    uint32_t cin = c->P & FLG_C;
    switch (kind) {
    case SH_ASL: carry = (v & sign) != 0; r = (v << 1) & mask; break;
    case SH_LSR: carry = v & 1;           r = v >> 1; break;
    case SH_ROL: carry = (v & sign) != 0; r = ((v << 1) | cin) & mask; break;
    default:     carry = v & 1;           r = (v >> 1) | (cin ? sign : 0); break;
    }
    set_flag(c, FLG_C, carry);
    set_nz(c, r, w);
    return r;
}

void shift_a(Cpu *c, int kind, int w) { put_a(c, shift_val(c, c->A, kind, w), w); }
void shift_m(Cpu *c, uint32_t addr, int kind, int w) {
    wr(c, addr, shift_val(c, rd(c, addr, w), kind, w), w);
}

void incdec_a(Cpu *c, int delta, int w) {
    uint32_t r = ((c->A & wmask(w)) + (uint32_t)delta) & wmask(w);
    put_a(c, r, w);
    set_nz(c, r, w);
}
void incdec_m(Cpu *c, uint32_t addr, int delta, int w) {
    uint32_t r = (rd(c, addr, w) + (uint32_t)delta) & wmask(w);
    wr(c, addr, r, w);
    set_nz(c, r, w);
}
void incdec_x(Cpu *c, int delta, int w) {
    uint32_t r = ((c->X & wmask(w)) + (uint32_t)delta) & wmask(w);
    c->X = (uint16_t)r;
    set_nz(c, r, w);
}
void incdec_y(Cpu *c, int delta, int w) {
    uint32_t r = ((c->Y & wmask(w)) + (uint32_t)delta) & wmask(w);
    c->Y = (uint16_t)r;
    set_nz(c, r, w);
}

void op_tsb(Cpu *c, uint32_t addr, int w) {
    uint32_t a = c->A & wmask(w), v = rd(c, addr, w);
    set_flag(c, FLG_Z, (a & v) == 0);
    wr(c, addr, v | a, w);
}
void op_trb(Cpu *c, uint32_t addr, int w) {
    uint32_t a = c->A & wmask(w), v = rd(c, addr, w);
    set_flag(c, FLG_Z, (a & v) == 0);
    wr(c, addr, v & ~a, w);
}

void xfer(Cpu *c, int kind, int wm, int wx) {
    switch (kind) {
    case X_TAX: c->X = (uint16_t)((wx == 1) ? (c->A & 0xFF) : c->A); set_nz(c, c->X, wx); break;
    case X_TAY: c->Y = (uint16_t)((wx == 1) ? (c->A & 0xFF) : c->A); set_nz(c, c->Y, wx); break;
    case X_TXA: put_a(c, c->X, wm); set_nz(c, c->X, wm); break;
    case X_TYA: put_a(c, c->Y, wm); set_nz(c, c->Y, wm); break;
    case X_TSX: c->X = (uint16_t)((wx == 1) ? (c->S & 0xFF) : c->S); set_nz(c, c->X, wx); break;
    case X_TXS: c->S = c->e ? (uint16_t)(0x100 | (c->X & 0xFF)) : c->X; break;
    case X_TXY: c->Y = c->X; set_nz(c, c->Y, wx); break;
    case X_TYX: c->X = c->Y; set_nz(c, c->X, wx); break;
    case X_TCS: c->S = c->e ? (uint16_t)(0x100 | (c->A & 0xFF)) : c->A; break;
    case X_TSC: c->A = c->S; set_nz(c, c->A, 2); break;
    case X_TCD: c->D = c->A; set_nz(c, c->D, 2); break;
    case X_TDC: c->A = c->D; set_nz(c, c->A, 2); break;
    }
}

/* -------------------------------------------------------- flags / misc */
void op_rep(Cpu *c, uint8_t mask) {
    if (c->e) mask &= (uint8_t)~0x30;
    c->P &= (uint8_t)~mask;
}
void op_sep(Cpu *c, uint8_t mask) {
    c->P |= mask;
    if (mask & FLG_X) { c->X &= 0xFF; c->Y &= 0xFF; }
}
void op_xce(Cpu *c) {
    uint8_t oldc = c->P & FLG_C;
    set_flag(c, FLG_C, c->e);
    c->e = oldc;
    if (c->e) {
        c->P |= 0x30;
        c->X &= 0xFF;
        c->Y &= 0xFF;
        c->S = (uint16_t)(0x100 | (c->S & 0xFF));
    }
}
void op_xba(Cpu *c) {
    c->A = (uint16_t)((c->A << 8) | (c->A >> 8));
    set_nz(c, c->A & 0xFF, 1);
}
void op_plp(Cpu *c) {
    c->P = pull8(c);
    if (c->e) c->P |= 0x30;
    if (c->P & FLG_X) { c->X &= 0xFF; c->Y &= 0xFF; }
}
void op_mvn(Cpu *c, uint8_t dst, uint8_t src) {
    uint16_t xm = (c->P & FLG_X) ? 0xFF : 0xFFFF;
    c->DB = dst;
    do {
        wr8(((uint32_t)dst << 16) | c->Y, rd8(((uint32_t)src << 16) | c->X));
        c->X = (c->X + 1) & xm;
        c->Y = (c->Y + 1) & xm;
        c->A--;
        hw_add_cycles(c, 7);
    } while (c->A != 0xFFFF);
}
void op_mvp(Cpu *c, uint8_t dst, uint8_t src) {
    uint16_t xm = (c->P & FLG_X) ? 0xFF : 0xFFFF;
    c->DB = dst;
    do {
        wr8(((uint32_t)dst << 16) | c->Y, rd8(((uint32_t)src << 16) | c->X));
        c->X = (c->X - 1) & xm;
        c->Y = (c->Y - 1) & xm;
        c->A--;
        hw_add_cycles(c, 7);
    } while (c->A != 0xFFFF);
}
void op_wai(Cpu *c) { hw_wai(c); }

void trap_op(Cpu *c, uint32_t addr, const char *what) {
    (void)c;
    if (g_trap_cb) g_trap_cb(addr, what);
    fprintf(stderr, "recomp: unsupported instruction %s at %02X:%04X\n",
            what, (unsigned)(addr >> 16), (unsigned)(addr & 0xFFFF));
    exit(2);
}
void trap_unlogged(Cpu *c, uint32_t addr) {
    (void)c;
    if (g_trap_cb) g_trap_cb(addr, "unlogged");
    fprintf(stderr, "recomp: reached code that was never logged/translated at %02X:%04X\n",
            (unsigned)(addr >> 16), (unsigned)(addr & 0xFFFF));
    exit(2);
}

/* --------------------------------------------------------------- stack */
void push8(Cpu *c, uint8_t v) {
    wr8(c->S, v);
    c->S--;
    if (c->e) c->S = (uint16_t)(0x100 | (c->S & 0xFF));
}
void push16(Cpu *c, uint16_t v) { push8(c, (uint8_t)(v >> 8)); push8(c, (uint8_t)v); }
uint8_t pull8(Cpu *c) {
    c->S++;
    if (c->e) c->S = (uint16_t)(0x100 | (c->S & 0xFF));
    return rd8(c->S);
}
uint16_t pull16(Cpu *c) { uint16_t lo = pull8(c); uint16_t hi = pull8(c); return (uint16_t)(lo | (hi << 8)); }
void push_val(Cpu *c, uint32_t v, int w) { if (w == 2) push16(c, (uint16_t)v); else push8(c, (uint8_t)v); }
void pull_a(Cpu *c, int w) {
    uint32_t v = (w == 2) ? pull16(c) : pull8(c);
    put_a(c, v, w);
    set_nz(c, v, w);
}
void pull_x(Cpu *c, int w) { uint32_t v = (w == 2) ? pull16(c) : pull8(c); c->X = (uint16_t)v; set_nz(c, v, w); }
void pull_y(Cpu *c, int w) { uint32_t v = (w == 2) ? pull16(c) : pull8(c); c->Y = (uint16_t)v; set_nz(c, v, w); }

/* ------------------------------------------------------------- dispatch */
int func_exists(uint32_t addr24) {
    uint32_t key = ((((addr24 >> 16) & 0x7F) << 16) | (addr24 & 0xFFFF));
    size_t lo = 0, hi = g_nfuncs;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (g_funcs[mid].addr == key) return 1;
        if (g_funcs[mid].addr < key) lo = mid + 1; else hi = mid;
    }
    return 0;
}

static void log_miss(uint32_t addr24) {
    static uint32_t seen[512];
    static int n;
    for (int i = 0; i < n; i++) if (seen[i] == addr24) return;
    if (n < 512) seen[n++] = addr24;
    FILE *f = fopen("missed_entries.txt", "a");
    if (f) { fprintf(f, "%06X\n", (unsigned)addr24); fclose(f); }
}

int g_force_interp;   /* testing aid: run everything through the interpreter */

void call_addr(Cpu *c, uint32_t addr24) {
    addr24 &= 0xFFFFFF;
    if (g_force_interp) { interp_run(c, addr24); return; }
    /* banks $80-$BF mirror $00-$3F */
    uint32_t key = ((addr24 >> 16) & 0x7F) << 16 | (addr24 & 0xFFFF);
    size_t lo = 0, hi = g_nfuncs;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (g_funcs[mid].addr == key) { g_enter_at = g_funcs[mid].enter; g_funcs[mid].fn(c); return; }
        if (g_funcs[mid].addr < key) lo = mid + 1; else hi = mid;
    }
    /* never translated: run it in the interpreter, and remember it for the next build */
    log_miss(addr24);
    interp_run(c, addr24);
}

/* ------------------------------------------------- calls and returns */
#define SHADOW_MAX 8192
typedef struct { uint32_t key; uint16_t lo; } ShadowEntry;   /* lo: lowest stack byte of the frame */
static ShadowEntry g_shadow[SHADOW_MAX];
static int g_shadow_n;
int g_unwind, g_unwind_to;
unsigned long g_stat_dead_frames, g_stat_computed_jumps;

static int shadow_push(Cpu *c, uint8_t bank, uint16_t ret16) {
    if (g_shadow_n >= SHADOW_MAX) {          /* far more frames than the game can really have */
        fprintf(stderr, "recomp: shadow stack overflow, resetting it\n");
        g_shadow_n = 0;
    }
    int d = g_shadow_n;
    g_shadow[g_shadow_n].key = ((uint32_t)bank << 16) | ret16;
    g_shadow[g_shadow_n].lo = (uint16_t)(c->S + 1);
    g_shadow_n++;
    return d;
}

int do_jsr(Cpu *c, uint8_t bank, uint16_t ret16) {
    push16(c, ret16);
    return shadow_push(c, bank, ret16);
}

int do_jsl(Cpu *c, uint8_t bank, uint16_t ret16) {
    push8(c, bank);
    push16(c, ret16);
    return shadow_push(c, bank, ret16);
}

/* drop frames the game has already popped off its stack (it discarded them) */
static void purge_dead(Cpu *c) {
    while (g_shadow_n > 0 && g_shadow[g_shadow_n - 1].lo <= c->S) {
        g_shadow_n--;
        g_stat_dead_frames++;
    }
}

static void finish_return(uint32_t key, uint32_t jump_target, Cpu *c) {
    for (int i = g_shadow_n - 1; i >= 0 && i >= g_shadow_n - 8; i--) {
        if (g_shadow[i].key == key) {
            g_unwind = 1;                    /* the call site with this id continues */
            g_unwind_to = i;
            g_shadow_n = i;
            return;
        }
    }
    /* not an address any call pushed: the PHA/RTS jump trick */
    g_stat_computed_jumps++;
    call_addr(c, jump_target);
}

void op_rts(Cpu *c, uint8_t bank) {
    purge_dead(c);
    uint16_t ra = pull16(c);
    finish_return(((uint32_t)bank << 16) | ra, ((uint32_t)bank << 16) | (uint16_t)(ra + 1), c);
}

void op_rtl(Cpu *c) {
    purge_dead(c);
    uint16_t ra = pull16(c);
    uint8_t bank = pull8(c);
    finish_return(((uint32_t)bank << 16) | ra, ((uint32_t)bank << 16) | (uint16_t)(ra + 1), c);
}

void shadow_describe(char *buf, size_t n) {
    size_t used = 0;
    used += (size_t)snprintf(buf + used, n - used, "call depth %d; most recent return addresses:", g_shadow_n);
    for (int i = g_shadow_n - 1; i >= 0 && i >= g_shadow_n - 4 && used < n; i--)
        used += (size_t)snprintf(buf + used, n - used, " %06X@%04X", (unsigned)g_shadow[i].key, (unsigned)g_shadow[i].lo);
}

void shadow_reset(void) { g_shadow_n = 0; g_unwind = 0; }
