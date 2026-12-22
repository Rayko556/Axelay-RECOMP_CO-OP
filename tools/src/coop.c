/* coop.c - two-player co-op for the Axelay recompilation.
 *
 * THE IDEA ("context swap")
 * The original game has exactly one player. Everything that belongs to that player sits at fixed
 * addresses: the ship record at $1000, its 28 object slots (shots, missiles, attached weapons,
 * explosions) at $1018-$12B7, the input word at $0E70, a handful of timers, the weapon slots.
 * About 40 routines read those addresses directly.
 *
 * Rather than rewriting those routines, each player owns a complete private copy of all of that
 * ("a context"). Player 1's context lives in the game's RAM as usual. Player 2's lives in this file.
 * Twice per frame we exchange the two, run the ORIGINAL routines for player 2, and exchange back:
 *
 *   turn A (right after player 1's ship, weapons and shots):  input, ship update, weapons, shots
 *   turn B (right after player 1's collision checks):         shots vs enemies, ship vs enemies,
 *                                                             weapon-lost handling, HUD blink
 *
 * Because player 2 has its own copy of ALL the object slots, every weapon behaves for player 2
 * exactly as it does in the original: same shot limits, the same fixed slots for attached weapons,
 * weapon changes only reset your own weapon. Nothing in the weapon code is patched any more.
 *
 * Shared on purpose: enemies, score, the lives pool ($5E), stage flow, camera.
 */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "coop.h"
#include "hw.h"

int g_coop;                 /* co-op on/off (F2) */
int g_coop_hits = 1;        /* player 2 can be hit and destroyed (F3) */

/* ------------------------------------------------------------------ small helpers */
static uint16_t rw(uint32_t a) { return (uint16_t)(hw_peek_wram(a) | (hw_peek_wram(a + 1) << 8)); }
static void ww(uint32_t a, uint16_t v) { hw_poke_wram(a, (uint8_t)v); hw_poke_wram(a + 1, (uint8_t)(v >> 8)); }

/* Call one of the game's own routines (one that ends in RTL). Returns 1 if the game unwound its
 * stack past us (a state change), in which case the caller must stop what it is doing. */
static int call_sub(Cpu *c, uint32_t addr24) {
    c->P &= (uint16_t)~0x30;                           /* the frame handler calls everything 16-bit */
    int d = do_jsl(c, 0x00, 0xA339);
    c->PB = (uint8_t)(addr24 >> 16);
    call_addr(c, addr24);
    if (g_unwind) { if (g_unwind_to != d) return 1; g_unwind = 0; }
    c->PB = 0x00;
    return 0;
}

/* ------------------------------------------------------------------ the player context */
#define REG_LO 0x1000       /* ship record ...                           */
#define REG_HI 0x12B8       /* ... and its 28 object slots end here       */

/* single words that belong to a player */
static const uint16_t SCAL[] = {
    0x0060,                                 /* which ship picture to upload (animation frame) */
    0x0E70, 0x0E72, 0x0E7C,                 /* input word, previous pad state, auto-fire countdown */
    0x0322, 0x0324, 0x032A,                 /* hit timer, invulnerability timer, tilt */
    0x0330, 0x0332, 0x0334, 0x0336, 0x0338, /* the five weapon slots (bit $80 = lost) */
    0x0364,                                 /* weapon-switch state */
    0x035E, 0x0360,                         /* HUD cursor blink */
};
#define NSCAL (sizeof SCAL / sizeof SCAL[0])

/* words player 2's turn may read but must not change */
static const uint16_t KEEP[] = {
    0x0326,     /* stage flow (game over / stage clear) - decided by us, see below */
    0x0328,     /* stage-clear fly-away countdown: player 2 follows player 1's */
    0x1E00,     /* screen brightness */
    0x0368,
};
#define NKEEP (sizeof KEEP / sizeof KEEP[0])

typedef struct {
    uint8_t  mem[REG_HI - REG_LO];
    uint16_t sc[NSCAL];
    int      exists;        /* this context has been initialised for the current stage */
    int      out;           /* ship destroyed with no lives left; waiting for an extra life */
} Ctx;
static Ctx p2;
static int in_p2;           /* player 2's context is currently swapped into the game's RAM */
static uint16_t keep_save[NKEEP], f8_save, fa_save;
static uint16_t lives_seen;
static uint16_t lives_drawn = 0xFFFF;   /* what the lives display currently shows */
static int join_enabled = 1;            /* "join on|off" in the controls file */
static int join_msg;                    /* frames left of the "no spare ship" message */
static int pads_flipped;    /* the survivor took over the main ship, so the pads are exchanged */
static int p2_main;         /* player 1 is out and player 2 is now the main ship (kept blue, see coop_mark_begin) */
/* weapon select, player 2's turn (see the section further down) */
static int      wsel_pass;                        /* 0: player 1 is choosing, 1: player 2 is, 2: both done */
static int      wsel_multi;                       /* some slot on this screen offers more than one weapon */
static int      p2_pick_valid;                    /* player 2 has chosen its own loadout for this stage */
static uint16_t p1_pick[3], p2_pick[3];
static uint16_t p2_pick_stage;                    /* the stage the picks were made for (a continue re-enters the select's tail) */
static void p2_weapon_tiles(Cpu *c);
static void p2_weapons_to_vram(void);

/* event log for testing: set COOPLOG=1 */
static int dbg(void) { static int d = -1; if (d < 0) d = getenv("COOPLOG") ? 1 : 0; return d; }
#define LOG(...) do { if (dbg()) { fprintf(stderr, "[coop f=%u] ", g_hw_frames); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

static void flip_pads(void) {
    int on_pad2 = (rw(0x00F8) == 0x00F2);
    ww(0x00F8, on_pad2 ? 0x00F0 : 0x00F2);
    ww(0x00FA, on_pad2 ? 0x00F4 : 0x00F6);
    pads_flipped ^= 1;
}

static void exchange(void) {
    for (int i = 0; i < REG_HI - REG_LO; i++) {
        uint8_t t = hw_peek_wram(REG_LO + i); hw_poke_wram(REG_LO + i, p2.mem[i]); p2.mem[i] = t; }
    for (unsigned i = 0; i < NSCAL; i++) { uint16_t t = rw(SCAL[i]); ww(SCAL[i], p2.sc[i]); p2.sc[i] = t; }
}


static void enter_p2(void) {
    g_hw_free_time = 1;
    for (unsigned i = 0; i < NKEEP; i++) keep_save[i] = rw(KEEP[i]);
    exchange();
    /* The game finds the active pad through the pointers at $F8 (held) and $FA (newly pressed);
     * that is how it lets either pad be player 1. Aim them at the other pad for player 2. */
    f8_save = rw(0x00F8); fa_save = rw(0x00FA);
    int p1_on_pad2 = (f8_save == 0x00F2);
    ww(0x00F8, p1_on_pad2 ? 0x00F0 : 0x00F2);
    ww(0x00FA, p1_on_pad2 ? 0x00F4 : 0x00F6);
    in_p2 = 1;
}
static void leave_p2(void) {
    in_p2 = 0;
    ww(0x00F8, f8_save); ww(0x00FA, fa_save);
    exchange();
    for (unsigned i = 0; i < NKEEP; i++) ww(KEEP[i], keep_save[i]);
    g_hw_free_time = 0;
}

