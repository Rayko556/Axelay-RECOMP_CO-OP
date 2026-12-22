/* play.c - run the recompiled game on LakeSnes hardware without a window.
 *
 * Saves frames you ask for as raw RGBA files and writes the audio to a WAV,
 * with a scripted controller. This is how video and sound get checked on a
 * machine with no screen.
 *
 *   play rom.sfc max_frames [frame_to_save ...]
 */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hw.h"
#include "coop.h"
#include "ach.h"

static jmp_buf g_stop;
static const char *g_reason = "frame limit reached";
static unsigned g_max_frames = 600;
static unsigned g_save[32], g_nsave;
static uint8_t g_pixels[512 * 480 * 4];
static int16_t *g_audio;
static size_t g_audio_n;
#define AUDIO_FRAMES 1500
#define SAMPLES_PER_FRAME 534

static void on_trap(uint32_t addr, const char *what) {
    static char buf[320];
    { char w[160]; shadow_describe(w, sizeof w); snprintf(buf, sizeof buf, "%s at %02X:%04X (last instruction run: %06X; %s)", what, (unsigned)(addr >> 16), (unsigned)(addr & 0xFFFF), (unsigned)g_last_pc, w); }
    g_reason = buf;
    longjmp(g_stop, 2);
}

static void shot_report(void) { extern unsigned g_shots_made[3];
    fprintf(stderr, "shots created: P1 %u  P2 %u\n", g_shots_made[1], g_shots_made[2]);
    { unsigned long r, a; coop_health_stats(&r, &a); fprintf(stderr, "enemy damage: raw %lu, applied %lu\n", r, a); }
    fprintf(stderr, "enemy AI turns: %u, aimed at player 2: %u, leaks %u\n", g_coop_aim_swaps, g_coop_aim_p2, g_coop_aim_leaks); }
static void script(unsigned f) {
    unsigned k = f % 100;
    int playing = hw_peek_wram(0x32) == 6;
    /* menus: tap Start / buttons to get through the title screen, options and weapon select */
    if (getenv("NOMENU") && f >= (getenv("MENUUNTIL") ? (unsigned)atoi(getenv("MENUUNTIL")) : 0u) && f < (getenv("AUTOAFTER") ? (unsigned)atoi(getenv("AUTOAFTER")) : 0xFFFFFFFFu)) {                /* test aid: no automatic menu taps; TAP=<frame> taps TAPBTN (default down) */
        unsigned t = getenv("TAP") ? (unsigned)atoi(getenv("TAP")) : 0xFFFFFFFFu;
        int b = getenv("TAPBTN") ? atoi(getenv("TAPBTN")) : BTN_DOWN;
        hw_set_button(1, b, f >= t && f < t + 4);
        if (getenv("TAPS")) {                /* TAPS="frame:button,frame:button,..." (button numbers as in hw.h: Start=3 Up=4 Down=5) */
            int down[16] = {0}; char *l = strdup(getenv("TAPS")), *sv = NULL;
            for (char *tok = strtok_r(l, ",", &sv); tok; tok = strtok_r(NULL, ",", &sv)) {
                unsigned tf = (unsigned)atoi(tok); char *colon = strchr(tok, ':'); if (!colon) continue;
                int bt = atoi(colon + 1) & 15; if (f >= tf && f < tf + 4) down[bt] = 1;
            }
            for (int bt = 0; bt < 12; bt++) hw_set_button(1, bt, down[bt]);
            free(l);
        }
        if (getenv("TAPS2")) {               /* same format, for the second pad */
            int down[16] = {0}; char *l = strdup(getenv("TAPS2")), *sv = NULL;
            for (char *tok = strtok_r(l, ",", &sv); tok; tok = strtok_r(NULL, ",", &sv)) {
                unsigned tf = (unsigned)atoi(tok); char *colon = strchr(tok, ':'); if (!colon) continue;
                int bt = atoi(colon + 1) & 15; if (f >= tf && f < tf + 4) down[bt] = 1;
            }
            for (int bt = 0; bt < 12; bt++) hw_set_button(2, bt, down[bt]);
            free(l);
        }
        return;
    }
    hw_set_button(1, BTN_START, !playing && k >= 50 && k < 54);
    hw_set_button(1, BTN_B, !playing && k >= 75 && k < 79);
    hw_set_button(1, BTN_A, !playing && k >= 85 && k < 89);
    if (f > 900) {                         /* past the menus: fly around and hold both fire buttons */
        int idle1 = getenv("P1IDLE") != NULL, right1 = getenv("P1RIGHT") && f > (unsigned)atoi(getenv("P1RIGHT"));
        hw_set_button(1, BTN_RIGHT, right1 || (!idle1 && (f / 60) % 2));
        hw_set_button(1, BTN_LEFT, !right1 && !idle1 && !((f / 60) % 2));
        hw_set_button(1, BTN_UP, !idle1 && (f / 90) % 2);
        hw_set_button(1, BTN_DOWN, !idle1 && !((f / 90) % 2));
        if (playing) { hw_set_button(1, BTN_A, !idle1); hw_set_button(1, BTN_X, !idle1); }   /* SNES B and A */
        int idle2 = getenv("P2IDLE") != NULL, right2 = getenv("P2RIGHT") && f > (unsigned)atoi(getenv("P2RIGHT"));
        hw_set_button(2, BTN_RIGHT, right2 || (!idle2 && (f / 45) % 2));
        hw_set_button(2, BTN_LEFT, !right2 && !idle2 && !((f / 45) % 2));
        hw_set_button(2, BTN_UP, !idle2 && (f / 70) % 2);
        hw_set_button(2, BTN_DOWN, !idle2 && !((f / 70) % 2));
        hw_set_button(2, BTN_A, !idle2); hw_set_button(2, BTN_X, !idle2);
    }
}

