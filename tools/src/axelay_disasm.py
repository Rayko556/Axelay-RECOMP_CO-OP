#!/usr/bin/env python3
"""
axelay_disasm.py - turn a SNES ROM + a Mesen2 Code/Data Log (CDL) into a
labeled 65816 disassembly.

Usage:
    python3 axelay_disasm.py axelay.smc axelay.cdl out_dir

Why the CDL matters: the 65816 CPU has 8-bit/16-bit modes for the accumulator
and index registers, and that changes how many bytes an instruction takes.
Mesen2 records the mode for every instruction it actually saw run, so we can
decode each instruction at its true size instead of guessing.

Only bytes the game really executed are treated as code. Everything else in a
code bank is printed as DATA (the game read it) or UNLOGGED (never touched
during your playthroughs).
"""
import sys, os, collections

# ---------------------------------------------------------------- CDL flags
F_CODE, F_DATA, F_JUMPTGT, F_SUBENTRY, F_X8, F_M8 = 0x01, 0x02, 0x04, 0x08, 0x10, 0x20

# ---------------------------------------------------------- opcode table
# mode names -> operand byte count (immM / immX depend on CDL flags)
T = """
00 BRK sig|01 ORA indx|02 COP sig|03 ORA sr|04 TSB dp|05 ORA dp|06 ASL dp|07 ORA indl|08 PHP imp|09 ORA immM|0A ASL acc|0B PHD imp|0C TSB abs|0D ORA abs|0E ASL abs|0F ORA long
10 BPL rel|11 ORA indy|12 ORA ind|13 ORA sriy|14 TRB dp|15 ORA dpx|16 ASL dpx|17 ORA indly|18 CLC imp|19 ORA absy|1A INC acc|1B TCS imp|1C TRB abs|1D ORA absx|1E ASL absx|1F ORA longx
20 JSR abs|21 AND indx|22 JSL long|23 AND sr|24 BIT dp|25 AND dp|26 ROL dp|27 AND indl|28 PLP imp|29 AND immM|2A ROL acc|2B PLD imp|2C BIT abs|2D AND abs|2E ROL abs|2F AND long
30 BMI rel|31 AND indy|32 AND ind|33 AND sriy|34 BIT dpx|35 AND dpx|36 ROL dpx|37 AND indly|38 SEC imp|39 AND absy|3A DEC acc|3B TSC imp|3C BIT absx|3D AND absx|3E ROL absx|3F AND longx
40 RTI imp|41 EOR indx|42 WDM sig|43 EOR sr|44 MVP blk|45 EOR dp|46 LSR dp|47 EOR indl|48 PHA imp|49 EOR immM|4A LSR acc|4B PHK imp|4C JMP abs|4D EOR abs|4E LSR abs|4F EOR long
50 BVC rel|51 EOR indy|52 EOR ind|53 EOR sriy|54 MVN blk|55 EOR dpx|56 LSR dpx|57 EOR indly|58 CLI imp|59 EOR absy|5A PHY imp|5B TCD imp|5C JML long|5D EOR absx|5E LSR absx|5F EOR longx
60 RTS imp|61 ADC indx|62 PER rel16|63 ADC sr|64 STZ dp|65 ADC dp|66 ROR dp|67 ADC indl|68 PLA imp|69 ADC immM|6A ROR acc|6B RTL imp|6C JMP absind|6D ADC abs|6E ROR abs|6F ADC long
70 BVS rel|71 ADC indy|72 ADC ind|73 ADC sriy|74 STZ dpx|75 ADC dpx|76 ROR dpx|77 ADC indly|78 SEI imp|79 ADC absy|7A PLY imp|7B TDC imp|7C JMP absindx|7D ADC absx|7E ROR absx|7F ADC longx
80 BRA rel|81 STA indx|82 BRL rel16|83 STA sr|84 STY dp|85 STA dp|86 STX dp|87 STA indl|88 DEY imp|89 BIT immM|8A TXA imp|8B PHB imp|8C STY abs|8D STA abs|8E STX abs|8F STA long
90 BCC rel|91 STA indy|92 STA ind|93 STA sriy|94 STY dpx|95 STA dpx|96 STX dpy|97 STA indly|98 TYA imp|99 STA absy|9A TXS imp|9B TXY imp|9C STZ abs|9D STA absx|9E STZ absx|9F STA longx
A0 LDY immX|A1 LDA indx|A2 LDX immX|A3 LDA sr|A4 LDY dp|A5 LDA dp|A6 LDX dp|A7 LDA indl|A8 TAY imp|A9 LDA immM|AA TAX imp|AB PLB imp|AC LDY abs|AD LDA abs|AE LDX abs|AF LDA long
B0 BCS rel|B1 LDA indy|B2 LDA ind|B3 LDA sriy|B4 LDY dpx|B5 LDA dpx|B6 LDX dpy|B7 LDA indly|B8 CLV imp|B9 LDA absy|BA TSX imp|BB TYX imp|BC LDY absx|BD LDA absx|BE LDX absy|BF LDA longx
C0 CPY immX|C1 CMP indx|C2 REP imm8|C3 CMP sr|C4 CPY dp|C5 CMP dp|C6 DEC dp|C7 CMP indl|C8 INY imp|C9 CMP immM|CA DEX imp|CB WAI imp|CC CPY abs|CD CMP abs|CE DEC abs|CF CMP long
D0 BNE rel|D1 CMP indy|D2 CMP ind|D3 CMP sriy|D4 PEI ind|D5 CMP dpx|D6 DEC dpx|D7 CMP indly|D8 CLD imp|D9 CMP absy|DA PHX imp|DB STP imp|DC JML absindl|DD CMP absx|DE DEC absx|DF CMP longx
E0 CPX immX|E1 SBC indx|E2 SEP imm8|E3 SBC sr|E4 CPX dp|E5 SBC dp|E6 INC dp|E7 SBC indl|E8 INX imp|E9 SBC immM|EA NOP imp|EB XBA imp|EC CPX abs|ED SBC abs|EE INC abs|EF SBC long
F0 BEQ rel|F1 SBC indy|F2 SBC ind|F3 SBC sriy|F4 PEA abs|F5 SBC dpx|F6 INC dpx|F7 SBC indly|F8 SED imp|F9 SBC absy|FA PLX imp|FB XCE imp|FC JSR absindx|FD SBC absx|FE INC absx|FF SBC longx
"""
OPS = {}
for tok in T.replace("\n", "|").split("|"):
    tok = tok.strip()
    if not tok:
        continue
    op, mn, mode = tok.split()
    OPS[int(op, 16)] = (mn, mode)