/* ------------------------------------------------------------------ player 2's ship picture
 * The ship's tilt frames are not separate sprites. The game keeps ONE ship picture in video memory
 * (sprite tiles $00-$1F) and re-uploads the current frame at the start of every other frame
 * (02:8001, driven by the frame number in $60). Two ships would therefore always show the same
 * frame. Player 2's ship sprites are flagged and the PPU draws those from a private copy of the
 * tiles instead (see the extension at the top of third_party/lakesnes/ppu.c). */
extern uint8_t  g_ppu_alt_sprite[128];
extern uint16_t g_ppu_alt_tiles[0x800];
extern int      g_ppu_alt_weapons;
static uint8_t  pending_flag[128];      /* flags for the sprite list being built this frame */
static int      mark_from = -1;
static uint8_t  mark_val = 1;

void coop_mark_begin(Cpu *c) {
    (void)c;
    mark_from = (in_p2 || p2_main) ? (int)rw(0x0064) : -1;
    /* 1: player 2's ship, own picture, blue;  3: the main ship is player 2: blue, the game's own picture;
     * 4: player 1 returned with an extra life after player 2 took over: own picture, not blue */
    mark_val = in_p2 ? (p2_main ? 4 : 1) : 3;
}
void coop_mark_end(Cpu *c) {
    (void)c;
    if (mark_from < 0) return;
    int a = (mark_from - 0x1A00) / 4, b = ((int)rw(0x0064) - 0x1A00) / 4;
    mark_from = -1;
    if (getenv("MARKDBG")) { static int n; if (n++ < 6) fprintf(stderr, "mark a=%d b=%d ($64 now %04X)\n", a, b, rw(0x0064)); }
    if (a < 0 || b > 128 || a > b) return;
    for (int i = a; i < b; i++) pending_flag[i] = mark_val;
}

/* Called when the game copies its sprite list to the video chip (the DMA from $7E:1A00 at the
 * start of a frame): what was built last frame becomes visible now, so the flags and player 2's
 * picture change at the same moment. */
void coop_on_oam_upload(void) {
    memcpy(g_ppu_alt_sprite, pending_flag, sizeof pending_flag);
    if (!g_coop || !p2.exists) return;
    uint16_t frame = in_p2 ? rw(0x0060) : p2.sc[0];
    if (frame == 0 || frame > 15) return;
    /* same table and layout as 02:8001: source in bank $7F from the table at $01:DCBF,
     * $100 bytes for the top row of tiles and the $100 bytes at source+$200 for the bottom row;
     * frame 1 goes to tiles $08-$0F / $18-$1F, every other frame to $00-$07 / $10-$17 */
    uint16_t src = (uint16_t)(hw_bus_peek(0x01DCBF + frame * 2) | (hw_bus_peek(0x01DCBF + frame * 2 + 1) << 8));
    int dst = (frame == 1) ? 0x80 : 0x00;
    for (int i = 0; i < 0x80; i++) {
        g_ppu_alt_tiles[dst + i]         = (uint16_t)(hw_peek_wram(0x10000u + ((src + i * 2) & 0xFFFF)) | (hw_peek_wram(0x10000u + ((src + i * 2 + 1) & 0xFFFF)) << 8));
        g_ppu_alt_tiles[dst + 0x100 + i] = (uint16_t)(hw_peek_wram(0x10000u + ((src + 0x200 + i * 2) & 0xFFFF)) | (hw_peek_wram(0x10000u + ((src + 0x200 + i * 2 + 1) & 0xFFFF)) << 8));
    }
}

/* ------------------------------------------------------------------ spawning
 * 00:BA07 is the game's "put a fresh ship into play" routine (used at stage start and after losing
 * a ship). We run it in player 2's context; coop_place_ship (hooked inside it) moves player 2's
 * entry position aside so the two ships do not sit on top of each other. */
void coop_place_ship(Cpu *c) {
    (void)c;
    if (!in_p2) return;
    if (hw_peek_wram(0x5C)) ww(0x1006, (uint16_t)(rw(0x1006) + 0x1400));      /* top-down stages: to the right */
    else                    ww(0x1008, (uint16_t)(rw(0x1008) + 0x2000));      /* side-view stages: below */
}

static int spawn_p2(Cpu *c) {
    memset(p2.mem, 0, sizeof p2.mem);
    for (unsigned i = 0; i < NSCAL; i++) p2.sc[i] = rw(SCAL[i]);        /* same loadout and timers as player 1 */
    p2.sc[1] = p2.sc[2] = 0;                                            /* no input yet */
    if (p2_pick_valid) for (int i = 0; i < 3; i++) p2.sc[7 + i] = p2_pick[i];   /* player 2's own choice */
    p2.exists = 1; p2.out = 0;
    LOG("player 2 enters (lives %d)", rw(0x005E));
    enter_p2();
    int u = call_sub(c, 0x00BA07);
    leave_p2();
    return u;
}

/* stage start: the game has just initialised player 1's ship (hook after the call at 00:A1D0) */
void coop_stage_start(Cpu *c) {
    p2.exists = 0; p2.out = 0; p2_main = 0;
    memset(pending_flag, 0, sizeof pending_flag);
    if (!g_coop || rw(0x1E36)) return;                 /* not in the attract-mode demo */
    uint16_t sP = c->P, sA = c->A, sX = c->X, sY = c->Y;
    spawn_p2(c);
    p2_weapon_tiles(c);
    c->P = sP; c->A = sA; c->X = sX; c->Y = sY;
    lives_seen = rw(0x005E);
    lives_drawn = rw(0x005E);   /* the stage start drew the HUD */
}

void coop_reset(void) {
    g_ppu_alt_weapons = 0;
    p2.exists = 0; p2.out = 0; p2_main = 0; memset(pending_flag, 0, sizeof pending_flag);
}

/* once per frame, in every game state (hook at the state dispatcher 00:9E06) */
static int title_ready;                           /* the title menu has been set up for this visit */
void coop_frame_tick(Cpu *c) {
    (void)c;
    uint8_t st = hw_peek_wram(0x32);
    if (join_msg > 0) join_msg--;
    if (st != 6) join_msg = 0;
    if (st != 1 || rw(0x0E04) != 5) title_ready = 0;  /* left the title menu (state 1, phase 5) */
    if (st != 5 && st != 6) {                         /* not in a stage (5 = intro, 6 = play): nothing of player 2 survives */
        if (p2.exists) coop_reset();
        if (pads_flipped && wsel_pass != 1) flip_pads();   /* back to who pressed Start being player 1 */
        memset(pending_flag, 0, sizeof pending_flag);
    }
    if (st != 3 && st != 4) { wsel_pass = 0; wsel_multi = 0; }   /* left the weapon select */
    if (st <= 2) p2_pick_valid = 0;                   /* back at the title: no loadout carries over */
}

/* start of a gameplay frame (hook at 00:A2E4) */
void coop_frame_begin(Cpu *c) {
    if (coop_aim_active()) g_coop_aim_leaks++;          /* safety net: an enemy swap must never survive to a new frame */
    coop_enemy_target_end(c);
    (void)c;
    memset(pending_flag, 0, sizeof pending_flag);
}