static void frame_cb(Cpu *c) {
    (void)c;
    unsigned f = g_hw_frames;
    if (getenv("COOPON") && f == (unsigned)atoi(getenv("COOPON"))) g_coop = 1;      /* test aid: switch two-player mode on at this frame */
    {   /* test aid: ACHFAKE="frame:state:stage" shows the achievement code a made-up state for one frame, then puts the real one back
         * (for states the headless run cannot reach on its own) */
        unsigned ff = 0, fs = 0, fg = 0; const char *e = getenv("ACHFAKE");
        if (e && sscanf(e, "%u:%x:%u", &ff, &fs, &fg) == 3 && ff == f) {
            uint8_t s0 = hw_peek_wram(0x32), g0 = hw_peek_wram(0x1E62);
            hw_poke_wram(0x32, (uint8_t)fs); hw_poke_wram(0x1E62, (uint8_t)fg); ach_frame();
            hw_poke_wram(0x32, s0); hw_poke_wram(0x1E62, g0);
        } else ach_frame();
    }
    if (getenv("WPOKE")) {                 /* test aid: WPOKE="frame:addr:byte,..." (hex addr and byte) pokes one byte of work RAM at that frame */
        char *l = strdup(getenv("WPOKE")), *sv = NULL;
        for (char *tok = strtok_r(l, ",", &sv); tok; tok = strtok_r(NULL, ",", &sv)) {
            unsigned pf = 0, pa = 0, pv = 0;
            if (sscanf(tok, "%u:%x:%x", &pf, &pa, &pv) == 3 && pf == f) hw_poke_wram(pa, (uint8_t)pv);
        }
        free(l);
    }
    if (getenv("ACHPOKE")) {               /* test aid: ACHPOKE="frame:state:stage[:difficulty],..." sets $32, $1E62 (and $1E5A) at that frame */
        char *l = strdup(getenv("ACHPOKE")), *sv = NULL;
        for (char *tok = strtok_r(l, ",", &sv); tok; tok = strtok_r(NULL, ",", &sv)) {
            unsigned pf = 0, ps = 0, pg = 0; int pd = -1;
            if (sscanf(tok, "%u:%x:%u:%d", &pf, &ps, &pg, &pd) >= 3 && pf == f) { hw_poke_wram(0x32, (uint8_t)ps); hw_poke_wram(0x1E62, (uint8_t)pg); if (pd >= 0) hw_poke_wram(0x1E5A, (uint8_t)pd); }
        }
        free(l);
    }
    {
        static int last_ed = -1, shown;
        int ed = hw_peek_wram(0xED);
        if (ed != last_ed && shown++ < 60) { printf("    frame %u: $ED %02X -> %02X  (stream ptr $E0=%02X%02X%02X)\n", f, last_ed < 0 ? 0 : last_ed, ed, hw_peek_wram(0xE2), hw_peek_wram(0xE1), hw_peek_wram(0xE0)); last_ed = ed; }
    }
    if (getenv("TILEMAP") && f == (unsigned)atoi(getenv("TILEMAP"))) {   /* test aid: dump the BG3 tilemap (word address from $2109) */
        extern uint16_t hw_vram_word(uint16_t);
        for (int row = 0; row < 32; row++) { int any = 0; for (int col = 0; col < 32; col++) if (hw_vram_word((uint16_t)(0x5800 + row * 32 + col))) any = 1;
            if (!any) continue; fprintf(stderr, "row %2d:", row); for (int col = 0; col < 32; col++) fprintf(stderr, " %04X", hw_vram_word((uint16_t)(0x5800 + row * 32 + col))); fprintf(stderr, "\n"); }
    }
    if (getenv("CGDUMP") && f >= (unsigned)atoi(getenv("CGDUMP")) && f < (unsigned)atoi(getenv("CGDUMP")) + 12) {   /* test aid: first CGRAM colours */
        extern uint16_t hw_cgram(int); extern void hw_ppu_report(unsigned); hw_ppu_report(f);
        fprintf(stderr, "cg f%u:", f); for (int i = 0; i < 8; i++) fprintf(stderr, " %04X", hw_cgram(i)); fprintf(stderr, "\n");
    }
    if (getenv("WRAMDUMP")) {              /* test aid: WRAMDUMP=f1,f2,... writes wram_<f>.bin (first 8 KB) */
        char *l = strdup(getenv("WRAMDUMP")), *tok = strtok(l, ",");
        for (; tok; tok = strtok(NULL, ",")) if ((unsigned)atoi(tok) == f) {
            char nm[40]; snprintf(nm, sizeof nm, "wram_%u.bin", f);
            FILE *fp = fopen(nm, "wb"); if (fp) { for (int i = 0; i < 0x4000; i++) fputc(hw_peek_wram(i), fp); fclose(fp); } }
        free(l);
    }
    for (unsigned i = 0; i < g_nsave; i++) {
        if (g_save[i] == f) {
            hw_get_pixels(g_pixels);
            char name[64];
            snprintf(name, sizeof name, "frame_%04u.rgba", f);
            FILE *fp = fopen(name, "wb");
            if (fp) { fwrite(g_pixels, 1, sizeof g_pixels, fp); fclose(fp); }
        }
    }
    if (f <= AUDIO_FRAMES && g_audio) {
        hw_get_samples(g_audio + g_audio_n * 2, SAMPLES_PER_FRAME);
        g_audio_n += SAMPLES_PER_FRAME;
    }
    if (f >= 1500 && f < 1800) { static FILE *tf; if (!tf) tf = fopen("wramtrace_play.bin", "wb"); for (int k = 0; k < 0x400; k++) fputc(hw_peek_wram(k), tf); fflush(tf); }
    if (getenv("OAMDUMP") && f == (unsigned)atoi(getenv("OAMDUMP"))) {
        extern uint32_t g_ram_lastw[];
        printf("OAM buffer $1A00 (x,y,tile,attr) + last writer:\n");
        for (int i = 0; i < 128; i++) { unsigned b = 0x1A00 + i*4;
            { extern uint8_t g_ppu_alt_sprite[128]; printf("  %3d%c x=%02X y=%02X t=%02X a=%02X  wr x@%06X y@%06X\n", i, g_ppu_alt_sprite[i] ? '*' : ':', hw_peek_wram(b), hw_peek_wram(b+1), hw_peek_wram(b+2), hw_peek_wram(b+3), g_ram_lastw[b], g_ram_lastw[b+1]); } }
        printf("ship X=%02X%02X Y=%02X%02X\n", hw_peek_wram(0x1007),hw_peek_wram(0x1006),hw_peek_wram(0x1009),hw_peek_wram(0x1008));
    }
    if (getenv("FORCEWEAP") && hw_peek_wram(0x32) == 6) {       /* test harness: pin both ships to one weapon */
        int t = atoi(getenv("FORCEWEAP"));
        if (hw_peek_wram(0x0330) != t) { hw_poke_wram(0x0330, (uint8_t)t); hw_poke_wram(0x0331, 0); }
        hw_poke_wram(0x100E, 0); hw_poke_wram(0x100F, 0); coop_p2_force_weapon(t);
    }
    if (getenv("OBJDUMP") && f == (unsigned)atoi(getenv("OBJDUMP"))) {
        uint16_t p2x, p2y; coop_p2_pos(&p2x, &p2y);
        printf("ship P1 x=%04X y=%04X   P2 x=%04X y=%04X\n",
               hw_peek_wram(0x1006) | (hw_peek_wram(0x1007) << 8), hw_peek_wram(0x1008) | (hw_peek_wram(0x1009) << 8), p2x, p2y);
        for (int s = 0; s < 28; s++) { unsigned b = 0x1018 + s * 24;
            unsigned st = hw_peek_wram(b) | (hw_peek_wram(b+1) << 8);
            if (st) printf("  slot %2d $%04X  state=%04X x=%04X y=%04X\n", s, b, st,
                 hw_peek_wram(b+6) | (hw_peek_wram(b+7) << 8), hw_peek_wram(b+8) | (hw_peek_wram(b+9) << 8)); }
    }
    if (getenv("VRAMMAP") && f == (unsigned)atoi(getenv("VRAMMAP"))) {
        extern void hw_vram_map(void); hw_vram_map(); }
    if (getenv("STATETRACE")) { static unsigned last = 0xFFFFFFFFu; unsigned cur = hw_peek_wram(0x32) | (hw_peek_wram(0x34) << 8); if (hw_peek_wram(0x32) == 4 && hw_peek_wram(0x34) == 4) cur |= (hw_peek_wram(0x0E02) << 16) | (hw_peek_wram(0x0E00) << 24);
        if (cur != last) { last = cur; fprintf(stderr, "f=%u state32=%02X sub34=%02X slot0E02=%02X choice0E00=%02X  loadout %02X %02X %02X\n", f, cur & 255, (cur >> 8) & 255, (cur >> 16) & 255, cur >> 24, hw_peek_wram(0x330), hw_peek_wram(0x332), hw_peek_wram(0x334)); } }
    if (getenv("PADTRACE") && f >= (unsigned)atoi(getenv("PADTRACE")) && f < (unsigned)atoi(getenv("PADTRACE")) + 30) fprintf(stderr, "f=%u pad F0=%04X F2=%04X F4=%04X F6=%04X  $F8=%04X $FA=%04X ch=%02X slot=%02X E74=%04X E76=%04X\n", f, hw_peek_wram(0xF0)|(hw_peek_wram(0xF1)<<8), hw_peek_wram(0xF2)|(hw_peek_wram(0xF3)<<8), hw_peek_wram(0xF4)|(hw_peek_wram(0xF5)<<8), hw_peek_wram(0xF6)|(hw_peek_wram(0xF7)<<8), hw_peek_wram(0xF8)|(hw_peek_wram(0xF9)<<8), hw_peek_wram(0xFA)|(hw_peek_wram(0xFB)<<8), hw_peek_wram(0xE00), hw_peek_wram(0xE02), hw_peek_wram(0xE74)|(hw_peek_wram(0xE75)<<8), hw_peek_wram(0xE76)|(hw_peek_wram(0xE77)<<8));
    if (getenv("VRAMHASH") && f == (unsigned)atoi(getenv("VRAMHASH"))) { extern void hw_vram_hash(void); hw_vram_hash(); }
    if (getenv("P2DBG") && f % (unsigned)atoi(getenv("P2DBG")) == 0 && f > 800) { uint16_t x, y; coop_p2_pos(&x, &y);
        fprintf(stderr, "f=%u stage=%d state32=%02X  P1 rec=%04X mode=%04X x=%04X y=%04X | P2 state=%04X x=%04X y=%04X shots=%d  lives=%d  scroll=%04X%04X scrollY=%04X\n", f, hw_peek_wram(0x1E62), hw_peek_wram(0x32),
            hw_peek_wram(0x1000)|(hw_peek_wram(0x1001)<<8), hw_peek_wram(0x1002)|(hw_peek_wram(0x1003)<<8), hw_peek_wram(0x1006)|(hw_peek_wram(0x1007)<<8), hw_peek_wram(0x1008)|(hw_peek_wram(0x1009)<<8),
            coop_p2_state() & 0xFFFF, x, y, coop_p2_shots(), hw_peek_wram(0x5E), hw_peek_wram(0x5A)|(hw_peek_wram(0x5B)<<8), hw_peek_wram(0x58)|(hw_peek_wram(0x59)<<8), hw_peek_wram(0x59)|(hw_peek_wram(0x5A)<<8)); }
    if (getenv("HUDDUMP") && f == (unsigned)atoi(getenv("HUDDUMP"))) { extern uint16_t hw_vram_word(uint16_t);
        unsigned base = hw_peek_wram(0x372) | (hw_peek_wram(0x373) << 8);
        printf("HUD base $0372 = %04X\n", base);
        for (int r = 0; r < 5; r++) { printf("  row +%02X:", 0x20 + r * 0x20); for (int i = 0; i < 20; i++) printf(" %04X", hw_vram_word((uint16_t)(base + 0x20 + r * 0x20 + 0x10 + i))); printf("\n"); } }
    if (getenv("FORCESTAGE") && hw_peek_wram(0x32) >= 1 && hw_peek_wram(0x32) <= 4) hw_poke_wram(0x1E62, (uint8_t)atoi(getenv("FORCESTAGE")));
    if (getenv("GOSELECT") && f == (unsigned)atoi(getenv("GOSELECT"))) {   /* test aid: jump to the next stage's weapon select, as the game does after a stage clear (00:A818) */
        hw_poke_wram(0x1E62, (uint8_t)(hw_peek_wram(0x1E62) + 1)); hw_poke_wram(0x32, 3); hw_poke_wram(0x34, 2); }
    if (getenv("GOD") && hw_peek_wram(0x32) == 6) hw_poke_wram(0x0328, 1);     /* test aid: no hits, as during the stage-clear fly-away */
    if (getenv("ADDLIFE") && f == (unsigned)atoi(getenv("ADDLIFE"))) hw_poke_wram(0x5E, (uint8_t)(hw_peek_wram(0x5E) + 1));
    script(f);
    if (getenv("FORCEWEAP") && hw_peek_wram(0x32) == 6) {       /* test harness: pin both ships to one weapon */
        int t = atoi(getenv("FORCEWEAP"));
        if (hw_peek_wram(0x0330) != t) { hw_poke_wram(0x0330, (uint8_t)t); hw_poke_wram(0x0331, 0); }
        hw_poke_wram(0x100E, 0); hw_poke_wram(0x100F, 0); coop_p2_force_weapon(t);
    }
    if (getenv("OBJDUMP") && f == (unsigned)atoi(getenv("OBJDUMP"))) {
        uint16_t p2x, p2y; coop_p2_pos(&p2x, &p2y);
        printf("ship P1 x=%04X y=%04X   P2 x=%04X y=%04X\n",
               hw_peek_wram(0x1006) | (hw_peek_wram(0x1007) << 8), hw_peek_wram(0x1008) | (hw_peek_wram(0x1009) << 8), p2x, p2y);
        for (int s = 0; s < 28; s++) { unsigned b = 0x1018 + s * 24;
            unsigned st = hw_peek_wram(b) | (hw_peek_wram(b+1) << 8);
            if (st) printf("  slot %2d $%04X  state=%04X x=%04X y=%04X\n", s, b, st,
                 hw_peek_wram(b+6) | (hw_peek_wram(b+7) << 8), hw_peek_wram(b+8) | (hw_peek_wram(b+9) << 8)); }
    }
    if (getenv("VRAMMAP") && f == (unsigned)atoi(getenv("VRAMMAP"))) {
        extern void hw_vram_map(void); hw_vram_map(); }
    if (getenv("P2DBG") && f % (unsigned)atoi(getenv("P2DBG")) == 0 && f > 800) { uint16_t x, y; coop_p2_pos(&x, &y);
        fprintf(stderr, "f=%u stage=%d state32=%02X  P1 rec=%04X mode=%04X x=%04X y=%04X | P2 state=%04X x=%04X y=%04X shots=%d  lives=%d\n", f, hw_peek_wram(0x1E62), hw_peek_wram(0x32),
            hw_peek_wram(0x1000)|(hw_peek_wram(0x1001)<<8), hw_peek_wram(0x1002)|(hw_peek_wram(0x1003)<<8), hw_peek_wram(0x1006)|(hw_peek_wram(0x1007)<<8), hw_peek_wram(0x1008)|(hw_peek_wram(0x1009)<<8),
            coop_p2_state() & 0xFFFF, x, y, coop_p2_shots(), hw_peek_wram(0x5E)); }
    if (getenv("HUDDUMP") && f == (unsigned)atoi(getenv("HUDDUMP"))) { extern uint16_t hw_vram_word(uint16_t);
        unsigned base = hw_peek_wram(0x372) | (hw_peek_wram(0x373) << 8);
        printf("HUD base $0372 = %04X\n", base);
        for (int r = 0; r < 5; r++) { printf("  row +%02X:", 0x20 + r * 0x20); for (int i = 0; i < 20; i++) printf(" %04X", hw_vram_word((uint16_t)(base + 0x20 + r * 0x20 + 0x10 + i))); printf("\n"); } }
    if (getenv("FORCESTAGE") && hw_peek_wram(0x32) >= 1 && hw_peek_wram(0x32) <= 4) hw_poke_wram(0x1E62, (uint8_t)atoi(getenv("FORCESTAGE")));
    if (getenv("ADDLIFE") && f == (unsigned)atoi(getenv("ADDLIFE"))) hw_poke_wram(0x5E, (uint8_t)(hw_peek_wram(0x5E) + 1));
    script(f);
    if (getenv("P1RIGHT") && f > (unsigned)atoi(getenv("P1RIGHT"))) hw_set_button(1, BTN_RIGHT, 1);
    if (getenv("P2RIGHT") && f > (unsigned)atoi(getenv("P2RIGHT"))) hw_set_button(2, BTN_RIGHT, 1);
    for (int pl = 1; pl <= 2; pl++) {      /* test aid: P1HOLD / P2HOLD = "UDLR:from:to" holds those directions for a stretch of frames */
        const char *h = getenv(pl == 1 ? "P1HOLD" : "P2HOLD");
        if (!h) continue;
        unsigned a = 0, b = 0; const char *c1 = strchr(h, ':'); if (!c1) continue;
        sscanf(c1 + 1, "%u:%u", &a, &b);
        if (f >= a && f < b) for (const char *p = h; *p && *p != ':'; p++) {
            int bt = *p == 'U' ? BTN_UP : *p == 'D' ? BTN_DOWN : *p == 'L' ? BTN_LEFT : BTN_RIGHT;
            hw_set_button(pl, bt, 1);
        }
    }
    if (getenv("P2FIRE") && f > (unsigned)atoi(getenv("P2FIRE"))) { hw_set_button(2, BTN_A, 1); hw_set_button(2, BTN_X, 1); }
    if (getenv("P1FIRE") && f > 900) { hw_set_button(1, BTN_A, 1); hw_set_button(1, BTN_X, 1); }
    if (getenv("SETLIVES")) { int sf = atoi(getenv("SETLIVES")); const char *cl = strchr(getenv("SETLIVES"), ':'); if (cl && f == (unsigned)sf) hw_poke_wram(0x5E, (uint8_t)atoi(cl + 1)); }   /* testing aid: SETLIVES=frame:count */
    if (getenv("PLAY_LIVES") && hw_peek_wram(0x32) == 6) hw_poke_wram(0x5E, 9);   /* testing aid: keep the run alive */
    if (getenv("STUCKDBG") && f % 200 == 0 && f >= 400) { char w[200]; shadow_describe(w, sizeof w); printf("  [dbg f=%u] last pc=%06X  $36=%02X$37=%02X $38=%02X $4E=%02X  %s\n", f, (unsigned)g_last_pc, hw_peek_wram(0x36), hw_peek_wram(0x37), hw_peek_wram(0x38), hw_peek_wram(0x4E), w); }
    if (f % 100 == 0)
        printf("  frame %u: state $32=%02X $34=%02X lives=%02X ship X=%04X Y=%04X\n", f,
               hw_peek_wram(0x32), hw_peek_wram(0x34), hw_peek_wram(0x5E),
               hw_peek_wram(0x1006) | (hw_peek_wram(0x1007) << 8),
               hw_peek_wram(0x1008) | (hw_peek_wram(0x1009) << 8));
    if (f >= g_max_frames) longjmp(g_stop, 1);
}

