/* interp.c - fallback interpreter for code the translator never saw.
 *
 * The game logs never ran every path (boss events, rare enemies, ...). When the
 * translated game jumps to code with no translated function, this runs it one
 * instruction at a time with the same helpers the translated code uses, until
 * it returns. It behaves exactly like a translated function: it ends with a
 * return that follows the shadow stack, and its calls check for unwinding.
 */
#include <stdio.h>
#include "snes_cpu.h"
#include "interp_tab.h"

int func_exists(uint32_t addr24);

#define WM() ((((c->P & FLG_M) != 0) || c->e) ? 1 : 2)
#define WX() ((((c->P & FLG_X) != 0) || c->e) ? 1 : 2)

static int op_size(int mode, int wm, int wx) {
    switch (mode) {
    case A_imp: case A_acc: return 1;
    case A_immM: return wm == 1 ? 2 : 3;
    case A_immX: return wx == 1 ? 2 : 3;
    case A_imm8: case A_sig: case A_dp: case A_dpx: case A_dpy: case A_ind: case A_indx:
    case A_indy: case A_indl: case A_indly: case A_sr: case A_sriy: case A_rel: return 2;
    case A_abs: case A_absx: case A_absy: case A_absind: case A_absindx: case A_absindl:
    case A_rel16: case A_blk: return 3;
    case A_long: case A_longx: return 4;
    default: return 1;
    }
}

static uint32_t eff_addr(Cpu *c, int mode, uint32_t v) {
    switch (mode) {
    case A_dp: return ea_dp(c, (uint8_t)v);
    case A_dpx: return ea_dpx(c, (uint8_t)v);
    case A_dpy: return ea_dpy(c, (uint8_t)v);
    case A_ind: return ea_ind(c, (uint8_t)v);
    case A_indx: return ea_indx(c, (uint8_t)v);
    case A_indy: return ea_indy(c, (uint8_t)v);
    case A_indl: return ea_indl(c, (uint8_t)v);
    case A_indly: return ea_indly(c, (uint8_t)v);
    case A_sr: return ea_sr(c, (uint8_t)v);
    case A_sriy: return ea_sriy(c, (uint8_t)v);
    case A_abs: return ea_abs(c, (uint16_t)v);
    case A_absx: return ea_absx(c, (uint16_t)v);
    case A_absy: return ea_absy(c, (uint16_t)v);
    case A_long: return v & 0xFFFFFF;
    case A_longx: return ea_longx(c, v);
    default: return 0;
    }
}

static int is_imm(int mode) { return mode == A_immM || mode == A_immX || mode == A_imm8; }