/* ------------------------------------------------------------------ lives
 * The lives counter $5E is shared. The game's own code (00:BD18 / 00:C0F6) takes one off when a
 * ship is lost and puts a new ship into play if any are left, so with a shared counter both
 * players simply draw from the same pool. Two cases need help:
 *  - with the pool at zero a ship can still be flying; losing it must not wrap the counter round;
 *  - when the pool runs out the game declares game over, which is only right if the OTHER ship is
 *    gone too. */
unsigned g_ship_losses[3];                          /* ships lost so far, [1] = player 1, [2] = player 2 (read by the achievement code) */
void coop_before_life_loss(Cpu *c) {
    (void)c;
    g_ship_losses[in_p2 ? 2 : 1]++;
    LOG("%s loses a ship (lives %d -> %d)", in_p2 ? "second ship" : "main ship", rw(0x005E), rw(0x005E) ? rw(0x005E) - 1 : 0);
    if (g_coop && rw(0x005E) == 0) ww(0x005E, 1);     /* so the decrement lands on 0, not $FFFF */
}

static int p2_alive(void) { return p2.exists && !p2.out; }

/* after player 1's ship update (hook at 00:A300) */
void coop_after_p1_ship(Cpu *c) {
    if (!g_coop || !p2.exists) return;
    if (rw(0x005E) >= 0x8000) {                        /* the counter wrapped (a path our hook did not see): */
        ww(0x005E, 0); ww(0x1000, 0);                  /* that ship was the last one */
        ww(0x0326, (uint16_t)(rw(0x0326) | 1));
    }
    /* Player 1 just lost the last ship while player 2 is still flying: no game over. Player 2's
     * context becomes the main one, so the camera, the enemies' aim and everything else that only
     * knows "the ship" now follows the survivor; the pads are exchanged to match. */
    if (rw(0x1000) == 0 && (rw(0x0326) & 1) && p2_alive()) {
        ww(0x0326, (uint16_t)(rw(0x0326) & ~1));
        exchange();                                    /* survivor's context is now in the game's RAM */
        flip_pads();
        p2.out = 1;                                    /* the stored context is the lost ship */
        p2_main = 1;
        p2_weapons_to_vram();                          /* its weapon artwork replaces player 1's in video memory */
        memset(p2.mem + 0x18, 0, sizeof p2.mem - 0x18);
        LOG("player 1 lost the last ship; player 2 takes over as the main ship");
        /* the survivor's weapon icons move up to the main HUD row */
        uint16_t sP = c->P, sA = c->A, sX = c->X, sY = c->Y;
        call_sub(c, 0x00BA78);
        c->P = sP; c->A = sA; c->X = sX; c->Y = sY;
    }
}

/* ------------------------------------------------------------------ player 2's two turns */
/* The lives display. The game only redraws it when a life is EARNED (02:B97E -> 00:BAAE); a lost
 * ship normally goes through a full HUD redraw at the restart. In co-op play carries on, so we
 * redraw it ourselves whenever the shared counter changes. 00:BAAE draws (lives - 1) reserve ships
 * and blanks one tile after them, so first blank the whole row in case it shrank by more than one. */
static void sync_lives_hud(Cpu *c) {
    uint16_t lives = rw(0x005E);
    if (lives == lives_drawn || lives >= 0x8000) return;
    lives_drawn = lives;
    uint16_t base = (uint16_t)(rw(0x0372) + 0x41);
    for (int i = 0; i < 10; i++) hw_vram_poke((uint16_t)(base + i), 0);
    call_sub(c, 0x00BAAE);
}

/* Joining a one-player game: during play, Start on the controller that is NOT player 1's brings player 2 in. It costs
 * one spare ship from the shared pool (a joiner is not free: the pool is what both players share), so with no spare ship
 * nothing happens but a short message. $5E counts the ship in play, so "a spare" means $5E >= 2. The player-1 pad is
 * whichever $F8 points to; the new-press words are $F4 (pad 1) and $F6 (pad 2). */
void coop_set_join(int on) { join_enabled = on != 0; }

/* Two-player enemy health. Every ordinary enemy loses health in one shared routine (02:BC3F, 102 callers): its health is
 * the byte at $04,X of the enemy record and the damage a shot has just left there is the byte at $05,X; the routine
 * subtracts one from the other and clears the damage. The hook runs before that and lowers the damage: with a scale of
 * 150 an enemy takes two thirds of each hit, so it needs half as many hits again. A running remainder per record keeps
 * small hits (damage 2 or 4) from rounding away, and a record that is reused only inherits a remainder below one hit.
 * Only applied while both players are flying; one player alone gets the original game. */
static int enemy_hp_scale = 100;                       /* percent, 100 = off ("enemy_health" in the controls file) */
static uint16_t dmg_rem[0x2000];
static unsigned long dmg_raw, dmg_applied;
void coop_set_enemy_health(int percent) { enemy_hp_scale = percent < 100 ? 100 : percent > 400 ? 400 : percent; }
void coop_scale_damage(Cpu *c) {
    if (enemy_hp_scale <= 100 || !g_coop || in_p2 || !p2_alive()) return;
    uint16_t rec = (uint16_t)(c->X & 0x1FFF);
    unsigned d = hw_peek_wram((uint16_t)(rec + 5));
    if (!d) return;
    unsigned total = dmg_rem[rec] + d * 100u, applied = total / (unsigned)enemy_hp_scale;
    dmg_rem[rec] = (uint16_t)(total - applied * (unsigned)enemy_hp_scale);
    hw_poke_wram((uint16_t)(rec + 5), (uint8_t)applied);
    dmg_raw += d; dmg_applied += applied;
}
void coop_health_stats(unsigned long *raw, unsigned long *applied) { *raw = dmg_raw; *applied = dmg_applied; }

static void try_join(void) {
    if (!join_enabled || rw(0x1E36) || hw_peek_wram(0x32) != 6) return;      /* not in the demo, only during play */
    if (rw(0x1000) != 3 || rw(0x0328) != 0) return;                            /* player 1 is flying, and not in the clear fly-away */
    int p1_on_pad2 = (rw(0x00F8) == 0x00F2);
    if (!(rw(p1_on_pad2 ? 0x00F4 : 0x00F6) & 0x1000)) return;                  /* Start newly pressed on the other pad */
    uint16_t lives = rw(0x005E);
    if (lives < 2 || lives >= 0x8000) { join_msg = 120; LOG("join refused: no spare ship (lives %d)", lives); return; }
    g_coop = 1;
    lives_drawn = lives;                              /* what the HUD shows now; sync_lives_hud redraws it with the new count */
    ww(0x005E, (uint16_t)(lives - 1));
    LOG("player 2 joins the game (lives %d -> %d)", lives, lives - 1);
}

