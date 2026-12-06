/* hw.c - glue between the recompiled CPU and LakeSnes' hardware. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* LakeSnes has its own type called Cpu; keep it out of the way of ours. */
#define Cpu LakeCpu
#include "snes.h"
#include "dma.h"
#include "ppu.h"
#include "apu.h"
#undef Cpu

#include "hw.h"
#include "cycle_tab.h"

static double g_mc_per_cycle = 8.0;   /* master clocks per CPU cycle (8 for slow ROM/RAM, 6 for internal) */
static double g_acc;

int g_hw_active;
unsigned g_hw_frames;
uint32_t g_last_pc;
static uint8_t g_cov[0x100000];   /* which ROM bytes were run as instructions */
void (*g_frame_cb)(Cpu *c);

static Snes *g_snes;
static int g_nmi_depth, g_int_count;
unsigned long g_instr_nmi, g_instr_main, g_instr_irq;
static int g_irq_depth;
unsigned long g_nmi_runs, g_nmi_lines_total, g_nmi_lines_max, g_nmi_over_vblank, g_nmi_nested;
unsigned short g_nmi_dur[200000]; unsigned long g_nmi_dur_n;
static unsigned g_last_frames;

/* debugging aids: which low-RAM bytes the game ever touches, and who wrote each one last */
uint8_t g_ram_touched[0x2000];
uint32_t g_ram_lastw[0x2000];
static inline int low_ram_index(uint32_t a) {
    uint8_t b = (uint8_t)(a >> 16); uint16_t o = (uint16_t)a;
    if ((b == 0x7E || (b & 0x7F) < 0x40) && o < 0x2000) return o;
    return -1;
}
uint8_t g_capture_w[0x2000]; int g_capture;
int g_fire_owner; unsigned g_shots_made[3]; unsigned g_slot_use[3][24];
int g_stage; unsigned g_stage_acc[24][8][2]; unsigned char g_stage_lo[24][0x1000]; unsigned char g_stage_ship[24][24];
static int region_of(int i) {
    if (i >= 0x1000 && i < 0x1018) return 0;
    if (i >= 0x1018 && i < 0x1078) return 1;
    if (i >= 0x1078 && i < 0x12B8) return 2;
    if (i >= 0x12B8 && i < 0x15B8) return 3;
    if (i >= 0x15B8 && i < 0x1858) return 4;
    if (i >= 0x0300 && i < 0x0400) return 5;
    if (i >= 0x0E70 && i < 0x0E80) return 6;
    return -1;
}
void hw_stage_report(void) {
    static const char *nm[] = {"-","02B8DC input","00ADD8","00E8C9","00C8DE camera","02ACFF","02C4C8","00BB1A ship","028E6C weapons","0298E9","02BE58","02BE8F","00E426","00E2D5","00E3A9","00E62F","00E278","00E360","00E563","028F95","02ADF8","02B7F0"};
    fprintf(stderr, "%-16s %-9s %-9s %-9s %-9s %-9s %-9s %-9s   (r=read w=write)\n", "routine", "ship", "slots0-3", "shots", "$12B8..", "enemies", "$03xx", "$0E7x");
    for (int s = 1; s < 22; s++) { fprintf(stderr, "%-16s", nm[s]);
        for (int r = 0; r < 7; r++) fprintf(stderr, " %c%-3u %c%-3u", g_stage_acc[s][r][0] ? 'r' : '.', g_stage_acc[s][r][0] > 999 ? 999 : g_stage_acc[s][r][0], g_stage_acc[s][r][1] ? 'w' : '.', g_stage_acc[s][r][1] > 999 ? 999 : g_stage_acc[s][r][1]);
        fprintf(stderr, "\n"); }
    for (int s = 1; s < 22; s++) { fprintf(stderr, "%s ship record offsets (r/w):", nm[s]);
        for (int a = 0; a < 24; a++) if (g_stage_ship[s][a]) fprintf(stderr, " +%02X%s%s", a, (g_stage_ship[s][a]&1)?"r":"", (g_stage_ship[s][a]&2)?"w":"");
        fprintf(stderr, "\n"); }
    for (int s = 1; s < 22; s++) { fprintf(stderr, "%s low RAM written:", nm[s]);
        for (int a = 0; a < 0x1000; a++) if ((g_stage_lo[s][a] & 2) && !(a >= 0x60 && a < 0xC0) && !(a >= 0x100 && a < 0x130)) fprintf(stderr, " %03X", a);
        fprintf(stderr, "\n"); }
}
static struct { uint32_t pc; unsigned n, sw; } g_posrd[256]; static int g_nposrd;
void hw_posread_report(void) {
    fprintf(stderr, "code that reads the ship position ($1006-$1009), by count:\n");
    for (int i = 0; i < g_nposrd; i++) for (int j = i+1; j < g_nposrd; j++)
        if (g_posrd[j].n > g_posrd[i].n) { typeof(g_posrd[0]) t = g_posrd[i]; g_posrd[i] = g_posrd[j]; g_posrd[j] = t; }
    for (int i = 0; i < g_nposrd; i++) fprintf(stderr, "  %06X  %u reads  (%u inside an enemy turn)\n", g_posrd[i].pc, g_posrd[i].n, g_posrd[i].sw);
}
uint8_t hw_bus_read(uint32_t a) { int i = low_ram_index(a); if (i >= 0) g_ram_touched[i] |= 1;
    if (g_stage && i >= 0) { int r = region_of(i); if (r >= 0) g_stage_acc[g_stage][r][0]++; if (i < 0x1000) g_stage_lo[g_stage][i] |= 1; if (i >= 0x1000 && i < 0x1018) g_stage_ship[g_stage][i-0x1000] |= 1; }
    if (i >= 0x1006 && i <= 0x1009) { static int on = -1; if (on < 0) on = getenv("POSRD") ? 1 : 0;
        if (on) { int k; for (k = 0; k < g_nposrd; k++) if (g_posrd[k].pc == g_last_pc) break;
                  if (k == g_nposrd && g_nposrd < 256) { g_posrd[k].pc = g_last_pc; g_nposrd++; }
                  if (k < 256) { g_posrd[k].n++; extern int coop_aim_in_turn(void); if (coop_aim_in_turn()) g_posrd[k].sw++; } } }
    return snes_read(g_snes, a); }
