#!/usr/bin/env python3
"""
translate.py - turn logged 65816 subroutines into C functions.

    python3 translate.py rom.sfc log.cdl out.c  [--all | 02BC15 02BC29 ...]

Each subroutine becomes `void sub_BBAAAA(Cpu *c)` built from calls into the
runtime (runtime.c), with branches turned into gotos. Register widths (8 or 16
bit) come from the Mesen2 log, which records them for every instruction that ran.
"""
import sys
from axelay_disasm import OPS, SIZE, F_CODE, F_SUBENTRY, F_X8, F_M8, rom_to_cpu, cpu_to_rom

CONDS = {
    "BPL": "!(c->P & FLG_N)", "BMI": "(c->P & FLG_N)",
    "BVC": "!(c->P & FLG_V)", "BVS": "(c->P & FLG_V)",
    "BCC": "!(c->P & FLG_C)", "BCS": "(c->P & FLG_C)",
    "BNE": "!(c->P & FLG_Z)", "BEQ": "(c->P & FLG_Z)",
}
FLAGOPS = {
    "CLC": "c->P &= (uint8_t)~FLG_C;", "SEC": "c->P |= FLG_C;",
    "CLI": "c->P &= (uint8_t)~FLG_I;", "SEI": "c->P |= FLG_I;",
    "CLD": "c->P &= (uint8_t)~FLG_D;", "SED": "c->P |= FLG_D;",
    "CLV": "c->P &= (uint8_t)~FLG_V;",
}
XFERS = {"TAX": "X_TAX", "TAY": "X_TAY", "TXA": "X_TXA", "TYA": "X_TYA",
         "TSX": "X_TSX", "TXS": "X_TXS", "TXY": "X_TXY", "TYX": "X_TYX",
         "TCS": "X_TCS", "TSC": "X_TSC", "TCD": "X_TCD", "TDC": "X_TDC"}
ALU = {"ADC": "alu_adc", "SBC": "alu_sbc", "AND": "alu_and", "ORA": "alu_ora", "EOR": "alu_eor"}
SHIFTS = {"ASL": "SH_ASL", "LSR": "SH_LSR", "ROL": "SH_ROL", "ROR": "SH_ROR"}


# co-op hooks: C code inserted before the given instruction
PATCH_BEFORE = {
    0x0598C0: "coop_wsel_count(c);",
    0x00A0CE: "if (coop_wsel_p1_done(c)) { op_rtl(c); return; }",
    0x00A13F: "if (coop_wsel_done(c)) { op_rtl(c); return; }",
    0x009E06: "coop_frame_tick(c);",                                   # state dispatcher: every frame, every state
    0x00A1D4: "coop_stage_start(c); if (g_unwind) return;",            # stage start, right after the game set up player 1's ship
    0x00A2E4: "coop_frame_begin(c);",                                  # start of a gameplay frame
    0x00A2F0: "coop_cam_before(c);", 0x00A2F4: "coop_cam_after(c);",
    0x00A300: "coop_after_p1_ship(c); if (g_unwind) return;",          # after player 1's ship update (00:BB1A)
    0x00A308: "coop_p2_turn_a(c); if (g_unwind) return;",              # after player 1's ship, weapons and shots: player 2's
    0x00A332: "coop_p2_turn_b(c); if (g_unwind) return;",              # after player 1's collision checks: player 2's
    0x02C4E4: "coop_enemy_target(c);",                                 # enemy AI dispatch: aim at the nearest player
    0x02BE7A: "coop_enemy_target(c);",                                 # second enemy group ($15B8-$1858): same thing
    0x02BE81: "coop_enemy_target_end(c);",
    0x02BC42: "coop_scale_damage(c);",                                 # shared enemy damage routine: lower the shot's damage in two-player play
    0x02C4F1: "coop_enemy_target_end(c);",                             # enemy loop tail: put the positions back
    0x00B8CC: "coop_title_menu(c); op_rtl(c); return;",               # title menu: START 1 / START 2 / SET UP replaces the pad part
    0x009F2F: "coop_title_select(c);",
    0x009F9A: "c->A = coop_title_blink_line();",                       # confirm blink: put the band on the chosen row                                 # title menu: Start pressed, map the choice
    0x00BA65: "coop_place_ship(c);",                                   # inside the spawn routine, position has just been set
    0x00BAAE: "if (coop_skip_hud()) { op_rtl(c); return; }",          # lives display: drawn once, for the shared pool
    0x0290AA: "if (coop_skip_hud()) { op_rtl(c); return; }",          # weapon icons on the HUD tilemap: player 1 only
    # a boss's death gives player 1 permanent invulnerability ($0324 = $FFFF) for the fly-away: player 2 gets it too
    0x0489A1: "coop_boss_clear(c);", 0x03DB6C: "coop_boss_clear(c);", 0x03F03D: "coop_boss_clear(c);",
    0x05C8DA: "coop_boss_clear(c);", 0x05D573: "coop_boss_clear(c);",
    0x00BD18: "coop_before_life_loss(c);",                             # the two places a life is taken off
    0x00C0F6: "coop_before_life_loss(c);",
    0x00C3D9: "coop_mark_begin(c);", 0x00C3DD: "coop_mark_end(c);",    # the four places the ship itself is drawn
    0x00C132: "coop_mark_begin(c);", 0x00C136: "coop_mark_end(c);",
    0x00C03E: "coop_mark_begin(c);", 0x00C049: "coop_mark_end(c);",   # stage 4 draws the body with a second call (00:C045)
    0x00BD54: "coop_mark_begin(c);", 0x00BD58: "coop_mark_end(c);",
}