assert len(OPS) == 256, len(OPS)

SIZE = dict(imp=1, acc=1, imm8=2, sig=2, dp=2, dpx=2, dpy=2, ind=2, indx=2, indy=2,
            indl=2, indly=2, sr=2, sriy=2, rel=2, abs=3, absx=3, absy=3, absind=3,
            absindx=3, absindl=3, rel16=3, blk=3, long=4, longx=4)

# ------------------------------------------------- hardware register names
HW = {}
_ppu = ("INIDISP OBSEL OAMADDL OAMADDH OAMDATA BGMODE MOSAIC BG1SC BG2SC BG3SC BG4SC "
        "BG12NBA BG34NBA BG1HOFS BG1VOFS BG2HOFS BG2VOFS BG3HOFS BG3VOFS BG4HOFS BG4VOFS "
        "VMAIN VMADDL VMADDH VMDATAL VMDATAH M7SEL M7A M7B M7C M7D M7X M7Y CGADD CGDATA "
        "W12SEL W34SEL WOBJSEL WH0 WH1 WH2 WH3 WBGLOG WOBJLOG TM TS TMW TSW CGWSEL CGADSUB "
        "COLDATA SETINI MPYL MPYM MPYH SLHV OAMDATAREAD VMDATALREAD VMDATAHREAD CGDATAREAD "
        "OPHCT OPVCT STAT77 STAT78 APUIO0 APUIO1 APUIO2 APUIO3").split()
for i, n in enumerate(_ppu):
    HW[0x2100 + i] = n