static void write_wav(const char *path) {
    if (!g_audio_n) return;
    FILE *fp = fopen(path, "wb");
    if (!fp) return;
    uint32_t data = (uint32_t)(g_audio_n * 4), rate = 32040, byte_rate = rate * 4, riff = 36 + data;
    uint16_t fmt = 1, ch = 2, align = 4, bits = 16;
    uint32_t sixteen = 16;
    fwrite("RIFF", 1, 4, fp); fwrite(&riff, 4, 1, fp); fwrite("WAVEfmt ", 1, 8, fp);
    fwrite(&sixteen, 4, 1, fp); fwrite(&fmt, 2, 1, fp); fwrite(&ch, 2, 1, fp);
    fwrite(&rate, 4, 1, fp); fwrite(&byte_rate, 4, 1, fp); fwrite(&align, 2, 1, fp); fwrite(&bits, 2, 1, fp);
    fwrite("data", 1, 4, fp); fwrite(&data, 4, 1, fp);
    fwrite(g_audio, 4, g_audio_n, fp);
    fclose(fp);
}

int main(int argc, char **argv) {
    if (getenv("JOIN") && !strcmp(getenv("JOIN"), "off")) coop_set_join(0);
    if (getenv("ENEMYHP")) coop_set_enemy_health(atoi(getenv("ENEMYHP")));   /* testing aid: ENEMYHP=percent */
    if (argc < 3) { fprintf(stderr, "usage: %s rom.sfc max_frames [frame_to_save ...]\n", argv[0]); return 1; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror("rom"); return 1; }
    static uint8_t rom[0x500000];
    size_t n = fread(rom, 1, sizeof rom, f);
    fclose(f);
    g_max_frames = (unsigned)strtoul(argv[2], 0, 10);
    for (int i = 3; i < argc && g_nsave < 32; i++) g_save[g_nsave++] = (unsigned)strtoul(argv[i], 0, 10);
    g_audio = calloc((size_t)(AUDIO_FRAMES + 2) * SAMPLES_PER_FRAME, 4);

    if (!hw_init(rom, n)) { fprintf(stderr, "could not load ROM\n"); return 1; }
    Cpu c;
    hw_start_cpu(&c);
    ach_start();
    uint32_t reset = hw_bus_read(0x00FFFC) | (hw_bus_read(0x00FFFD) << 8);
    if (getenv("COOP")) g_coop = atoi(getenv("COOP"));
    if (getenv("P2HITS")) g_coop_hits = atoi(getenv("P2HITS"));          /* test aid: 0 = player 2 cannot be hit */
    atexit(shot_report); 
    if (getenv("STAGES")) { extern void hw_stage_report(void); atexit(hw_stage_report); }
    if (getenv("POSRD")) { extern void hw_posread_report(void); atexit(hw_posread_report); }
    if (getenv("FORCE_INTERP")) g_force_interp = 1;   /* testing aid: interpret everything */
    g_trap_cb = on_trap;
    g_frame_cb = frame_cb;
    printf("starting at reset vector %04X\n", (unsigned)reset);
    int how = setjmp(g_stop);
    if (how == 0) call_addr(&c, reset);
    printf("stopped: %s%s after %u frames\n", g_reason, how == 2 ? "  <-- unexpected" : "", g_hw_frames);
    printf("state $32=%02X $34=%02X lives=%02X\n", hw_peek_wram(0x32), hw_peek_wram(0x34), hw_peek_wram(0x5E));
    printf("instructions: in NMI %lu, in IRQ %lu, in main loop %lu\n", g_instr_nmi, g_instr_irq, g_instr_main);
    printf("NMI handler: %lu top-level runs, avg %.1f scanlines, max %lu, longer than vblank (37 lines): %lu, interrupted by the next NMI: %lu\n", g_nmi_runs, g_nmi_runs ? (double)g_nmi_lines_total / g_nmi_runs : 0.0, g_nmi_lines_max, g_nmi_over_vblank, g_nmi_nested);
    printf("call tracking: %lu dead frames dropped, %lu computed jumps (PHA/RTS)\n", g_stat_dead_frames, g_stat_computed_jumps);
    {
        unsigned long n = g_nmi_dur_n, k = 0; double sum = 0; unsigned short med = 0;
        static unsigned short tmp[200000];
        for (unsigned long i = 0; i < n; i++) if (g_nmi_dur[i] < 400) { tmp[k++] = g_nmi_dur[i]; sum += g_nmi_dur[i]; }
        for (unsigned long i = 1; i < k; i++) { unsigned short v = tmp[i]; long j = (long)i - 1; while (j >= 0 && tmp[j] > v) { tmp[j + 1] = tmp[j]; j--; } tmp[j + 1] = v; }
        if (k) med = tmp[k / 2];
        printf("NMI length (runs under 400 lines): %lu runs, mean %.1f, median %u scanlines\n", k, k ? sum / k : 0.0, (unsigned)med);
    }
    {   /* co-op groundwork: free low RAM and the ship's sprite writer */
        printf("low RAM never touched (candidate homes for a second ship record, runs of 24+ bytes):\n");
        for (int i = 0; i < 0x2000; ) {
            int j = i; while (j < 0x2000 && !g_ram_touched[j]) j++;
            if (j - i >= 24) printf("   $%04X-$%04X (%d bytes)\n", i, j - 1, j - i);
            i = j > i ? j : i + 1;
        }
        unsigned sx = hw_peek_wram(0x1007), sy = hw_peek_wram(0x1009);
        printf("ship at pixel (%u,%u); OAM buffer entries near it and the code that last wrote them:\n", sx, sy);
        int shown = 0;
        for (int e = 0; e < 128 && shown < 40; e++) {
            unsigned x = hw_peek_wram(0x1A00 + e * 4), y = hw_peek_wram(0x1A00 + e * 4 + 1);
            if (y < 224 && x + 40 >= sx && x <= sx + 40) {
                printf("   entry %3d  x=%3u y=%3u tile=%02X attr=%02X  last written by %06X\n", e, x, y, hw_peek_wram(0x1A00 + e * 4 + 2), hw_peek_wram(0x1A00 + e * 4 + 3), (unsigned)g_ram_lastw[0x1A00 + e * 4]);
                shown++;
            }
        }
    }
    write_wav("audio.wav");
    hw_dump_coverage("coverage.bin");
    hw_dump_state("state_play.bin");
    long peak = 0;
    for (size_t i = 0; i < g_audio_n * 2; i++) { long v = g_audio[i] < 0 ? -g_audio[i] : g_audio[i]; if (v > peak) peak = v; }
    printf("audio: %zu samples captured, peak amplitude %ld of 32767\n", g_audio_n, peak);
    return 0;
}