STAGE_HOOKS = {
    0x00A2E4: "{ extern int g_stage; g_stage = 1; }",
    0x00A2E8: "{ extern int g_stage; g_stage = 2; }",
    0x00A2EC: "{ extern int g_stage; g_stage = 3; }",
    0x00A2F0: "{ extern int g_stage; g_stage = 4; }",
    0x00A2F4: "{ extern int g_stage; g_stage = 5; }",
    0x00A2F8: "{ extern int g_stage; g_stage = 6; }",
    0x00A2FC: "{ extern int g_stage; g_stage = 7; }",
    0x00A300: "{ extern int g_stage; g_stage = 8; }",
    0x00A304: "{ extern int g_stage; g_stage = 9; }",
    0x00A308: "{ extern int g_stage; g_stage = 10; }",
    0x00A30C: "{ extern int g_stage; g_stage = 11; }",
    0x00A310: "{ extern int g_stage; g_stage = 12; }",
    0x00A318: "{ extern int g_stage; g_stage = 13; }",
    0x00A31C: "{ extern int g_stage; g_stage = 14; }",
    0x00A320: "{ extern int g_stage; g_stage = 15; }",
    0x00A326: "{ extern int g_stage; g_stage = 16; }",
    0x00A32A: "{ extern int g_stage; g_stage = 17; }",
    0x00A32E: "{ extern int g_stage; g_stage = 18; }",
    0x00A332: "{ extern int g_stage; g_stage = 19; }",
    0x00A336: "{ extern int g_stage; g_stage = 20; }",
    0x00A33A: "{ extern int g_stage; g_stage = 21; }",
    0x00A33E: "{ extern int g_stage; g_stage = 0; }",
}

def key24(off):
    b, a = rom_to_cpu(off)
    return (b << 16) | a