static void dma_log(uint8_t mask) {
    static int on = -1; if (on < 0) on = getenv("DMALOG") ? atoi(getenv("DMALOG")) : 0;
    if (!on || g_hw_frames < (unsigned)on || g_hw_frames > (unsigned)on + (getenv("DMALOGN") ? (unsigned)atoi(getenv("DMALOGN")) : 3u)) return;
    for (int ch = 0; ch < 8; ch++) if (mask & (1 << ch)) {
        unsigned b = 0x4300 + ch * 16;
        unsigned src = snes_read(g_snes, b+2) | (snes_read(g_snes, b+3) << 8) | (snes_read(g_snes, b+4) << 16);
        unsigned len = snes_read(g_snes, b+5) | (snes_read(g_snes, b+6) << 8);
        unsigned dst = snes_read(g_snes, b+1);
        fprintf(stderr, "  f%u DMA ch%d: src %06X len %04X -> $21%02X  vram ptr %04X  (code %06X)\n", g_hw_frames, ch, src, len, dst, g_snes->ppu->vramPointer, g_last_pc);
    }
}
void hw_bus_write(uint32_t a, uint8_t v) { int i = low_ram_index(a);
    if ((a & 0xFFFF) == 0x420B && ((a >> 16) & 0x7F) < 0x40) { dma_log(v);
        /* the sprite list ($7E:1A00) going to the video chip ($2104): tell the co-op code */
        if ((v & 1) && snes_read(g_snes, 0x4301) == 0x04 && snes_read(g_snes, 0x4302) == 0x00
            && snes_read(g_snes, 0x4303) == 0x1A && snes_read(g_snes, 0x4304) == 0x7E) { extern void coop_on_oam_upload(void); coop_on_oam_upload(); } }
    if (g_stage && i >= 0) { int r = region_of(i); if (r >= 0) g_stage_acc[g_stage][r][1]++; if (i < 0x1000) g_stage_lo[g_stage][i] |= 2; if (i >= 0x1000 && i < 0x1018) g_stage_ship[g_stage][i-0x1000] |= 2; }
 if (i >= 0) { g_ram_touched[i] |= 2; g_ram_lastw[i] = g_last_pc; if (g_capture) g_capture_w[i] = 1;
      if (v && i >= 0x1078 && i < 0x12B8 && (i - 0x1018) % 24 == 0 && g_snes->ram[i] == 0 && g_snes->ram[i+1] == 0) { extern int coop_ctx(void); g_shots_made[coop_ctx()]++; } } snes_write(g_snes, a, v); }

int hw_init(const uint8_t *rom, size_t len) {
    if (getenv("AXELAY_MC_PER_CYCLE")) g_mc_per_cycle = atof(getenv("AXELAY_MC_PER_CYCLE"));
    g_snes = snes_init();
    if (!g_snes) return 0;
    if (!snes_loadRom(g_snes, rom, (int)len)) return 0;
    snes_setPixelFormat(g_snes, pixelFormatRGBX);
    snes_reset(g_snes, 1);
    g_hw_active = 1;
    g_last_frames = g_snes->frames;
    return 1;
}