HW.update({0x2180: "WMDATA", 0x2181: "WMADDL", 0x2182: "WMADDM", 0x2183: "WMADDH",
           0x4016: "JOYSER0", 0x4017: "JOYSER1"})
_cpu = ("NMITIMEN WRIO WRMPYA WRMPYB WRDIVL WRDIVH WRDIVB HTIMEL HTIMEH VTIMEL VTIMEH "
        "MDMAEN HDMAEN MEMSEL").split()
for i, n in enumerate(_cpu):
    HW[0x4200 + i] = n
for i, n in enumerate("RDNMI TIMEUP HVBJOY RDIO RDDIVL RDDIVH RDMPYL RDMPYH JOY1L JOY1H "
                      "JOY2L JOY2H JOY3L JOY3H JOY4L JOY4H".split()):
    HW[0x4210 + i] = n
for ch in range(8):
    for i, n in enumerate("DMAP BBAD A1TL A1TH A1B DASL DASH DASB A2AL A2AH NTRL".split()):
        HW[0x4300 + ch * 0x10 + i] = f"{n}{ch}"


def hw_name(addr):
    return HW.get(addr)


# ----------------------------------------------------------- helpers
def rom_to_cpu(off):
    return off // 0x8000, 0x8000 + off % 0x8000


def cpu_to_rom(bank, addr):
    """LoROM: banks 00-3F / 80-BF, addresses 8000-FFFF -> ROM offset."""
    if addr < 0x8000:
        return None
    b = bank & 0x7F
    if b >= 0x40:
        return None
    return b * 0x8000 + (addr - 0x8000)