def make_ins(rom, i, size, flags):
    mn, mode = OPS[rom[i]]
    raw = rom[i:i + size]
    v = 0
    for k, byte in enumerate(raw[1:]):
        v |= byte << (8 * k)
    ins = dict(off=i, mn=mn, mode=mode, size=size, flags=flags, raw=raw, v=v)
    bank, pc = rom_to_cpu(i)
    ins["bank"], ins["pc"] = bank, pc
    tgt = None
    if mode == "rel":
        d = raw[1] - 256 if raw[1] > 127 else raw[1]
        tgt = (bank, (pc + 2 + d) & 0xFFFF)
    elif mode == "rel16" and mn == "BRL":
        d = v - 65536 if v > 32767 else v
        tgt = (bank, (pc + 3 + d) & 0xFFFF)
    elif mn in ("JSR", "JMP") and mode == "abs":
        tgt = (bank, v)
    elif mn in ("JSL", "JML") and mode == "long":
        tgt = ((v >> 16) & 0xFF, v & 0xFFFF)
    if tgt is not None:
        ins["tgt"] = tgt
        ins["tgt_off"] = cpu_to_rom(*tgt)
    return ins


def decode_all(rom, cdl):
    insns = {}
    n = len(rom)
    i = 0
    while i < n:
        f = cdl[i]
        if not (f & F_CODE):
            i += 1
            continue
        mn, mode = OPS[rom[i]]
        if mode == "immM":
            size = 2 if f & F_M8 else 3
        elif mode == "immX":
            size = 2 if f & F_X8 else 3
        else:
            size = SIZE[mode]
        if i + size > n:
            i += 1
            continue
        insns[i] = make_ins(rom, i, size, f)
        i += size
    return insns


ROM = None
CDL = None
ENTRY_STATE = {}      # entry offset -> (m8, x8) for entry points the log never ran


def static_decode(off, m8, x8):
    """Decode never-logged code, using register widths carried over from the
    code that led here. Returns None if it doesn't look like safe code."""
    if ROM is None or off < 0 or off >= len(ROM) or (CDL[off] & 0x02):
        return None
    op = ROM[off]
    mn, mode = OPS[op]
    if mn in ("BRK", "COP", "WDM", "STP"):
        return None
    if mode == "immM":
        if m8 is None:
            return None
        size = 2 if m8 else 3
    elif mode == "immX":
        if x8 is None:
            return None
        size = 2 if x8 else 3
    else:
        size = SIZE[mode]
    if off + size > len(ROM):
        return None
    flags = F_CODE | (F_M8 if m8 else 0) | (F_X8 if x8 else 0)
    ins = make_ins(ROM, off, size, flags)
    ins["static"] = True
    ins["m8"], ins["x8"] = m8, x8
    return ins


def post_state(ins, m8, x8):
    mn, v = ins["mn"], ins["v"]
    if mn == "REP":
        if v & 0x20: m8 = False
        if v & 0x10: x8 = False
    elif mn == "SEP":
        if v & 0x20: m8 = True
        if v & 0x10: x8 = True
    elif mn in ("PLP", "XCE", "RTI"):
        return None, None
    return m8, x8


def find_entries(rom, cdl, insns):
    entries = set()
    for off, ins in insns.items():
        if cdl[off] & F_SUBENTRY:
            entries.add(off)
        if ins["mn"] in ("JSR", "JSL") and ins.get("tgt_off") is not None and ins["tgt_off"] in insns:
            entries.add(ins["tgt_off"])
    for vec in (0x7FFC, 0x7FEA, 0x7FEE):      # reset, NMI, IRQ
        a = rom[vec] | (rom[vec + 1] << 8)
        o = cpu_to_rom(0, a)
        if o in insns:
            entries.add(o)
    return entries


def ins_state(ins):
    """(m8, x8) in effect when this instruction runs."""
    if ins.get("static"):
        return ins["m8"], ins["x8"]
    f = ins["flags"]
    return bool(f & F_M8), bool(f & F_X8)