void coop_p2_turn_a(Cpu *c) {
    if (!g_coop) { try_join(); if (!g_coop) return; }
    uint16_t sP = c->P, sA = c->A, sX = c->X, sY = c->Y;
    if (!p2.exists) {
        if (rw(0x1E36)) return;                         /* the attract-mode demo is always a one-player game, even with co-op left on */                                  /* co-op switched on in mid-stage: join now */
        if (rw(0x1000) != 3) return;
        int u = spawn_p2(c);
        lives_seen = rw(0x005E);
        if (u) return;
        c->P = sP; c->A = sA; c->X = sX; c->Y = sY;
    }

    /* an extra life while player 2 is out brings player 2 back */
    uint16_t lives = rw(0x005E);
    if (p2.out && lives > lives_seen && lives < 0x8000) {
        enter_p2();
        int u = call_sub(c, 0x00BA07);
        leave_p2();
        p2.out = 0;
        LOG("extra life: the downed player returns (lives %d)", lives);
        if (u) return;
    }
    lives_seen = lives;

    if (!p2.out) {
        enter_p2();
        int u = call_sub(c, 0x02B8DC)                  /* build the input word (auto-fire included) */
             || call_sub(c, 0x00BB1A);                 /* ship: move, animate, draw, handle hits */
        int wfrom = (int)rw(0x0064);                   /* what the weapons and shots draw from here on is player 2's weapon artwork */
        u = u || call_sub(c, 0x028E6C)                 /* weapons: fire, switch */
              || call_sub(c, 0x0298E9);                /* this player's shots: move, draw */
        { int a = (wfrom - 0x1A00) / 4, b = ((int)rw(0x0064) - 0x1A00) / 4;
          if (a >= 0 && b <= 128 && a <= b) for (int i = a; i < b; i++) if (!pending_flag[i]) pending_flag[i] = 2; }
        if (rw(0x005E) >= 0x8000) { ww(0x005E, 0); ww(0x1000, 0); }   /* counter wrapped: no ship left for player 2 */
        int gone = (rw(0x1000) == 0);                  /* lost with no lives left */
        leave_p2();
        if (u) return;
        if (gone) { p2.out = 1; memset(p2.mem + 0x18, 0, sizeof p2.mem - 0x18);   /* its shots go with it */ LOG("player 2 lost with no lives left (lives %d)", rw(0x005E)); }
    }
    sync_lives_hud(c);
    c->P = sP; c->A = sA; c->X = sX; c->Y = sY;
}

void coop_p2_turn_b(Cpu *c) {
    if (!g_coop || !p2_alive()) return;
    uint16_t sP = c->P, sA = c->A, sX = c->X, sY = c->Y;
    enter_p2();
    int u = call_sub(c, 0x00E426);                     /* this player's shots against the enemies */
    if (!u && g_coop_hits && rw(0x0328) == 0) {        /* enemies and their shots against this ship (not during the stage-clear fly-away) */
        if (hw_peek_wram(0x5C)) u = call_sub(c, 0x00E2D5) || call_sub(c, 0x00E3A9) || call_sub(c, 0x00E62F);
        else                    u = call_sub(c, 0x00E278) || call_sub(c, 0x00E360) || call_sub(c, 0x00E563);
    }
    if (!u) u = call_sub(c, 0x028F95)                  /* switch away from a weapon that was lost */
             || call_sub(c, 0x029082);                 /* blink the selected weapon's icon */
    leave_p2();
    if (u) return;
    c->P = sP; c->A = sA; c->X = sX; c->Y = sY;
}

/* A boss's death routine gives player 1 permanent invulnerability ($0324 = $FFFF) while the ship flies away.
 * Player 2's timer is its own word, so it gets the same (the five death routines are hooked at their store). */
void coop_boss_clear(Cpu *c) {
    (void)c;
    if (!g_coop || !p2.exists) return;
    if (in_p2) { ww(0x0324, 0xFFFF); return; }
    if (p2.out) return;                                   /* player 2's context is the main one (or is gone): nothing separate to set */
    for (unsigned i = 0; i < NSCAL; i++) if (SCAL[i] == 0x0324) p2.sc[i] = 0xFFFF;
    LOG("boss destroyed: player 2 invulnerable for the fly-away");
}

/* Player 1 is out and player 2 has become the main ship: the game draws the shots with the weapon
 * artwork in video memory, which is player 1's loadout. Put player 2's artwork there instead. */
static void p2_weapons_to_vram(void) {
    if (!g_ppu_alt_weapons) return;
    for (int i = 0x200; i < 0x800; i++) hw_vram_poke((uint16_t)(0x6000 + i), g_ppu_alt_tiles[i]);
    g_ppu_alt_weapons = 0;
    LOG("player 2's weapon artwork moved into the main slots");
}

/* ------------------------------------------------------------------ for the test harness */
int coop_ctx(void) { return in_p2 ? 2 : 1; }
int coop_skip_hud(void) { return in_p2; }   /* the game's HUD tilemap shows player 1; player 2's icons are an overlay */

/* ------------------------------------------------------------------ player 2's weapon icons
 * The game draws its weapon icons into the HUD tilemap, and there is room for one set. On several
 * stages the rows below are under a raster effect, so a second set cannot simply go underneath.
 * Player 2's icons are therefore painted onto the finished picture, using the same icon table
 * (01:DD31), the same HUD tile graphics and the same colours the game uses - with red and blue
 * exchanged, like player 2's ship. */
/* a tiny 5x7 font for the "PLAYER n" label on the weapon select screen */
static const struct { char ch; uint8_t rows[7]; } FONT5[] = {
    {'P',{0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}}, {'L',{0x10,0x10,0x10,0x10,0x10,0x10,0x1F}}, {'A',{0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}},
    {'Y',{0x11,0x11,0x0A,0x04,0x04,0x04,0x04}}, {'E',{0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}}, {'R',{0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}},
    {'1',{0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}}, {'2',{0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}},
    {'N',{0x11,0x19,0x15,0x13,0x11,0x11,0x11}}, {'O',{0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}}, {'S',{0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}},
    {'H',{0x11,0x11,0x11,0x1F,0x11,0x11,0x11}}, {'I',{0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}},
};
static void draw_label(uint8_t *px, const char *s, int x0, int y0, uint8_t R, uint8_t G, uint8_t B) {
    int bright = hw_brightness();
    int w = (int)strlen(s) * 6 + 3;
    for (int y = y0 - 2; y < y0 + 9; y++) for (int x = x0 - 2; x < x0 + w; x++)           /* dark backing so it reads on any picture */
        for (int dy = 0; dy < 2; dy++) for (int dx = 0; dx < 2; dx++) { uint8_t *d = px + ((y * 2 + 16 + dy) * 512 + x * 2 + dx) * 4; d[1] = d[2] = d[3] = 0; }
    for (int i = 0; s[i]; i++) for (unsigned f = 0; f < sizeof FONT5 / sizeof FONT5[0]; f++) if (FONT5[f].ch == s[i])
        for (int r = 0; r < 7; r++) for (int col = 0; col < 5; col++) if (FONT5[f].rows[r] & (0x10 >> col)) {
            int x = x0 + i * 6 + col, y = y0 + r;
            for (int dy = 0; dy < 2; dy++) for (int dx = 0; dx < 2; dx++) {
                uint8_t *d = px + ((y * 2 + 16 + dy) * 512 + x * 2 + dx) * 4;
                d[1] = (uint8_t)(B * bright / 15); d[2] = (uint8_t)(G * bright / 15); d[3] = (uint8_t)(R * bright / 15);
            }
        }
}

