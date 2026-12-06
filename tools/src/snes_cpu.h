/* snes_cpu.h - runtime for statically recompiled 65816 code.
 *
 * The translator (translate.py) turns each logged subroutine into a C
 * function that takes a Cpu* and calls the helpers declared here, so the
 * generated code behaves like the original instructions did.
 */
#ifndef SNES_CPU_H
#define SNES_CPU_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint16_t A, X, Y, S, D;
    uint8_t DB, PB;
    uint8_t P;  /* N V M X D I Z C */
    uint8_t e;  /* emulation flag */
} Cpu;

enum {
    FLG_C = 0x01, FLG_Z = 0x02, FLG_I = 0x04, FLG_D = 0x08,
    FLG_X = 0x10, FLG_M = 0x20, FLG_V = 0x40, FLG_N = 0x80
};

/* register widths follow the processor flags at run time */
#define WM_(c) (((c)->P & FLG_M) ? 1 : 2)
#define WX_(c) (((c)->P & FLG_X) ? 1 : 2)

/* ---- memory bus (LoROM) ---- */
typedef struct {
    const uint8_t *rom;
    size_t rom_size;
    uint8_t wram[0x20000];
    uint8_t hw[0x6000];                      /* $0000-$5FFF register shadow */
    uint8_t (*hw_read)(uint16_t addr);       /* optional hooks for $2000-$5FFF */
    void (*hw_write)(uint16_t addr, uint8_t v);
    unsigned long unmapped_reads, unmapped_writes;
} Bus;

extern Bus g_bus;

uint8_t rd8(uint32_t addr);
void wr8(uint32_t addr, uint8_t v);
uint32_t rd(Cpu *c, uint32_t addr, int w);        /* w = 1 or 2 bytes */
void wr(Cpu *c, uint32_t addr, uint32_t v, int w);
uint16_t rd16(uint32_t addr);
uint32_t rd24(uint32_t addr);

/* ---- effective addresses ---- */
uint32_t ea_dp(Cpu *c, uint8_t off);
uint32_t ea_dpx(Cpu *c, uint8_t off);
uint32_t ea_dpy(Cpu *c, uint8_t off);
uint32_t ea_ind(Cpu *c, uint8_t off);     /* (dp)     */
uint32_t ea_indx(Cpu *c, uint8_t off);    /* (dp,X)   */
uint32_t ea_indy(Cpu *c, uint8_t off);    /* (dp),Y   */
uint32_t ea_indl(Cpu *c, uint8_t off);    /* [dp]     */
uint32_t ea_indly(Cpu *c, uint8_t off);   /* [dp],Y   */
uint32_t ea_sr(Cpu *c, uint8_t off);      /* sr,S     */
uint32_t ea_sriy(Cpu *c, uint8_t off);    /* (sr,S),Y */
uint32_t ea_abs(Cpu *c, uint16_t a);
uint32_t ea_absx(Cpu *c, uint16_t a);
uint32_t ea_absy(Cpu *c, uint16_t a);
uint32_t ea_longx(Cpu *c, uint32_t a);

/* ---- loads / ALU ---- */
void set_nz(Cpu *c, uint32_t v, int w);
void ld_a(Cpu *c, uint32_t v, int w);
void ld_x(Cpu *c, uint32_t v, int w);
void ld_y(Cpu *c, uint32_t v, int w);
void alu_adc(Cpu *c, uint32_t v, int w);
void alu_sbc(Cpu *c, uint32_t v, int w);
void alu_and(Cpu *c, uint32_t v, int w);
void alu_ora(Cpu *c, uint32_t v, int w);
void alu_eor(Cpu *c, uint32_t v, int w);
void alu_cmp(Cpu *c, uint32_t reg, uint32_t v, int w);
void alu_bit(Cpu *c, uint32_t v, int w, int immediate);
enum { SH_ASL, SH_LSR, SH_ROL, SH_ROR };
void shift_a(Cpu *c, int kind, int w);
void shift_m(Cpu *c, uint32_t addr, int kind, int w);
void incdec_a(Cpu *c, int delta, int w);
void incdec_m(Cpu *c, uint32_t addr, int delta, int w);
void incdec_x(Cpu *c, int delta, int w);
void incdec_y(Cpu *c, int delta, int w);
void op_tsb(Cpu *c, uint32_t addr, int w);
void op_trb(Cpu *c, uint32_t addr, int w);

enum { X_TAX, X_TAY, X_TXA, X_TYA, X_TSX, X_TXS, X_TXY, X_TYX,
       X_TCS, X_TSC, X_TCD, X_TDC };
void xfer(Cpu *c, int kind, int wm, int wx);

/* ---- flags / misc ---- */
void op_rep(Cpu *c, uint8_t mask);
void op_sep(Cpu *c, uint8_t mask);
void op_xce(Cpu *c);
void op_xba(Cpu *c);
void op_plp(Cpu *c);
void op_mvn(Cpu *c, uint8_t dst, uint8_t src);
void op_mvp(Cpu *c, uint8_t dst, uint8_t src);
void op_wai(Cpu *c);
void hw_add_cycles(Cpu *c, int cpu_cycles);   /* extra time (block moves); no-op without hardware */
void trap_op(Cpu *c, uint32_t addr, const char *what);
void trap_unlogged(Cpu *c, uint32_t addr);

/* ---- stack ---- */
void push8(Cpu *c, uint8_t v);
void push16(Cpu *c, uint16_t v);
uint8_t pull8(Cpu *c);
uint16_t pull16(Cpu *c);
void push_val(Cpu *c, uint32_t v, int w);   /* PHA/PHX/PHY */
void pull_a(Cpu *c, int w);
void pull_x(Cpu *c, int w);
void pull_y(Cpu *c, int w);

/* ---- optional per-instruction tracing (compile with -DTRACE_PC) ---- */
#ifdef TRACE_PC
void trace_hook(Cpu *c, uint32_t addr24, uint8_t opcode);
#define TRACE(a, op) trace_hook(c, (a), (op))
#else
#define TRACE(a, op) ((void)0)
#endif

/* called (if set) instead of exiting when untranslated/unsupported code is hit */
extern void (*g_trap_cb)(uint32_t addr24, const char *what);

/* ---- subroutine calls and returns ----
 * A shadow stack remembers each translated call together with where its return
 * address sits on the emulated stack. That lets RTS/RTL tell apart:
 *   - a normal return,
 *   - a return after the game threw away stack frames (the C calls in between
 *     are unwound: g_unwind is set and every call site checks it),
 *   - the PHA/RTS "computed jump" trick. */
extern int g_unwind, g_unwind_to;
extern unsigned long g_stat_dead_frames, g_stat_computed_jumps;
int do_jsr(Cpu *c, uint8_t bank, uint16_t ret16);        /* returns this call's id */
int do_jsl(Cpu *c, uint8_t bank, uint16_t ret16);
void shadow_describe(char *buf, size_t n);                /* text for crash reports */
void op_rts(Cpu *c, uint8_t bank);
void op_rtl(Cpu *c);

/* ---- calls between recompiled functions ---- */
typedef void (*GenFn)(Cpu *c);
typedef struct { uint32_t addr; GenFn fn; uint32_t enter; } FuncEntry;
extern uint32_t g_enter_at;   /* nonzero: start the next generated function at this label */
extern const FuncEntry g_funcs[];
extern const size_t g_nfuncs;
void call_addr(Cpu *c, uint32_t addr24);
void interp_run(Cpu *c, uint32_t addr24);
extern int g_force_interp;
void shadow_reset(void);   /* fallback for code with no translated function */

#endif