def main():
    rom_path, cdl_path, out_dir = sys.argv[1:4]
    rom = open(rom_path, "rb").read()
    if len(rom) % 1024 == 512:
        rom = rom[512:]
    cdl = open(cdl_path, "rb").read()
    if cdl[:5] == b"CDLv2":
        cdl = cdl[9:]
    assert len(cdl) == len(rom), (len(cdl), len(rom))
    N = len(rom)
    os.makedirs(out_dir, exist_ok=True)

    # ------------------------------------------------ pass 1: decode code
    insns = {}                       # rom offset -> dict
    partial = []                     # instructions whose bytes aren't all flagged code
    overlap = []                     # a jump target / sub entry sits inside an instruction
    i = 0
    while i < N:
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
        if i + size > N:
            i += 1
            continue
        if not all(cdl[j] & F_CODE for j in range(i, i + size)):
            partial.append(i)
        for j in range(i + 1, i + size):
            if cdl[j] & (F_JUMPTGT | F_SUBENTRY) and cdl[j] & F_CODE:
                overlap.append((i, j))
        insns[i] = dict(off=i, op=rom[i], mn=mn, mode=mode, size=size, flags=f,
                        raw=rom[i:i + size])
        i += size

    # ------------------------------------------- pass 2: resolve targets
    def operand_value(ins):
        r = ins["raw"]
        if ins["size"] == 2:
            return r[1]
        if ins["size"] == 3:
            return r[1] | (r[2] << 8)
        return r[1] | (r[2] << 8) | (r[3] << 16)

    calls = collections.defaultdict(list)     # target rom off -> [caller rom offs]
    jumps = collections.defaultdict(list)
    sub_targets, loc_targets = set(), set()
    indirect = []                              # indirect jumps/calls (jump tables)
    unresolved = []
    direct_total = direct_ok = 0
    miss = []

    for off, ins in insns.items():
        mn, mode = ins["mn"], ins["mode"]
        bank, addr = rom_to_cpu(off)
        pc = addr
        tgt = None
        kind = None
        if mode == "rel":
            d = ins["raw"][1]
            d = d - 256 if d > 127 else d
            tgt = (bank, (pc + 2 + d) & 0xFFFF)
            kind = "loc"
        elif mode == "rel16" and mn == "BRL":
            v = operand_value(ins)
            v = v - 65536 if v > 32767 else v
            tgt = (bank, (pc + 3 + v) & 0xFFFF)
            kind = "loc"
        elif mn in ("JSR", "JMP") and mode == "abs":
            tgt = (bank, operand_value(ins))
            kind = "sub" if mn == "JSR" else "loc"
        elif mn in ("JSL", "JML") and mode == "long":
            v = operand_value(ins)
            tgt = ((v >> 16) & 0xFF, v & 0xFFFF)
            kind = "sub" if mn == "JSL" else "loc"
        elif mode in ("absind", "absindx", "absindl"):
            indirect.append(off)
        if tgt is not None:
            ro = cpu_to_rom(*tgt)
            ins["tgt"] = tgt
            ins["tgt_off"] = ro
            direct_total += 1
            if ro is not None and ro < N:
                if cdl[ro] & F_CODE:
                    direct_ok += 1
                else:
                    miss.append((ro, off))
                if kind == "sub":
                    sub_targets.add(ro)
                    calls[ro].append(off)
                else:
                    loc_targets.add(ro)
                    jumps[ro].append(off)
            else:
                unresolved.append(off)

    for k in range(N):
        if cdl[k] & F_CODE:
            if cdl[k] & F_SUBENTRY:
                sub_targets.add(k)
            elif cdl[k] & F_JUMPTGT:
                loc_targets.add(k)

    VEC = {}
    for nm, o in [("reset", 0x7FFC), ("nmi", 0x7FEA), ("irq", 0x7FEE)]:
        VEC[cpu_to_rom(0, rom[o] | (rom[o + 1] << 8))] = nm

    def label_for(ro):
        if ro in VEC and ro in insns:
            b, a = rom_to_cpu(ro)
            return f"{VEC[ro]}_handler_{b:02X}{a:04X}"
        if ro in insns:
            b, a = rom_to_cpu(ro)
            if ro in sub_targets:
                return f"sub_{b:02X}{a:04X}"
            if ro in loc_targets:
                return f"loc_{b:02X}{a:04X}"
        return None

    # ---------------------------------------------------- formatting
    def fmt_operand(ins):
        mode, mn, r = ins["mode"], ins["mn"], ins["raw"]
        v = operand_value(ins) if ins["size"] > 1 else 0
        comment = ""
        if mode in ("imp",):
            return "", ""
        if mode == "acc":
            return "A", ""
        if mode == "imm8" or mode == "sig":
            return f"#${v:02X}", ""
        if mode in ("immM", "immX"):
            return (f"#${v:02X}" if ins["size"] == 2 else f"#${v:04X}"), ""
        if mode == "dp":
            return f"${v:02X}", ""
        if mode == "dpx":
            return f"${v:02X},X", ""
        if mode == "dpy":
            return f"${v:02X},Y", ""
        if mode == "ind":
            return f"(${v:02X})", ""
        if mode == "indx":
            return f"(${v:02X},X)", ""
        if mode == "indy":
            return f"(${v:02X}),Y", ""
        if mode == "indl":
            return f"[${v:02X}]", ""
        if mode == "indly":
            return f"[${v:02X}],Y", ""
        if mode == "sr":
            return f"${v:02X},S", ""
        if mode == "sriy":
            return f"(${v:02X},S),Y", ""
        if mode == "blk":
            return f"${r[2]:02X},${r[1]:02X}", "dest bank, src bank"
        if mode in ("rel", "rel16"):
            if "tgt" not in ins:        # e.g. PER: no resolved target
                return f"${v:04X}", "relative address"
            b, a = ins["tgt"]
            ro = ins["tgt_off"]
            lab = label_for(ro) if ro is not None else None
            return (lab or f"${b:02X}:{a:04X}"), ""
        if mode in ("abs", "absx", "absy"):
            suffix = {"abs": "", "absx": ",X", "absy": ",Y"}[mode]
            if mn in ("JSR", "JMP"):
                b, a = ins["tgt"]
                ro = ins["tgt_off"]
                lab = label_for(ro) if ro is not None else None
                return (lab or f"${a:04X}"), ""
            name = hw_name(v)
            if name:
                comment = name
            return f"${v:04X}{suffix}", comment
        if mode in ("long", "longx"):
            suffix = ",X" if mode == "longx" else ""
            if mn in ("JSL", "JML"):
                b, a = ins["tgt"]
                ro = ins["tgt_off"]
                lab = label_for(ro) if ro is not None else None
                return (lab or f"${b:02X}:{a:04X}"), ""
            bank = (v >> 16) & 0xFF
            a = v & 0xFFFF
            if bank & 0x7F == 0:
                name = hw_name(a)
                if name:
                    comment = name
            return f"${v:06X}{suffix}", comment
        if mode == "absind":
            return f"(${v:04X})", "indirect jump - table"
        if mode == "absindx":
            return f"(${v:04X},X)", "indirect jump/call via table"
        if mode == "absindl":
            return f"[${v:04X}]", "indirect long jump"
        return f"?{mode}", ""

    # ------------------------------------------------- which banks to emit
    code_banks = sorted({off // 0x8000 for off in insns})
    hw_usage = collections.Counter()
    linecount = {}
    for bank in code_banks:
        lines = []
        s, e = bank * 0x8000, (bank + 1) * 0x8000
        lines.append(f"; ===== Axelay (USA) - LoROM bank ${bank:02X} ($%02X:8000-FFFF) =====" % bank)
        lines.append("; Generated from ROM + Mesen2 CDL. Format:  bank:addr  raw bytes   instruction   ; comment")
        lines.append("; DATA = bytes the game read as data.  UNLOGGED = never touched in your playthroughs.")
        lines.append("")
        k = s
        while k < e:
            if k in insns:
                ins = insns[k]
                b, a = rom_to_cpu(k)
                lab = label_for(k)
                if lab:
                    lines.append("")
                    if k in sub_targets:
                        cs = calls.get(k, [])
                        who = ", ".join("%02X:%04X" % rom_to_cpu(c) for c in cs[:6])
                        lines.append(f"; ---- subroutine, called from {len(cs)} place(s)" + (f": {who}" if cs else " (entry flagged by CDL)"))
                    elif k in loc_targets:
                        pass
                    lines.append(f"{lab}:")
                op, cm = fmt_operand(ins)
                if cm and cm.isupper() or (cm and cm[0].isalpha() and cm.split()[0].isupper() and "indirect" not in cm):
                    hw_usage[cm.split()[0]] += 1
                rawhex = " ".join(f"{x:02X}" for x in ins["raw"])
                body = f"{ins['mn']} {op}".rstrip()
                line = f"  {b:02X}:{a:04X}  {rawhex:<11} {body:<26}"
                if cm:
                    line += f"; {cm}"
                lines.append(line.rstrip())
                k += ins["size"]
            else:
                f = cdl[k]
                cls = "DATA" if (f & F_DATA) else "UNLOGGED"
                m = k
                while m < e and m not in insns and (("DATA" if (cdl[m] & F_DATA) else "UNLOGGED") == cls) and not (cdl[m] & F_CODE):
                    m += 1
                if m == k:       # a code-flagged byte we couldn't decode as an instruction start
                    m = k + 1
                    cls = "CODE-FLAGGED (mid-instruction)"
                b0, a0 = rom_to_cpu(k)
                b1, a1 = rom_to_cpu(m - 1)
                chunk = rom[k:m]
                tag = ""
                if len(set(chunk)) == 1 and len(chunk) >= 16:
                    tag = f"  [all ${chunk[0]:02X} - padding?]"
                lines.append("")
                lines.append(f"; ---- {cls} {b0:02X}:{a0:04X}-{b1:02X}:{a1:04X} ({m - k} bytes){tag}")
                for p in range(k, m, 16):
                    part = rom[p:min(p + 16, m)]
                    pb, pa = rom_to_cpu(p)
                    lines.append(f"  {pb:02X}:{pa:04X}  .db " + ",".join(f"${x:02X}" for x in part))
                k = m
        path = os.path.join(out_dir, f"bank_{bank:02X}.asm")
        open(path, "w").write("\n".join(lines) + "\n")
        linecount[bank] = len(lines)

    # ----------------------------------------------------- reports
    def addr_s(ro):
        return "%02X:%04X" % rom_to_cpu(ro)

    # approx subroutine length: bytes until first RTS/RTL/RTI in linear order
    def approx_len(start):
        k, n = start, 0
        while k in insns and n < 4000:
            ins = insns[k]
            n += ins["size"]
            k += ins["size"]
            if ins["mn"] in ("RTS", "RTL", "RTI"):
                return n
        return None

    rep = []
    rep.append("AXELAY DISASSEMBLY - OVERVIEW")
    rep.append("=" * 60)
    rep.append(f"ROM bytes: {N}   instructions decoded: {len(insns)}")
    rep.append(f"Code banks emitted: " + ", ".join(f"${b:02X}" for b in code_banks))
    rep.append(f"Subroutines (JSR/JSL targets or CDL entry points): {len(sub_targets)}")
    rep.append(f"Direct jump/call/branch targets checked: {direct_total}; landed on logged code: {direct_ok} "
               f"({100 * direct_ok / max(1, direct_total):.2f}%)")
    rep.append(f"Instructions whose bytes weren't all flagged as code: {len(partial)}")
    rep.append(f"Jump targets that sit inside another instruction: {len(overlap)}")
    rep.append(f"Direct targets outside mapped ROM: {len(unresolved)}")
    rep.append(f"Indirect jumps/calls (jump tables to investigate): {len(indirect)}")
    rep.append("")

    rep.append("VECTORS")
    rep.append("-" * 60)
    hdr = 0x7FC0
    for nm, o in [("RESET (emu)", 0x7FFC), ("NMI (native)", 0x7FEA), ("IRQ (native)", 0x7FEE)]:
        v = rom[o] | (rom[o + 1] << 8)
        ro = cpu_to_rom(0, v)
        rep.append(f"  {nm:<14} $00:{v:04X}   {label_for(ro) if ro is not None else ''}")
    rep.append("")

    rep.append("MOST-CALLED SUBROUTINES (likely helper/utility routines)")
    rep.append("-" * 60)
    top = sorted(calls.items(), key=lambda kv: -len(kv[1]))[:40]
    for ro, cs in top:
        L = approx_len(ro)
        rep.append(f"  {addr_s(ro)}  {label_for(ro) or '':<14} called {len(cs):>3}x   approx {L if L else '?'} bytes")
    rep.append("")

    rep.append("HARDWARE REGISTER USAGE (how many instructions touch each)")
    rep.append("-" * 60)
    for nm, c in hw_usage.most_common(50):
        rep.append(f"  {nm:<12} {c}")
    rep.append("")

    rep.append("TARGETS OF CODE THAT NEVER RAN (places the game CAN go but your playthroughs didn't)")
    rep.append("-" * 60)
    seen = {}
    for ro, src in miss:
        seen.setdefault(ro, []).append(src)
    for ro in sorted(seen):
        rep.append(f"  {addr_s(ro)} <- from " + ", ".join(addr_s(x) for x in seen[ro][:4]))
    rep.append("")

    rep.append("INDIRECT JUMPS / CALLS (jump-table dispatchers - important for the recompiler)")
    rep.append("-" * 60)
    for o in indirect:
        ins = insns[o]
        op, cm = fmt_operand(ins)
        rep.append(f"  {addr_s(o)}  {ins['mn']} {op}")
    rep.append("")

    if partial:
        rep.append("PARTIAL-DECODE INSTRUCTIONS (first 40)")
        for o in partial[:40]:
            rep.append(f"  {addr_s(o)}")
    if overlap:
        rep.append("")
        rep.append("TARGETS INSIDE INSTRUCTIONS (first 40)")
        for o, j in overlap[:40]:
            rep.append(f"  insn {addr_s(o)} contains target {addr_s(j)}")
    open(os.path.join(out_dir, "00_overview.txt"), "w").write("\n".join(rep) + "\n")

    # full subroutine index
    idx = ["ADDRESS   LABEL          CALLERS  APPROX_BYTES"]
    for ro in sorted(sub_targets):
        if ro in insns:
            L = approx_len(ro)
            idx.append(f"{addr_s(ro)}  {label_for(ro):<14} {len(calls.get(ro, [])):>6}   {L if L else '?'}")
    open(os.path.join(out_dir, "01_subroutine_index.txt"), "w").write("\n".join(idx) + "\n")

    print("\n".join(rep[:12]))
    print("lines per bank:", linecount)


if __name__ == "__main__":
    main()