void coop_draw_overlay(uint8_t *px) {                  /* px: 512 x 480, 4 bytes per pixel */
    if (join_msg > 0 && hw_peek_wram(0x32) == 6) draw_label(px, "NO SPARE SHIP", 8, 214, 0xFF, 0xC0, 0x40);
    if (g_coop && hw_peek_wram(0x32) == 4) {            /* weapon select: whose turn is it */
        if (wsel_pass == 1)                    draw_label(px, "PLAYER 2", 8, 8, 0x50, 0x90, 0xFF);
        else if (wsel_pass == 0 && wsel_multi) draw_label(px, "PLAYER 1", 8, 8, 0xFF, 0x60, 0x50);
        return;
    }
    if (!g_coop || !p2_alive() || hw_peek_wram(0x32) != 6) return;
    uint16_t slot[5]; int sel; uint16_t blink;
    if (in_p2) { for (int s = 0; s < 5; s++) slot[s] = rw(0x0330 + 2 * s); sel = hw_peek_wram(0x100E); blink = rw(0x0360); }
    else       { for (int s = 0; s < 5; s++) slot[s] = p2.sc[7 + s];        sel = p2.mem[0x0E];        blink = p2.sc[14]; }
    uint16_t tbase = hw_bg_tile_base(2);
    int bright = hw_brightness();
    for (int s = 0; s < 5; s++) {
        if (!slot[s]) continue;
        int type = slot[s] & 0x7F, flags = ((slot[s] & 0x80) ? 2 : 0) | ((s == sel && !(blink & 0x10)) ? 1 : 0);
        uint32_t tp = 0x01DD31 + (uint32_t)(type * 4 + flags) * 2;
        uint16_t ptr = (uint16_t)(hw_bus_peek(tp) | (hw_bus_peek(tp + 1) << 8));
        for (int k = 0; k < 6; k++) {
            uint16_t w = (uint16_t)(hw_bus_peek(0x010000u + ptr + k * 2) | (hw_bus_peek(0x010000u + ptr + k * 2 + 1) << 8));
            int tile = w & 0x3FF, pal = (w >> 10) & 7, hf = w & 0x4000, vf = w & 0x8000;
            int ox = 168 + s * 24 + (k % 3) * 8, oy = 26 + (k / 3) * 8;
            for (int r = 0; r < 8; r++) {
                uint16_t bits = hw_vram_word((uint16_t)(tbase + tile * 8 + (vf ? 7 - r : r)));
                for (int col = 0; col < 8; col++) {
                    int sh = hf ? col : 7 - col;
                    int pix = ((bits >> sh) & 1) | (((bits >> (8 + sh)) & 1) << 1);
                    if (!pix) continue;
                    uint16_t c15 = hw_cgram(pal * 4 + pix);
                    int r5 = c15 & 31, g5 = (c15 >> 5) & 31, b5 = (c15 >> 10) & 31;
                    uint8_t R = (uint8_t)(((b5 << 3) | (b5 >> 2)) * bright / 15);     /* red and blue exchanged */
                    uint8_t G = (uint8_t)(((g5 << 3) | (g5 >> 2)) * bright / 15);
                    uint8_t B = (uint8_t)(((r5 << 3) | (r5 >> 2)) * bright / 15);
                    int x = ox + col, y = oy + r;
                    for (int dy = 0; dy < 2; dy++) for (int dx = 0; dx < 2; dx++) {
                        uint8_t *d = px + ((y * 2 + 16 + dy) * 512 + x * 2 + dx) * 4;
                        d[1] = B; d[2] = G; d[3] = R;
                    }
                }
            }
        }
    }
}
void coop_p2_pos(uint16_t *x, uint16_t *y) {
    *x = (uint16_t)(p2.mem[6] | (p2.mem[7] << 8));
    *y = (uint16_t)(p2.mem[8] | (p2.mem[9] << 8));
}
void coop_p2_force_weapon(int type) {                  /* slot 0 = this weapon, selected */
    p2.sc[7] = (uint16_t)type; p2.mem[0x0E] = 0; p2.mem[0x0F] = 0;
}
int coop_p2_state(void) { return !p2.exists ? -1 : p2.out ? -2 : (p2.mem[0] | (p2.mem[2] << 8)); }
/* what the achievement code needs to know about player 2 (see ach.c) */
int coop_in_p2(void) { return in_p2; }
int coop_p2_present(void) { return p2.exists && !p2.out; }
int coop_enemy_health_percent(void) { return enemy_hp_scale; }
uint16_t coop_p2_word(uint16_t addr) {                 /* one of player 2's private words ($0322 hit timer, $0330... weapon slots) */
    for (unsigned i = 0; i < NSCAL; i++) if (SCAL[i] == addr) return p2.sc[i];
    return 0;
}
int coop_p2_shots(void) {
    int n = 0;
    for (int s = 4; s < 28; s++) if (p2.mem[0x18 + s * 24] | p2.mem[0x19 + s * 24]) n++;
    return n;
}

/* ------------------------------------------------------------------ title menu: START 1 / START 2 / SET UP
 * The title's text is plain tiles on the BG3 tilemap (word address $5800, 32 tiles per row): the cursor
 * arrow is tile $25 in column 12 of an item's row, the letters are ordinary tiles. The original menu has
 * two items (START at row 16, SET UP at row 18). We replace the part of its menu handler that reads the
 * pad (hook at 00:B8CC) with a three-item version, using tiles the game already has:
 *      row 14  START 1      row 16  START 2      row 18  SET UP
 * and map the choice back onto the game's own two actions when Start is pressed (hook at 00:9F2F):
 * START 2 is a normal start with co-op switched on. The game's cursor sound is kept. */
#define TM_BASE   0x5800
#define TILE_ARROW 0x2025
static const uint8_t TXT_START[] = { 0x1D, 0x1E, 0x0B, 0x1C, 0x1E };          /* S T A R T */
static const uint8_t TXT_SETUP[] = { 0x1D, 0x0F, 0x1E, 0x00, 0x1F, 0x1A };    /* S E T _ U P */
static void title_row(int row, int selected, const uint8_t *txt, int n, int digit) {
    uint16_t a = (uint16_t)(TM_BASE + row * 32 + 12);
    hw_vram_poke(a, selected ? TILE_ARROW : 0x2000);
    for (int i = 0; i < n; i++) hw_vram_poke((uint16_t)(a + 1 + i), (uint16_t)(0x2000 | txt[i]));
    if (digit) { hw_vram_poke((uint16_t)(a + 1 + n), 0x2000); hw_vram_poke((uint16_t)(a + 2 + n), (uint16_t)(0x2000 | digit)); hw_vram_poke((uint16_t)(a + 3 + n), 0x2000 | 0x1A); }   /* "1P" / "2P" (tile $1A is the P of SET UP) */
}
static void title_draw(void) {
    int cur = rw(0x0E00);
    title_row(14, cur == 0, TXT_START, 5, 0x02);      /* tile $02 is "1", $03 is "2" (from the "1992" line) */
    title_row(16, cur == 1, TXT_START, 5, 0x03);
    title_row(18, cur == 2, TXT_SETUP, 6, 0);
}
void coop_title_menu(Cpu *c) {
    if (!title_ready) {                               /* first frame of the menu: start on the last choice */
        title_ready = 1;
        ww(0x0E00, g_coop ? 1 : 0);
        title_draw();
        return;
    }
    uint16_t pressed = (uint16_t)(rw(0x00F4) | rw(0x00F6));      /* new presses on either pad */
    int cur = rw(0x0E00);
    if (pressed & 0x2400) cur = (cur + 1) % 3;                    /* Down or Select */
    else if (pressed & 0x0800) cur = (cur + 2) % 3;               /* Up */
    else { title_draw(); return; }
    ww(0x0E00, (uint16_t)cur);
    title_draw();
    c->A = 0x3E; call_sub(c, 0x009C0E);                           /* the game's cursor-move sound */
}
/* After Start the game blinks the chosen item by switching the text layer off for 7 scanlines from the
 * line in $0602 (an IRQ does it, 00:8E7E). The original START sat at row 16 = scanline $80; our START 1 is
 * at row 14 = scanline $70. The hook at 00:9F9A (just before STA $0602) picks the right band. */