void hw_start_cpu(Cpu *c) {
    memset(c, 0, sizeof *c);
    c->e = 1;
    c->S = 0x01FF;
    c->P = 0x34;
}

static void catch_up_apu(void) {
    int want = (int)g_snes->apuCatchupCycles;
    int ran = apu_runCycles(g_snes->apu, want);
    g_snes->apuCatchupCycles -= (double)ran;
}

static void interrupt_to(Cpu *c, uint32_t target) {
    Cpu saved = *c;
    push8(c, c->PB);
    push16(c, 0);
    push8(c, c->P);
    c->P |= FLG_I;
    c->P &= (uint8_t)~FLG_D;
    g_int_count++;
    call_addr(c, target);
    g_unwind = 0;
    *c = saved;
}

void hw_tick(Cpu *c, int cycles) {
    dma_handleDma(g_snes->dma, cycles);
    snes_runCycles(g_snes, cycles);

    struct LakeCpu *lc = g_snes->cpu;          /* LakeSnes' own interrupt lines */
    if (lc->nmiWanted && g_nmi_depth < 3) {
        lc->nmiWanted = 0;
        {
            unsigned f0 = g_snes->frames; unsigned v0 = g_snes->vPos;
            if (g_nmi_depth > 0) g_nmi_nested++;
            g_nmi_depth++;
            interrupt_to(c, 0x008DAE);
            g_nmi_depth--;
            if (g_nmi_depth == 0) {
                unsigned long lines = (unsigned long)(g_snes->frames - f0) * 262 + g_snes->vPos - v0;
                g_nmi_runs++; g_nmi_lines_total += lines;
                if (g_nmi_dur_n < 200000) g_nmi_dur[g_nmi_dur_n++] = lines > 65535 ? 65535 : (unsigned short)lines;
                if (lines > g_nmi_lines_max) g_nmi_lines_max = lines;
                if (lines > 37) g_nmi_over_vblank++;     /* vblank is about 37 lines long */
            }
        }
    } else if (lc->irqWanted && !(c->P & FLG_I)) {
        g_irq_depth++;
        interrupt_to(c, 0x008E20);
        g_irq_depth--;
    }

    if (g_snes->frames != g_last_frames) {
        g_last_frames = g_snes->frames;
        g_hw_frames++;
        catch_up_apu();
        if (g_frame_cb) g_frame_cb(c);
    }
}

static int peek_state(void) { return g_snes->ram[0x32]; }
/* Set while player 2's turn runs: its work costs no emulated time. The original game already
 * uses most of a frame for one player; charging a second player's work would make the game run
 * in slow motion. It also means no interrupt can arrive while player 2's data is swapped in. */
int g_hw_free_time;
static void spend(Cpu *c, double cpu_cycles) {
    if (g_hw_free_time) return;
    g_acc += cpu_cycles * ((g_mc_per_cycle != 8.0 && peek_state() != 6) ? 8.0 : g_mc_per_cycle);
    int run = ((int)g_acc) & ~1;           /* the hardware advances in even master clocks */
    if (run > 0) { g_acc -= run; hw_tick(c, run); }
}

void hw_set_cpu_speed(double speed) { if (speed >= 0.25 && speed <= 16.0) g_mc_per_cycle = 8.0 / speed; }

void hw_add_cycles(Cpu *c, int n) { if (g_hw_active) spend(c, n); }

void trace_hook(Cpu *c, uint32_t addr24, uint8_t opcode) {
    g_last_pc = addr24;
    { static int dbg=-1, n=0; if(dbg<0) dbg = getenv("EMITDBG")?atoi(getenv("EMITDBG")):0;
      if (dbg && (addr24==0x02AFD4) && n<60 && g_hw_frames>1400) { n++; if (c->X==0x1000) { char w[200]; shadow_describe(w,sizeof w); fprintf(stderr,"emit f=%u X=%04X Y=%04X %s\n", g_hw_frames, c->X, c->Y, w); } } }
    if (g_irq_depth) g_instr_irq++; else if (g_nmi_depth) g_instr_nmi++; else g_instr_main++;
    {
        uint32_t o = ((addr24 >> 16) & 0x1F) * 0x8000u + ((addr24 & 0xFFFF) - 0x8000u);
        if ((addr24 & 0xFFFF) >= 0x8000 && o < sizeof g_cov) g_cov[o] = 1;
    }
    if (!g_hw_active) return;
    int cyc = g_cyc_base[opcode];
    if (!(c->P & FLG_M)) cyc += g_cyc_addm[opcode];
    if (!(c->P & FLG_X)) cyc += g_cyc_addx[opcode];
    spend(c, cyc);
}