def flood(entry, insns, entries):
    """Collect every instruction reachable from `entry` without crossing a call
    or a jump to another subroutine. Code the log never ran is decoded
    statically, carrying the register widths forward. Also returns the direct
    call targets seen, as (offset, m8, x8)."""
    body, calls = {}, []
    st = ENTRY_STATE.get(entry, (None, None))
    todo = [(entry, st[0], st[1])]
    while todo:
        off, m8, x8 = todo.pop()
        if off in body:
            continue
        if off != entry and off in entries:
            continue                       # tail call / fall into another sub
        ins = insns.get(off)
        if ins is None:
            ins = static_decode(off, m8, x8)
            if ins is None:
                body[off] = None           # data or undecodable: trap
                continue
        body[off] = ins
        cm8, cx8 = ins_state(ins)
        nm8, nx8 = post_state(ins, cm8, cx8)
        mn, mode = ins["mn"], ins["mode"]
        nxt = off + ins["size"]
        if mn in ("JSR", "JSL") and mode in ("abs", "long") and ins.get("tgt_off") is not None:
            calls.append((ins["tgt_off"], nm8, nx8))
        if mn in ("RTS", "RTL", "RTI", "STP"):
            continue
        if mn in ("BRA", "BRL") or (mn in ("JMP", "JML") and mode in ("abs", "long")):
            if ins.get("tgt_off") is not None:
                todo.append((ins["tgt_off"], nm8, nx8))
            continue
        if mn in ("JMP", "JML"):           # indirect
            continue
        if mode == "rel" and ins.get("tgt_off") is not None:
            todo.append((ins["tgt_off"], nm8, nx8))
        todo.append((nxt, nm8, nx8))
    return body, calls


def ea_expr(ins):
    mode, v = ins["mode"], ins["v"]
    if mode == "dp":    return f"ea_dp(c, 0x{v:02X})"
    if mode == "dpx":   return f"ea_dpx(c, 0x{v:02X})"
    if mode == "dpy":   return f"ea_dpy(c, 0x{v:02X})"
    if mode == "ind":   return f"ea_ind(c, 0x{v:02X})"
    if mode == "indx":  return f"ea_indx(c, 0x{v:02X})"
    if mode == "indy":  return f"ea_indy(c, 0x{v:02X})"
    if mode == "indl":  return f"ea_indl(c, 0x{v:02X})"
    if mode == "indly": return f"ea_indly(c, 0x{v:02X})"
    if mode == "sr":    return f"ea_sr(c, 0x{v:02X})"
    if mode == "sriy":  return f"ea_sriy(c, 0x{v:02X})"
    if mode == "abs":   return f"ea_abs(c, 0x{v:04X})"
    if mode == "absx":  return f"ea_absx(c, 0x{v:04X})"
    if mode == "absy":  return f"ea_absy(c, 0x{v:04X})"
    if mode == "long":  return f"0x{v:06X}u"
    if mode == "longx": return f"ea_longx(c, 0x{v:06X}u)"
    raise ValueError(mode)