uint16_t coop_title_blink_line(void) { return g_coop ? 0x80 : 0x70; }
void coop_title_select(Cpu *c) {                       /* Start was pressed: map the three items onto the game's two */
    (void)c;
    int cur = rw(0x0E00);
    if (cur == 1)      { g_coop = 1; ww(0x0E00, 0); }  /* START 2: an ordinary start, with co-op on */
    else if (cur == 2) { ww(0x0E00, 1); }              /* SET UP: the game's own option screen */
    else               { g_coop = 0; }                 /* START 1 */
}

/* ------------------------------------------------------------------ enemies aim at the nearest living player
 * The game has two enemy loops of this kind: 02:C4C8 walks 32 objects of 24 bytes from $12B8 to $15B8, and
 * 02:BE58 walks 28 more from $15B8 to $1858 (shots and the like). Each object's type picks an AI routine from a
 * table (04:B2C9 / 04:B050) that is entered with `JML [$0000]` (02:C4E4 / 02:BE7A) and ends by jumping back to
 * the loop tail (02:C4F1 / 02:BE81). The AI routines read the ship position ($1006-$1009, 150 reads in all) to aim, home in
 * and dodge, and a few move the ship by writing it. So, when an enemy's turn comes, we put the position of the
 * player nearest to THAT enemy into $1006-$1009 for the length of its turn, and put it back at the loop tail:
 * every one of those reads then sees the right player, and any write lands on the player that was targeted.
 * Enemies are at $06 (X) and $08 (Y), pixel in the high byte, like the ship. */
static int tgt_swapped;                   /* 1 while $1006-$1009 hold player 2's position */
static int tgt_in_turn;                   /* 1 from an enemy's dispatch to the loop tail (test aid) */
unsigned g_coop_aim_swaps, g_coop_aim_p2, g_coop_aim_leaks;   /* counters for tests */
int coop_aim_active(void) { return tgt_swapped; }
int coop_aim_in_turn(void) { return tgt_in_turn; }
static void tgt_swap(void) {              /* exchange $1006-$1009 with player 2's copy */
    for (int i = 0; i < 4; i++) {
        uint8_t m = (uint8_t)hw_peek_wram((uint16_t)(0x1006 + i));
        hw_poke_wram((uint16_t)(0x1006 + i), p2.mem[6 + i]);
        p2.mem[6 + i] = m;
    }
}
void coop_enemy_target_end(Cpu *c) {
    (void)c;
    if (tgt_swapped) { tgt_swap(); tgt_swapped = 0; }
    tgt_in_turn = 0;
}
void coop_enemy_target(Cpu *c) {
    coop_enemy_target_end(c);             /* never nest */
    tgt_in_turn = 1;
    if (!g_coop || in_p2 || !p2_alive()) return;
    uint16_t ex = rw((uint16_t)(c->X + 6)), ey = rw((uint16_t)(c->X + 8));
    int e_x = ex >> 8, e_y = ey >> 8;
    int d1 = abs(e_x - (int)(rw(0x1006) >> 8)) + abs(e_y - (int)(rw(0x1008) >> 8));
    int d2 = abs(e_x - (int)((p2.mem[6] | (p2.mem[7] << 8)) >> 8)) + abs(e_y - (int)((p2.mem[8] | (p2.mem[9] << 8)) >> 8));
    g_coop_aim_swaps++;
    { static int dbg = -1, shown; if (dbg < 0) dbg = getenv("AIMDBG") ? 1 : 0;       /* test aid */
      if (dbg && shown < 14 && g_coop_aim_swaps % 997 == 0) { shown++;
          fprintf(stderr, "aim: enemy at (%3d,%3d)  P1 at (%3d,%3d) dist %3d  P2 at (%3d,%3d) dist %3d  -> %s\n", e_x, e_y,
              rw(0x1006) >> 8, rw(0x1008) >> 8, d1, (p2.mem[6] | (p2.mem[7] << 8)) >> 8, (p2.mem[8] | (p2.mem[9] << 8)) >> 8, d2, d2 < d1 ? "P2" : "P1"); } }
    if (d2 < d1) { tgt_swap(); tgt_swapped = 1; g_coop_aim_p2++; }       /* ties go to player 1 */
}

/* Camera. The game's stage camera (00:C8DE) works like a spring: the further the ship is from a rest
 * position, the faster the world scrolls, and the ship is pulled back toward the rest position by an amount
 * proportional to that distance (stages 1 and 3 sideways, stages 4 and 6 vertically).
 * With two ships, the game's own routine runs ONCE, on a "virtual ship" that stands in for the pair, and then
 * each real ship is pulled back by its OWN spring, exactly as in single player (so both ships feel the same,
 * and a ship that is not pushing rests at the spring's centre). Which virtual ship the camera sees is the mode:
 *    CAM_P1      player 1 alone sets the pan (what a single-player game does); player 2 follows.
 *    (CAM_STEADY is the default: confirmed in real play to be the easiest for two players.)
 *    CAM_LEAD    whichever ship is furthest from the rest position (pushing hardest) sets the pan, so the player
 *                who needs to turn gets the full pan and the other cannot slow it by sitting still.
 *    CAM_AVERAGE the midpoint of both ships, so the pan is the average of both players' pushes.
 *    CAM_STEADY  stage 4's rules on every stage that scrolls by a spring: the camera follows the midpoint of the two ships and
 *                both ships are moved back by exactly what the scroll moved, so each keeps its place in the world and nobody
 *                is dragged along (or into a wall) by the other one's push. On stages 1 and 3 the game scrolls twice the pull
 *                and pulls the ship back once, so a ship drifts forward through the world; here the ships are pulled twice,
 *                which makes the scroll speed (16 per pixel off the rest position, as in stage 4) the same and only removes
 *                the drag. Stage 6 (the wall mini-boss) is left as CAM_LEAD.
 * When the game did not pull the virtual ship (the scroll limits on stage 3, say) neither real ship is pulled. */