void hw_wai(Cpu *c) {
    if (!g_hw_active) return;
    int start = g_int_count;
    for (int i = 0; i < 2000000 && g_int_count == start; i++) hw_tick(c, 16);
}

void hw_get_pixels(uint8_t *rgba) { extern void coop_draw_overlay(uint8_t *); snes_setPixels(g_snes, rgba); coop_draw_overlay(rgba); }
uint16_t hw_cgram(int i) { return g_snes->ppu->cgram[i & 0xFF]; }
uint16_t hw_bg_tile_base(int layer) { return g_snes->ppu->bgLayer[layer & 3].tileAdr; }
int hw_brightness(void) { return g_snes->ppu->brightness; }
void hw_get_samples(int16_t *stereo, int n) { snes_setSamples(g_snes, stereo, n); }
void hw_set_button(int player, int button, int pressed) { snes_setButtonState(g_snes, player, button, pressed != 0); }
uint8_t hw_peek_wram(uint32_t o) { return g_snes->ram[o & 0x1FFFF]; }
uint8_t hw_bus_peek(uint32_t a) { return snes_read(g_snes, a); }
void hw_poke_wram(uint32_t o, uint8_t v) { g_snes->ram[o & 0x1FFFF] = v; }

void hw_dump_coverage(const char *path) {
    FILE *f = fopen(path, "wb");
    if (f) { fwrite(g_cov, 1, sizeof g_cov, f); fclose(f); }
}

void hw_dump_state(const char *path) {
    FILE *o = fopen(path, "wb");
    if (!o) return;
    fwrite(g_snes->ram, 1, 0x20000, o);
    fwrite(g_snes->ppu->vram, 2, 0x8000, o);
    fwrite(g_snes->ppu->cgram, 2, 0x100, o);
    fwrite(g_snes->ppu->oam, 2, 0x100, o);
    fwrite(g_snes->ppu->highOam, 1, 0x20, o);
    fclose(o);
}

void hw_vram_map(void) {
    Ppu *p = g_snes->ppu;
    printf("OBJ tile base 1: %04X  base 2: %04X\n", p->objTileAdr1, p->objTileAdr2);
    for (int l = 0; l < 4; l++) printf("BG%d tilemap %04X  tiles %04X\n", l+1, p->bgLayer[l].tilemapAdr, p->bgLayer[l].tileAdr);
    printf("VRAM use, non-zero words per 0x100-word block:\n");
    for (int b = 0; b < 0x80; b++) { int n = 0; for (int i = 0; i < 0x100; i++) if (p->vram[b*0x100+i]) n++;
        printf("%s%04X:%3d", (b % 8) ? "  " : "\n  ", b*0x100, n); }
    printf("\n");
}

void hw_vram_hash(void) {          /* test aid: checksum of each 0x400-word block of video memory and of each palette row */
    Ppu *p = g_snes->ppu;
    printf("VRAMHASH:");
    for (int b = 0; b < 0x20; b++) { unsigned h = 0; for (int i = 0; i < 0x400; i++) h = h * 31 + p->vram[b * 0x400 + i]; printf(" %04X:%08X", b * 0x400, h); }
    printf("\nPALROWS:");
    for (int r = 8; r < 16; r++) { unsigned h = 0; for (int i = 0; i < 16; i++) h = h * 31 + p->cgram[r * 16 + i]; printf(" %d:%08X", r, h); }
    printf("\n");
}
uint16_t hw_vram_word(uint16_t a) { return g_snes->ppu->vram[a & 0x7FFF]; }
void hw_vram_poke(uint16_t a, uint16_t v) { g_snes->ppu->vram[a & 0x7FFF] = v; }

/* test aid: one line with the video chip's layer, window and colour-math settings */
void hw_ppu_report(unsigned f) {
    Ppu *p = g_snes->ppu;
    fprintf(stderr, "ppu f%u: mode%d bg3[map %04X hs %u vs %u main %d win %d] win1 %d-%d clip %d math %d%d%d%d%d%d wl3[w1 %d w2 %d inv %d %d] brightness %d\n", f, p->mode,
        p->bgLayer[2].tilemapAdr, p->bgLayer[2].hScroll, p->bgLayer[2].vScroll, p->layer[2].mainScreenEnabled, p->layer[2].mainScreenWindowed,
        p->window1left, p->window1right, p->clipMode, p->mathEnabled[0], p->mathEnabled[1], p->mathEnabled[2], p->mathEnabled[3], p->mathEnabled[4], p->mathEnabled[5],
        p->windowLayer[2].window1enabled, p->windowLayer[2].window2enabled, p->windowLayer[2].window1inversed, p->windowLayer[2].window2inversed, p->brightness);
}