def translate_function(entry, insns, entries, known):
    body, _calls = flood(entry, insns, entries)
    offs = sorted(body)
    labels = set()
    unsupported = []

    cur_addr = [0]
    cur_tgt = [None]

    def jump(target_off, label_use=True):
        if target_off is None:
            if cur_tgt[0] is not None:
                return f"{{ interp_run(c, 0x{cur_tgt[0]:06X}u); return; }}"
            return f"{{ interp_run(c, 0x{cur_addr[0]:06X}u); return; }}"
        if target_off != entry and target_off in entries:
            if target_off in known:
                return f"{{ sub_{key24(target_off):06X}(c); return; }}"
            return f"{{ call_addr(c, 0x{key24(target_off):06X}u); return; }}"
        labels.add(target_off)
        return f"goto L_{key24(target_off):06X};"

    out_lines = {}
    for idx, off in enumerate(offs):
        ins = body[off]
        a24 = key24(off)
        lines = []
        if ins is None:
            out_lines[off] = [f"{{ interp_run(c, 0x{a24:06X}u); return; }}"]
            continue
        cur_addr[0] = a24
        cur_tgt[0] = (((ins['tgt'][0] << 16) | ins['tgt'][1]) if ins.get('tgt') else None)
        mn, mode = ins["mn"], ins["mode"]
        f = ins["flags"]
        m8s = bool(f & F_M8)          # widths the log saw (they decide immediate sizes)
        x8s = bool(f & F_X8)
        wm = "WM_(c)"                 # but the helpers use the real flags at run time
        wx = "WX_(c)"
        bank = ins["bank"]
        v = ins["v"]
        fall = True
        is_imm = mode in ("immM", "immX", "imm8")
        if mode == "immM":
            lines.append(f"if (((c->P & FLG_M) != 0) != {1 if m8s else 0}) {{ interp_run(c, 0x{a24:06X}u); return; }}")
        elif mode == "immX":
            lines.append(f"if (((c->P & FLG_X) != 0) != {1 if x8s else 0}) {{ interp_run(c, 0x{a24:06X}u); return; }}")

        def val(w):
            return f"0x{v:X}u" if is_imm else f"rd(c, {ea_expr(ins)}, {w})"

        if mn in ("LDA", "LDX", "LDY"):
            w = wm if mn == "LDA" else wx
            fn = {"LDA": "ld_a", "LDX": "ld_x", "LDY": "ld_y"}[mn]
            lines.append(f"{fn}(c, {val(w)}, {w});")
        elif mn in ("STA", "STX", "STY", "STZ"):
            w = wx if mn in ("STX", "STY") else wm
            src = {"STA": "c->A", "STX": "c->X", "STY": "c->Y", "STZ": "0"}[mn]
            lines.append(f"wr(c, {ea_expr(ins)}, {src}, {w});")
        elif mn in ALU:
            lines.append(f"{ALU[mn]}(c, {val(wm)}, {wm});")
        elif mn in ("CMP", "CPX", "CPY"):
            w = wm if mn == "CMP" else wx
            reg = {"CMP": "c->A", "CPX": "c->X", "CPY": "c->Y"}[mn]
            lines.append(f"alu_cmp(c, {reg}, {val(w)}, {w});")
        elif mn == "BIT":
            lines.append(f"alu_bit(c, {val(wm)}, {wm}, {1 if is_imm else 0});")
        elif mn in SHIFTS:
            if mode == "acc":
                lines.append(f"shift_a(c, {SHIFTS[mn]}, {wm});")
            else:
                lines.append(f"shift_m(c, {ea_expr(ins)}, {SHIFTS[mn]}, {wm});")
        elif mn in ("INC", "DEC"):
            d = 1 if mn == "INC" else -1
            if mode == "acc":
                lines.append(f"incdec_a(c, {d}, {wm});")
            else:
                lines.append(f"incdec_m(c, {ea_expr(ins)}, {d}, {wm});")
        elif mn in ("INX", "DEX", "INY", "DEY"):
            d = 1 if mn[0] == "I" else -1
            lines.append(f"incdec_{mn[2].lower()}(c, {d}, {wx});")
        elif mn in ("TSB", "TRB"):
            lines.append(f"op_{mn.lower()}(c, {ea_expr(ins)}, {wm});")
        elif mn in FLAGOPS:
            lines.append(FLAGOPS[mn])
        elif mn == "REP":
            lines.append(f"op_rep(c, 0x{v:02X});")
        elif mn == "SEP":
            lines.append(f"op_sep(c, 0x{v:02X});")
        elif mn == "XCE":
            lines.append("op_xce(c);")
        elif mn == "XBA":
            lines.append("op_xba(c);")
        elif mn in XFERS:
            lines.append(f"xfer(c, {XFERS[mn]}, {wm}, {wx});")
        elif mn == "NOP":
            lines.append(";")
        elif mn == "PHA":
            lines.append(f"push_val(c, c->A, {wm});")
        elif mn == "PLA":
            lines.append(f"pull_a(c, {wm});")
        elif mn == "PHX":
            lines.append(f"push_val(c, c->X, {wx});")
        elif mn == "PLX":
            lines.append(f"pull_x(c, {wx});")
        elif mn == "PHY":
            lines.append(f"push_val(c, c->Y, {wx});")
        elif mn == "PLY":
            lines.append(f"pull_y(c, {wx});")
        elif mn == "PHP":
            lines.append("push8(c, c->P);")
        elif mn == "PLP":
            lines.append("op_plp(c);")
        elif mn == "PHB":
            lines.append("push8(c, c->DB);")
        elif mn == "PLB":
            lines.append("c->DB = pull8(c); set_nz(c, c->DB, 1);")
        elif mn == "PHD":
            lines.append("push16(c, c->D);")
        elif mn == "PLD":
            lines.append("c->D = pull16(c); set_nz(c, c->D, 2);")
        elif mn == "PHK":
            lines.append(f"push8(c, 0x{bank:02X});")
        elif mn == "PEA":
            lines.append(f"push16(c, 0x{v:04X});")
        elif mn == "PEI":
            lines.append(f"push16(c, (uint16_t)rd16(ea_dp(c, 0x{v:02X})));")
        elif mn == "PER":
            d = v - 65536 if v > 32767 else v
            lines.append(f"push16(c, 0x{(ins['pc'] + 3 + d) & 0xFFFF:04X});")
        elif mn == "MVN":
            lines.append(f"op_mvn(c, 0x{ins['raw'][1]:02X}, 0x{ins['raw'][2]:02X});")
        elif mn == "MVP":
            lines.append(f"op_mvp(c, 0x{ins['raw'][1]:02X}, 0x{ins['raw'][2]:02X});")
        elif mn == "WAI":
            lines.append("op_wai(c);")
        elif mn in CONDS:
            lines.append(f"if ({CONDS[mn]}) {jump(ins.get('tgt_off'))}")
        elif mn in ("BRA", "BRL"):
            lines.append(jump(ins.get("tgt_off")))
            fall = False
        elif mn == "JSR" and mode == "abs":
            tk = key24(ins["tgt_off"]) if ins.get("tgt_off") is not None else None
            callee = f"sub_{tk:06X}(c);" if (tk is not None and ins["tgt_off"] in known) else f"call_addr(c, 0x{(bank << 16) | v:06X}u);"
            lines.append("{ int d = do_jsr(c, 0x%02X, 0x%04X); %s if (g_unwind) { if (g_unwind_to != d) return; g_unwind = 0; } }" % (bank, (ins['pc'] + 2) & 0xFFFF, callee))
        elif mn == "JSL":
            tk = key24(ins["tgt_off"]) if ins.get("tgt_off") is not None else None
            tb = (v >> 16) & 0xFF
            callee = f"sub_{tk:06X}(c);" if (tk is not None and ins["tgt_off"] in known) else f"call_addr(c, 0x{v:06X}u);"
            lines.append("{ int d = do_jsl(c, 0x%02X, 0x%04X); c->PB = 0x%02X; %s if (g_unwind) { if (g_unwind_to != d) return; g_unwind = 0; } c->PB = 0x%02X; }" % (bank, (ins['pc'] + 3) & 0xFFFF, tb, callee, bank))
        elif mn in ("JMP", "JML") and mode in ("abs", "long"):
            lines.append(jump(ins.get("tgt_off")))
            fall = False
        elif mn == "JMP" and mode == "absind":
            lines.append(f"c->PB = 0x{bank:02X};")
            lines.append(f"{{ uint32_t t = ((uint32_t)0x{bank:02X} << 16) | rd16(0x{v:04X}u); call_addr(c, t); return; }}")
            fall = False
        elif mn == "JMP" and mode == "absindx":
            lines.append(f"c->PB = 0x{bank:02X};")
            lines.append(f"{{ uint32_t t = ((uint32_t)0x{bank:02X} << 16) | rd16(((uint32_t)0x{bank:02X} << 16) | (uint16_t)(0x{v:04X} + c->X)); call_addr(c, t); return; }}")
            fall = False
        elif mn == "JML" and mode == "absindl":
            lines.append(f"{{ call_addr(c, rd24(0x{v:04X}u)); return; }}")
            fall = False
        elif mn == "JSR" and mode == "absindx":
            lines.append(f"c->PB = 0x{bank:02X};")
            lines.append("{ int d = do_jsr(c, 0x%02X, 0x%04X); uint32_t t = ((uint32_t)0x%02X << 16) | rd16(((uint32_t)0x%02X << 16) | (uint16_t)(0x%04X + c->X)); call_addr(c, t); if (g_unwind) { if (g_unwind_to != d) return; g_unwind = 0; } }" % (bank, (ins['pc'] + 2) & 0xFFFF, bank, bank, v))
        elif mn == "RTS":
            lines.append(f"op_rts(c, 0x{bank:02X}); return;")
            fall = False
        elif mn == "RTL":
            lines.append("op_rtl(c); return;")
            fall = False
        elif mn == "RTI":
            lines.append("op_plp(c); c->S += 3; return;")
            fall = False
        else:
            lines.append(f'trap_op(c, 0x{a24:06X}u, "{mn}");')
            unsupported.append((a24, mn))
            fall = False

        if fall:
            nxt = off + ins["size"]
            nxt_in_order = idx + 1 < len(offs) and offs[idx + 1] == nxt
            if not nxt_in_order:
                lines.append(jump(nxt))
        out_lines[off] = lines

    text = []
    ek = key24(entry)
    text.append(f"void sub_{ek:06X}(Cpu *c) {{")
    inner = sorted(o for o in offs if body[o] is not None and o != entry
                   and not body[o].get("static") and (CDL[o] & (F_SUBENTRY | 0x04)))
    if inner:
        for o in inner:
            labels.add(o)
        text.append("    if (g_enter_at) {")
        text.append("        uint32_t at = g_enter_at; g_enter_at = 0;")
        text.append("        switch (at) {")
        for o in inner:
            text.append(f"        case 0x{key24(o):06X}u: goto L_{key24(o):06X};")
        text.append("        default: break;")
        text.append("        }")
        text.append("    }")
    if offs and offs[0] != entry:
        # the entry point is not the lowest address in the body: start there
        labels.add(entry)
        text.append(f"    goto L_{ek:06X};")
    for off in offs:
        ins = body[off]
        a24 = key24(off)
        if off in labels:
            text.append(f"L_{a24:06X}: ;")
        if ins is None:
            text.append(f"    {{ interp_run(c, 0x{a24:06X}u); return; }}")
            continue
        raw = " ".join(f"{b:02X}" for b in ins["raw"])
        text.append(f"    /* {a24 >> 16:02X}:{a24 & 0xFFFF:04X}  {raw}  {ins['mn']} */")
        text.append(f"    TRACE(0x{a24:06X}u, 0x{ins['raw'][0]:02X});")
        if a24 in STAGE_HOOKS:
            text.append("    " + STAGE_HOOKS[a24])
        if a24 in PATCH_BEFORE:
            text.append("    " + PATCH_BEFORE[a24])
        for ln in out_lines[off]:
            text.append("    " + ln)
    text.append("}")
    return "\n".join(text), len(offs), unsupported, [key24(o) for o in inner]