int g_coop_cam = CAM_STEADY;
static const char *const CAM_NAMES[CAM_COUNT] = { "p1", "lead", "average", "steady" };
const char *coop_cam_name(void) { return CAM_NAMES[g_coop_cam]; }
void coop_cam_set(const char *name) {
    for (int i = 0; i < CAM_COUNT; i++) if (name && strstr(name, CAM_NAMES[i])) g_coop_cam = i;
}
void coop_cam_next(void) { g_coop_cam = (g_coop_cam + 1) % CAM_COUNT; }
typedef struct { int axis, center, shift, conserve, mult; } Spring;   /* mult: how many times the pull the scroll moves (0 = not used by CAM_STEADY) */
/* pull = (pixel - center) << shift, in 8.8 units; conserve: the scroll moves by exactly the pull (stage 4) */
static int spring_for_stage(Spring *sp) {
    switch (rw(0x1E62)) {                                /* stage index */
    case 0: case 2: sp->axis = 0; sp->center = 0x3B; sp->shift = 3; sp->conserve = 0; sp->mult = 2; return 1;   /* stages 1, 3: the scroll moves twice the pull */
    case 3:         sp->axis = 1; sp->center = 0x70; sp->shift = 4; sp->conserve = 1; sp->mult = 1; return 1;   /* stage 4: scroll += pull, ship -= pull, so a ship keeps its place in the world */
    case 5:         sp->axis = 1; sp->center = 0x70; sp->shift = 3; sp->conserve = 0; sp->mult = 0; return 1;   /* stage 6 */
    }
    return 0;
}
static uint16_t spring_pull(const Spring *sp, uint16_t pos) {
    return (uint16_t)(((int)(pos >> 8) - sp->center) * (1 << sp->shift));
}
static uint16_t cam_x0, cam_y0, cam_rx, cam_ry, cam_px, cam_py;
static int cam_active;
static uint16_t mid16(uint16_t a, uint16_t b) { return (uint16_t)(((uint32_t)a + b) / 2); }
void coop_cam_before(Cpu *c) {
    static int env_done;
    if (!env_done) { env_done = 1; if (getenv("COOPCAM")) coop_cam_set(getenv("COOPCAM")); }
    (void)c;
    cam_active = g_coop && p2_alive() && !in_p2;
    cam_rx = rw(0x1006); cam_ry = rw(0x1008);
    if (cam_active) {
        cam_px = (uint16_t)(p2.mem[6] | (p2.mem[7] << 8));
        cam_py = (uint16_t)(p2.mem[8] | (p2.mem[9] << 8));
        Spring sp; int have = spring_for_stage(&sp);
        if (have && g_coop_cam != CAM_P1 && (sp.conserve || (g_coop_cam == CAM_STEADY && sp.mult))) {   /* stage 4 (and steady mode): follow the middle of the two ships, see coop_cam_after */
            ww(0x1006, mid16(cam_rx, cam_px)); ww(0x1008, mid16(cam_ry, cam_py));
        } else if (g_coop_cam == CAM_AVERAGE) {
            ww(0x1006, mid16(cam_rx, cam_px)); ww(0x1008, mid16(cam_ry, cam_py));
        } else if ((g_coop_cam == CAM_LEAD || g_coop_cam == CAM_STEADY) && have) {          /* the ship that is further from the rest position */
            int e1 = (int)((sp.axis ? cam_ry : cam_rx) >> 8) - sp.center;       /* distance from the rest position, in pixels */
            int e2 = (int)((sp.axis ? cam_py : cam_px) >> 8) - sp.center;
            if (abs(e2) > abs(e1)) { ww(0x1006, cam_px); ww(0x1008, cam_py); }
        }                                                    /* CAM_P1: the camera just sees player 1, as it always did */
    }
    cam_x0 = rw(0x1006); cam_y0 = rw(0x1008);
}
/* how far to pull a ship on one axis, given what the game did to the virtual ship */
static uint16_t cam_pull(const Spring *sp, int have_sp, int axis, uint16_t virt_before, uint16_t virt_pull, uint16_t own) {
    if (have_sp && sp->axis == axis && virt_pull == spring_pull(sp, virt_before)) return spring_pull(sp, own);
    return virt_pull;
}
/* Steady mode on the sideways stages (1, 3), where the scroll is m = 2 times the pull: a ship that is steered WITH the scroll gets
 * the game's own pull (once, so it keeps its original turn strength and can follow a curve or keep up with a fast pan); a ship
 * that is idle or steered against the scroll is pulled by the full scroll amount, so it keeps its place in the world and is
 * never dragged by the other player's push. Direction: a positive pull means the scroll moves right (pad bit Right = 0x0100). */
static uint16_t steady_pull(uint16_t pull, uint16_t held, int m) {
    static int assist = -1; if (assist < 0) assist = getenv("STEADYASSIST") && atoi(getenv("STEADYASSIST")) == 0 ? 0 : 1;   /* test aid: STEADYASSIST=0 = the first version */
    int16_t p = (int16_t)pull;
    if (assist && m > 1 && ((p > 0 && (held & 0x0100)) || (p < 0 && (held & 0x0200)))) return pull;
    return (uint16_t)(pull * m);
}

void coop_cam_after(Cpu *c) { (void)c;
    if (cam_active) {
        Spring sp; int have = spring_for_stage(&sp);
        uint16_t vx = (uint16_t)(cam_x0 - rw(0x1006)), vy = (uint16_t)(cam_y0 - rw(0x1008));
        int keep = have && (sp.conserve || (g_coop_cam == CAM_STEADY && sp.mult));   /* both ships move by what the camera moved: each keeps its place in the world */
        uint16_t vx1 = vx, vx2 = vx;                      /* the pull each ship gets */
        if (keep) {
            int m = sp.conserve ? 1 : sp.mult;            /* the scroll moved m times the pull */
            vy = (uint16_t)(vy * m);
            vx1 = steady_pull(vx, rw(rw(0x00F8)), m);
            vx2 = steady_pull(vx, rw(rw(0x00F8) == 0x00F2 ? 0x00F0 : 0x00F2), m);
        }
        uint16_t nx1 = (uint16_t)(cam_rx - (keep ? vx1 : cam_pull(&sp, have, 0, cam_x0, vx, cam_rx)));
        uint16_t ny1 = (uint16_t)(cam_ry - (keep ? vy : cam_pull(&sp, have, 1, cam_y0, vy, cam_ry)));
        uint16_t nx2 = (uint16_t)(cam_px - (keep ? vx2 : cam_pull(&sp, have, 0, cam_x0, vx, cam_px)));
        uint16_t ny2 = (uint16_t)(cam_py - (keep ? vy : cam_pull(&sp, have, 1, cam_y0, vy, cam_py)));
        if (getenv("CAMTRACE") && g_hw_frames >= (unsigned)atoi(getenv("CAMTRACE")) && g_hw_frames < (unsigned)atoi(getenv("CAMTRACE")) + 8)
            fprintf(stderr, "cam f=%u P1y %04X P2y %04X virt %04X -> %04X (vy %04X)  new P1y %04X P2y %04X\n", g_hw_frames, cam_ry, cam_py, cam_y0, rw(0x1008), vy, ny1, ny2);
        if (getenv("CAMLOG") && g_hw_frames % (unsigned)atoi(getenv("CAMLOG")) == 0)
            fprintf(stderr, "camlog f=%u P1x=%02X P2x=%02X P1y=%02X P2y=%02X scroll=%04X\n", g_hw_frames, nx1 >> 8, nx2 >> 8, ny1 >> 8, ny2 >> 8, hw_peek_wram(0x59) | (hw_peek_wram(0x5A) << 8));
        ww(0x1006, nx1); ww(0x1008, ny1);
        p2.mem[6] = (uint8_t)nx2; p2.mem[7] = (uint8_t)(nx2 >> 8);
        p2.mem[8] = (uint8_t)ny2; p2.mem[9] = (uint8_t)(ny2 >> 8);
        cam_active = 0;
        return;
    }
    static int on = -1, n; if (on < 0) on = getenv("CAMDBG") ? 1 : 0;
    if (on && (rw(0x1006) != cam_x0 || rw(0x1008) != cam_y0) && n++ < 40)
        fprintf(stderr, "camera moved ship: x %04X -> %04X (%+d)  y %04X -> %04X  pad %04X\n", cam_x0, rw(0x1006), (int16_t)(rw(0x1006) - cam_x0), cam_y0, rw(0x1008), rw(0x0E70));
}