void interp_run(Cpu *c, uint32_t pc24) {
    uint8_t bank = (uint8_t)(pc24 >> 16);
    uint16_t pc = (uint16_t)pc24;
    for (;;) {
        uint32_t a24 = ((uint32_t)bank << 16) | pc;
        uint8_t opcode = rd8(a24);
        TRACE(a24, opcode);
        c->PB = bank;
        int mn = g_optab[opcode].mn, mode = g_optab[opcode].mode;
        int wm = WM(), wx = WX();
        int size = op_size(mode, wm, wx);
        uint32_t v = 0;
        for (int k = 1; k < size; k++) v |= (uint32_t)rd8(((uint32_t)bank << 16) | (uint16_t)(pc + k)) << (8 * (k - 1));
        uint16_t next = (uint16_t)(pc + size);
        uint32_t ea = 0;
        int imm = is_imm(mode);
        if (!imm && mode != A_imp && mode != A_acc && mode != A_rel && mode != A_rel16 && mode != A_blk &&
            mode != A_sig && mode != A_absind && mode != A_absindx && mode != A_absindl)
            ea = eff_addr(c, mode, v);
#define VAL(w) (imm ? (v & ((w) == 1 ? 0xFFu : 0xFFFFu)) : rd(c, ea, (w)))
        int branch = -1;               /* -1: no branch decision made */
        switch (mn) {
        case M_LDA: ld_a(c, VAL(wm), wm); break;
        case M_LDX: ld_x(c, VAL(wx), wx); break;
        case M_LDY: ld_y(c, VAL(wx), wx); break;
        case M_STA: wr(c, ea, c->A, wm); break;
        case M_STX: wr(c, ea, c->X, wx); break;
        case M_STY: wr(c, ea, c->Y, wx); break;
        case M_STZ: wr(c, ea, 0, wm); break;
        case M_ADC: alu_adc(c, VAL(wm), wm); break;
        case M_SBC: alu_sbc(c, VAL(wm), wm); break;
        case M_AND: alu_and(c, VAL(wm), wm); break;
        case M_ORA: alu_ora(c, VAL(wm), wm); break;
        case M_EOR: alu_eor(c, VAL(wm), wm); break;
        case M_CMP: alu_cmp(c, c->A, VAL(wm), wm); break;
        case M_CPX: alu_cmp(c, c->X, VAL(wx), wx); break;
        case M_CPY: alu_cmp(c, c->Y, VAL(wx), wx); break;
        case M_BIT: alu_bit(c, VAL(wm), wm, imm); break;
        case M_ASL: if (mode == A_acc) shift_a(c, SH_ASL, wm); else shift_m(c, ea, SH_ASL, wm); break;
        case M_LSR: if (mode == A_acc) shift_a(c, SH_LSR, wm); else shift_m(c, ea, SH_LSR, wm); break;
        case M_ROL: if (mode == A_acc) shift_a(c, SH_ROL, wm); else shift_m(c, ea, SH_ROL, wm); break;
        case M_ROR: if (mode == A_acc) shift_a(c, SH_ROR, wm); else shift_m(c, ea, SH_ROR, wm); break;
        case M_INC: if (mode == A_acc) incdec_a(c, 1, wm); else incdec_m(c, ea, 1, wm); break;
        case M_DEC: if (mode == A_acc) incdec_a(c, -1, wm); else incdec_m(c, ea, -1, wm); break;
        case M_INX: incdec_x(c, 1, wx); break;
        case M_DEX: incdec_x(c, -1, wx); break;
        case M_INY: incdec_y(c, 1, wx); break;
        case M_DEY: incdec_y(c, -1, wx); break;
        case M_TSB: op_tsb(c, ea, wm); break;
        case M_TRB: op_trb(c, ea, wm); break;
        case M_CLC: c->P &= (uint8_t)~FLG_C; break;
        case M_SEC: c->P |= FLG_C; break;
        case M_CLI: c->P &= (uint8_t)~FLG_I; break;
        case M_SEI: c->P |= FLG_I; break;
        case M_CLD: c->P &= (uint8_t)~FLG_D; break;
        case M_SED: c->P |= FLG_D; break;
        case M_CLV: c->P &= (uint8_t)~FLG_V; break;
        case M_REP: op_rep(c, (uint8_t)v); break;
        case M_SEP: op_sep(c, (uint8_t)v); break;
        case M_XCE: op_xce(c); break;
        case M_XBA: op_xba(c); break;
        case M_TAX: xfer(c, X_TAX, wm, wx); break;
        case M_TAY: xfer(c, X_TAY, wm, wx); break;
        case M_TXA: xfer(c, X_TXA, wm, wx); break;
        case M_TYA: xfer(c, X_TYA, wm, wx); break;
        case M_TSX: xfer(c, X_TSX, wm, wx); break;
        case M_TXS: xfer(c, X_TXS, wm, wx); break;
        case M_TXY: xfer(c, X_TXY, wm, wx); break;
        case M_TYX: xfer(c, X_TYX, wm, wx); break;
        case M_TCS: xfer(c, X_TCS, wm, wx); break;
        case M_TSC: xfer(c, X_TSC, wm, wx); break;
        case M_TCD: xfer(c, X_TCD, wm, wx); break;
        case M_TDC: xfer(c, X_TDC, wm, wx); break;
        case M_NOP: break;
        case M_PHA: push_val(c, c->A, wm); break;
        case M_PLA: pull_a(c, wm); break;
        case M_PHX: push_val(c, c->X, wx); break;
        case M_PLX: pull_x(c, wx); break;
        case M_PHY: push_val(c, c->Y, wx); break;
        case M_PLY: pull_y(c, wx); break;
        case M_PHP: push8(c, c->P); break;
        case M_PLP: op_plp(c); break;
        case M_PHB: push8(c, c->DB); break;
        case M_PLB: c->DB = pull8(c); set_nz(c, c->DB, 1); break;
        case M_PHD: push16(c, c->D); break;
        case M_PLD: c->D = pull16(c); set_nz(c, c->D, 2); break;
        case M_PHK: push8(c, bank); break;
        case M_PEA: push16(c, (uint16_t)v); break;
        case M_PEI: push16(c, (uint16_t)rd16(ea_dp(c, (uint8_t)v))); break;
        case M_PER: push16(c, (uint16_t)(next + (int16_t)v)); break;
        case M_MVN: op_mvn(c, (uint8_t)(v & 0xFF), (uint8_t)((v >> 8) & 0xFF)); break;
        case M_MVP: op_mvp(c, (uint8_t)(v & 0xFF), (uint8_t)((v >> 8) & 0xFF)); break;
        case M_WAI: op_wai(c); break;
        case M_BPL: branch = !(c->P & FLG_N); break;
        case M_BMI: branch = (c->P & FLG_N) != 0; break;
        case M_BVC: branch = !(c->P & FLG_V); break;
        case M_BVS: branch = (c->P & FLG_V) != 0; break;
        case M_BCC: branch = !(c->P & FLG_C); break;
        case M_BCS: branch = (c->P & FLG_C) != 0; break;
        case M_BNE: branch = !(c->P & FLG_Z); break;
        case M_BEQ: branch = (c->P & FLG_Z) != 0; break;
        case M_BRA: branch = 1; break;
        case M_BRL: branch = 1; break;
        case M_JMP: case M_JML: {
            uint32_t t;
            if (mode == A_abs) t = ((uint32_t)bank << 16) | (uint16_t)v;
            else if (mode == A_long) t = v & 0xFFFFFF;
            else if (mode == A_absind) t = ((uint32_t)bank << 16) | rd16(v & 0xFFFF);
            else if (mode == A_absindx) t = ((uint32_t)bank << 16) | rd16(((uint32_t)bank << 16) | (uint16_t)(v + c->X));
            else t = rd24(v & 0xFFFF);                      /* JML [abs] */
            if (!g_force_interp && func_exists(t)) { call_addr(c, t); return; }   /* hand over to translated code */
            bank = (uint8_t)(t >> 16); pc = (uint16_t)t;
            continue;
        }
        case M_JSR: case M_JSL: {
            uint32_t t; int d;
            if (mn == M_JSL) {
                t = v & 0xFFFFFF;
                d = do_jsl(c, bank, (uint16_t)(next - 1));
                c->PB = (uint8_t)(t >> 16);
            } else {
                if (mode == A_absindx) t = ((uint32_t)bank << 16) | rd16(((uint32_t)bank << 16) | (uint16_t)(v + c->X));
                else t = ((uint32_t)bank << 16) | (uint16_t)v;
                d = do_jsr(c, bank, (uint16_t)(next - 1));
            }
            call_addr(c, t);
            if (g_unwind) { if (g_unwind_to != d) return; g_unwind = 0; }
            c->PB = bank;
            break;
        }
        case M_RTS: op_rts(c, bank); return;
        case M_RTL: op_rtl(c); return;
        case M_RTI: op_plp(c); c->S += 3; return;
        default:
            trap_op(c, a24, "BRK/COP/WDM/STP");
            return;
        }
        if (branch == 1) {
            int32_t off = (mode == A_rel16) ? (int16_t)v : (int8_t)v;
            pc = (uint16_t)(next + off);
        } else {
            pc = next;
        }
    }
}