def main():
    args = sys.argv[1:]
    rom_path, cdl_path, out_path = args[:3]
    sel = args[3:]
    extra = []
    exclude = []
    if '--exclude' in sel:
        k = sel.index('--exclude')
        exclude = [int(x, 16) for x in sel[k + 1:]]
        sel = sel[:k]
    if '--extra' in sel:
        k = sel.index('--extra')
        extra_path = sel[k + 1]
        sel = sel[:k] + sel[k + 2:]
        try:
            extra = [int(x.split()[0], 16) for x in open(extra_path) if x.strip()]
        except OSError:
            extra = []
    rom = open(rom_path, "rb").read()
    if len(rom) % 1024 == 512:
        rom = rom[512:]
    cdl = open(cdl_path, "rb").read()
    if cdl[:5] == b"CDLv2":
        cdl = cdl[9:]
    global ROM, CDL
    ROM, CDL = rom, cdl
    insns = decode_all(rom, cdl)
    entries = find_entries(rom, cdl, insns)
    for a24 in extra:
        o = cpu_to_rom((a24 >> 16) & 0xFF, a24 & 0xFFFF)
        if o is not None and o < len(rom):
            entries.add(o)
            if o not in insns:
                ENTRY_STATE[o] = (None, None)

    def discover(starts):
        """Flood from each entry, adding every call target found (including
        never-logged ones) as a new entry, until nothing new turns up."""
        work, seen, covered = list(starts), set(), set()
        while work:
            e = work.pop()
            if e in seen:
                continue
            seen.add(e)
            body, calls = flood(e, insns, entries)
            covered |= {o for o, i in body.items() if i is not None and o in insns}
            for (t, m8, x8) in calls:
                if t not in entries:
                    entries.add(t)
                    if t not in insns:
                        ENTRY_STATE[t] = (m8, x8)
                work.append(t)
        return covered

    if sel == ["--all"]:
        covered = discover(sorted(entries))
        extra = 0
        while True:
            orphans = sorted(o for o in insns if o not in covered)
            if not orphans:
                break
            pick = next((o for o in orphans if cdl[o] & (F_SUBENTRY | 0x04)), orphans[0])
            entries.add(pick)
            extra += 1
            covered |= discover([pick])
        static_entries = sum(1 for e in entries if e not in insns)
        print(f"logged instructions: {len(insns)}; extra entry points for code reached via jump tables: {extra}; "
              f"entry points in never-logged code: {static_entries}")
        chosen = sorted(entries)
    else:
        chosen = sorted(cpu_to_rom((int(s, 16) >> 16) & 0xFF, int(s, 16) & 0xFFFF) for s in sel)
    if exclude:
        drop = {cpu_to_rom((a >> 16) & 0xFF, a & 0xFFFF) for a in exclude}
        chosen = [e for e in chosen if e not in drop]
        print(f"excluded {len(drop)} functions (they will run in the interpreter)")
    known = set(chosen)
    funcs, bad, total_insn = [], [], 0
    table = {}                      # address key -> (function key, enter key or 0)
    inner_all = []
    for e in chosen:
        text, n, uns, inner = translate_function(e, insns, entries, known)
        funcs.append((key24(e), text))
        table[key24(e)] = (key24(e), 0)
        inner_all.append((key24(e), inner))
        total_insn += n
        bad.extend(uns)
    for fk, inner in inner_all:
        for k in inner:
            table.setdefault(k, (fk, k))      # main entries win over inner labels
    funcs.sort()
    with open(out_path, "w") as fh:
        fh.write("/* GENERATED by translate.py - do not edit by hand. */\n")
        fh.write('#include "snes_cpu.h"\n#include "coop.h"\n\n')
        for k, _ in funcs:
            fh.write(f"void sub_{k:06X}(Cpu *c);\n")
        fh.write("\n")
        for k, text in funcs:
            fh.write(text + "\n\n")
        fh.write("const FuncEntry g_funcs[] = {\n")
        for k in sorted(table):
            fk, en = table[k]
            fh.write(f"    {{0x{k:06X}u, sub_{fk:06X}, 0x{en:06X}u}},\n")
        fh.write("};\n")
        fh.write(f"const size_t g_nfuncs = {len(table)};\n")
    print(f"translated {len(funcs)} functions ({len(table)} address entries), {total_insn} instructions; unsupported instructions: {len(bad)}")
    for a24, mn in bad[:20]:
        print(f"   unsupported {mn} at {a24 >> 16:02X}:{a24 & 0xFFFF:04X}")


if __name__ == "__main__":
    main()