/* ------------------------------------------------------------------ weapon select for player 2
 * The weapon select screen (state 4, sub-states 3-8) picks three weapons, one per slot (POD, SIDE, BAY),
 * and writes them to $0330/$0332/$0334. On a stage with a real choice the screen is now shown a second
 * time for player 2: when player 1 has confirmed, a hook at 00:A0CE (before the game's stage-start sound,
 * countdown and fade) restarts the screen at its first sub-state, with the pads exchanged so player 2's controller
 * drives it. When player 2 confirms, its three picks are kept apart and player 1's go back into the game's
 * slots. On a stage where every slot offers one weapon only (stage 1) the second round is skipped.
 *
 * The game loads the graphics of the three chosen weapons into video memory ($6200-$67FF, tiles $20-$7F)
 * - there is room for one loadout. Player 2's sprites therefore take those tiles from a private copy
 * (the same mechanism as the ship picture): at stage start we run the game's own graphics decompressor for
 * player 2's three weapons, into scratch memory, and keep the result. */
void coop_wsel_count(Cpu *c) {                    /* 05:98C0: $92 = number of weapons offered in the slot on screen */
    (void)c;
    if (hw_peek_wram(0x92) > 1) wsel_multi = 1;
}
int coop_wsel_p1_done(Cpu *c) {                    /* 00:A0CE: the last slot was just confirmed; the game would now play the "stage start" sound, count down and fade out */
    (void)c;
    if (!g_coop || rw(0x1E36) || wsel_pass != 0 || !wsel_multi) return 0;
    for (int i = 0; i < 3; i++) p1_pick[i] = rw(0x0330 + 2 * i);
    wsel_pass = 1; wsel_multi = 0;
    flip_pads();
    ww(0x0032, 4); ww(0x0034, 0);                                               /* straight back to the screen's first sub-state, for player 2 */
    LOG("weapon select: player 2's turn (player 1 chose %d %d %d)", p1_pick[0], p1_pick[1], p1_pick[2]);
    return 1;
}
int coop_wsel_done(Cpu *c) {                      /* 00:A13F: the select is finished, about to leave for the stage */
    (void)c;
    if (!g_coop || rw(0x1E36)) return 0;
    if (wsel_pass == 0) {
        if (!wsel_multi) {                                                     /* nothing to choose: both ships get the same */
            if (p2_pick_stage != rw(0x1E62)) p2_pick_valid = 0;                /* (a continue keeps what was chosen for this stage) */
            wsel_pass = 2;
        }
        return 0;
    }
    if (wsel_pass == 1) {
        for (int i = 0; i < 3; i++) { p2_pick[i] = rw(0x0330 + 2 * i); ww(0x0330 + 2 * i, p1_pick[i]); }
        p2_pick_valid = 1; p2_pick_stage = rw(0x1E62); wsel_pass = 2;
        flip_pads();
        LOG("weapon select: player 2 chose %d %d %d", p2_pick[0], p2_pick[1], p2_pick[2]);
    }
    return 0;
}

/* Decompress the graphics of one weapon type into $7F:<dst>, exactly as the game's own loader (00:E195) does:
 * a table of 3-byte source pointers (01:873F, or 01:8760 on top-down stages), then the decompressor 00:892B
 * with the source in $E0-$E2 and the destination in $E3-$E5. */
static void decompress_weapon(Cpu *c, int type, uint16_t dst) {
    uint32_t t = (hw_peek_wram(0x5C) ? 0x018760u : 0x01873Fu) + (uint32_t)(type - 1) * 3;
    for (int k = 0; k < 3; k++) hw_poke_wram(0xE0 + k, hw_bus_peek(t + k));
    ww(0xE3, dst); hw_poke_wram(0xE5, 0x7F);
    call_sub(c, 0x00892B);
}

static void p2_weapon_tiles(Cpu *c) {
    g_ppu_alt_weapons = 0;
    if (getenv("WSELCHK")) {              /* test aid: the loader must reproduce what the game itself put into video memory */
        uint8_t sv[0xC00]; for (int i = 0; i < 0xC00; i++) sv[i] = hw_peek_wram(0x18000u + i);
        for (int s = 0; s < 3; s++) decompress_weapon(c, rw(0x0330 + 2 * s) & 0x7F, (uint16_t)(0x8000 + 0x400 * s));
        int bad = 0; for (int i = 0; i < 0x600; i++) if ((uint16_t)(hw_peek_wram(0x18000u + i * 2) | (hw_peek_wram(0x18000u + i * 2 + 1) << 8)) != hw_vram_word((uint16_t)(0x6200 + i))) bad++;
        fprintf(stderr, "WSELCHK: weapons %d %d %d: %d of 1536 words differ from video memory\n", rw(0x0330), rw(0x0332), rw(0x0334), bad);
        for (int i = 0; i < 0xC00; i++) hw_poke_wram(0x18000u + i, sv[i]);
    }
    if (!p2_pick_valid) return;
    int same = 1; for (int i = 0; i < 3; i++) if (p2_pick[i] != p1_pick[i]) same = 0;
    if (same) return;
    uint8_t save[0xC00], e[6]; uint16_t d90 = rw(0x90), d92 = rw(0x92);
    for (int i = 0; i < 0xC00; i++) save[i] = hw_peek_wram(0x18000u + i);
    for (int i = 0; i < 6; i++) e[i] = hw_peek_wram(0xE0 + i);
    for (int s = 0; s < 3; s++) if (p2_pick[s]) decompress_weapon(c, p2_pick[s] & 0x7F, (uint16_t)(0x8000 + 0x400 * s));
    for (int i = 0; i < 0x600; i++)
        g_ppu_alt_tiles[0x200 + i] = (uint16_t)(hw_peek_wram(0x18000u + i * 2) | (hw_peek_wram(0x18000u + i * 2 + 1) << 8));
    for (int i = 0; i < 0xC00; i++) hw_poke_wram(0x18000u + i, save[i]);
    for (int i = 0; i < 6; i++) hw_poke_wram(0xE0 + i, e[i]);
    ww(0x90, d90); ww(0x92, d92);
    g_ppu_alt_weapons = getenv("NOALTW") ? 0 : 1;   /* NOALTW=1: test aid, show player 2 the old way */
    LOG("player 2 has its own weapon graphics (%d %d %d)", p2_pick[0], p2_pick[1], p2_pick[2]);
}

/* While the weapon select reloads itself for player 2 (sub-states 0-3: screen off, graphics, fade-in; about two
 * seconds of black), the front end runs the game's frames without showing or pacing them, so the picture goes straight
 * from player 1's last frame to player 2's screen. Nothing in the game's own timing changes. */
int coop_turbo(void) {
    static int run;                                 /* safety: never hide more than about seven seconds in a row */
    int on = g_coop && wsel_pass == 1 && hw_peek_wram(0x32) == 4 && hw_peek_wram(0x34) < 4;
    run = on ? run + 1 : 0;
    return on && run < 420;
}
