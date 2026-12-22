/* ach.c - Recomp Achievements for the Axelay recompilation.
 *
 * The game's memory is read by the library once per frame (rules in the list that RecompLauncher hosts). The
 * things the memory cannot tell - whether this was a two-player run, how much extra enemy health was on, whether
 * both players flew a stretch without being hit - are worked out here, from the game's memory plus the co-op code,
 * and sent as named events. The list (achievements/axelay-list.json) maps each event name to an achievement.
 *
 * What the game's memory tells us (found by reading the disassembly and checked by running the game):
 *   $32    game state: 1 title, 3 new game, 4 weapon select, 5 stage intro, 6 play, $0A set up screen, $0C ending
 *   $1E62  stage index, 0..5. The stage-clear code (00:A987) does INC $1E62 and then sets the state to 4 (weapon
 *          select of the next stage), or to $0C (the ending) when the new index is 6.
 *   $1E5A  difficulty from the SET UP screen: 0 easy, 1 normal, 2 hard (00:A824 derives the continues from it: 7 - 2*level)
 *   $1E36  demo flag (the title's attract mode plays a stage by itself; nothing in a demo counts)
 *   $0328  stage-clear fly-away / death countdown (nothing counts as a hit while it runs)
 *   $1E22  how far the stage has scrolled forward (counts down from about 0 as the map moves; 0 - $1E22 is the distance)
 *   $0322  a ship's hit timer; $0330-$0334 its weapon slots (bit $80 = weapon lost); $5E shared lives
 *
 * Nothing here ever writes to the game. Set ACHLOG=1 to see what it decides (stderr / game log), RL_ACH_TEST=<list.json>
 * to see the unlocks without RecompLauncher (see third_party/recomp-achievements/README-recomp-achievements.md).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ach.h"
#include "coop.h"
#include "hw.h"
#include "rl_achievements.h"

#define ACH_GAME_ID  "axelay-recomp-co-op"          /* the catalog id on RecompLauncher */
#ifndef AXELAY_VERSION
#define AXELAY_VERSION "1.4.0"                      /* the release tag, without the v: the list's "versions" must match it */
#endif

/* ------------------------------------------------------------------ reading the game */
static uint32_t read_ram(uint32_t address, uint8_t *buf, uint32_t n, void *ud) {
    (void)ud;
    if (address >= 0x20000 || n > 0x20000 - address) return 0;        /* the console's work RAM: $7E0000-$7FFFFF */
    for (uint32_t i = 0; i < n; i++) buf[i] = hw_peek_wram(address + i);
    return n;
}
static int w8(uint32_t a) { return hw_peek_wram(a); }
static int w16(uint32_t a) { return hw_peek_wram(a) | (hw_peek_wram(a + 1) << 8); }

static int g_on;                                    /* the library was started */
static int g_log;                                   /* ACHLOG=1 */
#define LOGF(...) do { if (g_log) { fprintf(stderr, "[ach f=%u] ", g_hw_frames); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

static void fire(const char *name) {
    LOGF("event %s", name);
    rl_ach_event(name);
}

/* ------------------------------------------------------------------ the tight stretches (two players, nobody hit)
 * A stretch is a range of the stage's forward scroll distance (0 - $1E22, see above). To count, both players must be flying at its start,
 * and from then to its end neither may be hit, lose a weapon or lose a ship. Positions are from the trace
 * (ACHLOG=1 prints the hits and ship losses with the scroll position of each) - adjust them here if a stretch
 * is not where it should be. */
typedef struct { int stage; unsigned from, to; const char *event; const char *name; } Stretch;
static const Stretch STRETCH[] = {
    /* filled in once the positions have been measured: see ach_zones.h */
#include "ach_zones.h"
};
#define NSTRETCH (int)(sizeof STRETCH / sizeof STRETCH[0])

/* ------------------------------------------------------------------ the run */
static struct {
    int st, stage, demo;                            /* the last frame's state, stage and demo flag */
    int in_run;                                     /* a real (not demo) game has been started from the title */
    unsigned solo_frames, coop_frames;              /* gameplay frames played without / with two-player mode on */
    int min_hp;                                     /* the lowest "enemy health" setting seen in two-player play (100 = original) */
    int p2_cannot_be_hit;                           /* the "player 2 cannot be hit" setting was on: unlocks are casual */
    int hit_seen[3];                                /* last frame: a hit timer was running for player 1 / 2 */
    unsigned lost_bits[3];                          /* the weapon slots' lost flags, to see a new loss */
    unsigned losses_seen[3];                        /* g_ship_losses as of the last frame */
    int stretch_on[8];                              /* a stretch is being flown (index into STRETCH), and clean so far */
    int stretch_dirty[8];
    int stretch_result[8];                          /* 0 not flown yet, 1 flown clean, 2 not clean (this stage attempt) */
    int stretch_fired[8];
    int coop_clear_given;
    int p2_flew;                                    /* player 2 was in the stage at some point since the last clear */
    int play_stage;                                 /* the stage index last seen in play, until its clear is counted (-1 = none) */
} A;

static int lost_bits_of(int pl) {                   /* which of the five weapon slots show "lost" ($80 in the slot's low byte) */
    unsigned bits = 0;
    static const uint16_t SLOT[] = { 0x0330, 0x0332, 0x0334, 0x0336, 0x0338 };
    for (int i = 0; i < 5; i++) {
        uint16_t v = pl == 1 ? (uint16_t)w16(SLOT[i]) : coop_p2_word(SLOT[i]);
        if (v & 0x80) bits |= 1u << i;
    }
    return (int)bits;
}

static void new_run(void) {
    A.solo_frames = A.coop_frames = 0;
    A.min_hp = 1000;
    A.in_run = 1;
    A.play_stage = -1;
    memset(A.hit_seen, 0, sizeof A.hit_seen);
    A.coop_clear_given = 0;
    LOGF("new game (difficulty %d)", w8(0x1E5A));
}

/* did a ship take a hit, lose a weapon or crash since the last frame? (0 none, else the player number) */
static int damage_this_frame(int *which_hit) {
    int hurt = 0;
    for (int pl = 1; pl <= 2; pl++) {
        if (pl == 2 && !coop_p2_present()) { A.hit_seen[2] = 0; continue; }
        int timer = pl == 1 ? w16(0x0322) : coop_p2_word(0x0322);
        unsigned bits = (unsigned)lost_bits_of(pl);
        int rising = timer != 0 && !A.hit_seen[pl];
        int newloss = (bits & ~A.lost_bits[pl]) != 0;
        int crash = g_ship_losses[pl] != A.losses_seen[pl];
        A.hit_seen[pl] = timer != 0;
        A.lost_bits[pl] = bits;
        A.losses_seen[pl] = g_ship_losses[pl];
        if (rising || newloss || crash) { hurt = pl; if (which_hit) which_hit[pl] = rising ? 1 : newloss ? 2 : 3; }
    }
    return hurt;
}

void ach_start(void) {
    if (getenv("ACHLOG")) g_log = 1;
    rl_ach_set_info(ACH_GAME_ID, AXELAY_VERSION);
    g_on = 1;
    rl_ach_init("snes", read_ram, NULL);            /* does nothing unless RecompLauncher (RL_SESSION) or Test Mode (RL_ACH_TEST) */
    A.st = A.stage = -1;
    A.play_stage = -1;
    A.min_hp = 1000;
}

void ach_frame(void) {
    if (!g_on) return;
    if (coop_in_p2()) return;                       /* never read the game while player 2's turn has its memory swapped in */
    int st = w8(0x32), stage = w8(0x1E62), demo = w8(0x1E36) != 0, diff = w8(0x1E5A);
    int playing = st == 6 && !demo;

    /* a new game starts when the title screen hands over to the new-game state */
    if (A.st == 1 && st == 3 && !demo) new_run();

    if (playing && A.in_run) {
        if (g_coop) {
            A.coop_frames++;
            if (coop_p2_present()) A.p2_flew = 1;
            { int hp = coop_enemy_health_percent(); if (hp < A.min_hp) A.min_hp = hp; }
            if (!g_coop_hits && !A.p2_cannot_be_hit) { A.p2_cannot_be_hit = 1; rl_ach_casual("p2_invulnerable"); LOGF("player 2 cannot be hit: casual"); }
        } else {
            A.solo_frames++;
        }
    }

    /* stage clear: the game goes from play through state $0B (one frame) to the next weapon select (4) with the stage index one higher,
     * or to the ending ($0C) after stage 6. $1E62 is only ever increased there, so "the stage is one higher than the last stage we saw in play" is the test. */
    if (playing && A.in_run) A.play_stage = stage;
    if (A.play_stage >= 0 && (st == 4 || st == 0x0C) && stage == A.play_stage + 1 && A.in_run) {
        if (st == 4 && A.play_stage < 5) {
            char name[32];
            snprintf(name, sizeof name, "stage_clear_%d", A.play_stage + 1);
            fire(name);
            if (A.p2_flew && !A.coop_clear_given) { A.coop_clear_given = 1; fire("coop_stage_clear"); }
            A.p2_flew = 0;
        }
        A.play_stage = -1;
    }
    if (st == 1 || st == 3) A.play_stage = -1;                                  /* back at the title, or a fresh game */

    /* the ending */
    if (st == 0x0C && A.st != 0x0C && !demo && A.in_run && stage == 6) {
        int coop_run = A.coop_frames > 0 && A.solo_frames == 0;
        int solo_run = A.coop_frames == 0;
        LOGF("the game was beaten: difficulty %d, %s%s", diff, coop_run ? "two players all the way" : solo_run ? "one player all the way" : "mixed", "");
        if (coop_run) LOGF("enemy health setting during the run: %d%%", A.min_hp);
        fire("beat_game");
        if (solo_run && diff == 2) fire("beat_game_solo_hard");
        if (coop_run) {
            fire(diff == 0 ? "beat_game_coop_easy" : diff == 1 ? "beat_game_coop_normal" : "beat_game_coop_hard");
            if (diff == 2 && A.min_hp >= 150) fire("beat_hard_hp150");
            if (diff == 2 && A.min_hp >= 200) fire("beat_hard_hp200");
        }
    }

    /* the tight stretches */
    if (playing && A.in_run && w16(0x0328) == 0) {
        int which[3] = {0, 0, 0};
        int hurt = damage_this_frame(which);
        unsigned prog = (unsigned)((0x10000 - w16(0x1E22)) & 0xFFFF);
        if (hurt) LOGF("stage %d distance %04X: player %d %s", stage + 1, prog, hurt, which[hurt] == 1 ? "was hit" : which[hurt] == 2 ? "lost a weapon" : "lost a ship");
        for (int i = 0; i < NSTRETCH && i < 8; i++) {
            const Stretch *z = &STRETCH[i];
            if (z->stage != stage) { A.stretch_on[i] = 0; continue; }          /* (the results are cleared when play stops: between stages, at the title) */
            int inside = prog >= z->from && prog < z->to;
            if (inside && !A.stretch_on[i]) {                       /* entering: both players must be flying */
                A.stretch_on[i] = 1; A.stretch_dirty[i] = !(g_coop && coop_p2_present() && w16(0x1000) == 3);
                LOGF("entering %s%s", z->name, A.stretch_dirty[i] ? " (not with two players flying: will not count)" : "");
            }
            if (A.stretch_on[i] && inside && hurt) A.stretch_dirty[i] = 1;
            if (A.stretch_on[i] && inside && g_coop && !coop_p2_present()) A.stretch_dirty[i] = 1;
            if (A.stretch_on[i] && !inside) {
                A.stretch_on[i] = 0;
                A.stretch_result[i] = (!A.stretch_dirty[i] && prog >= z->to) ? 1 : 2;
                LOGF("%s: %s", z->name, A.stretch_result[i] == 1 ? "clean" : "not clean");
                /* an achievement may need several stretches (stage 3: both pipe corridors): it counts when all of them are clean */
                int all = 1;
                for (int j = 0; j < NSTRETCH && j < 8; j++)
                    if (STRETCH[j].stage == z->stage && !strcmp(STRETCH[j].event, z->event) && A.stretch_result[j] != 1) all = 0;
                if (all && !A.stretch_fired[i]) { A.stretch_fired[i] = 1; fire(z->event); }
            }
        }
    } else if (!playing) {
        memset(A.stretch_on, 0, sizeof A.stretch_on);
        memset(A.stretch_result, 0, sizeof A.stretch_result);
        memset(A.stretch_fired, 0, sizeof A.stretch_fired);
        A.hit_seen[1] = A.hit_seen[2] = 0;
        A.lost_bits[1] = (unsigned)lost_bits_of(1); A.lost_bits[2] = 0;
        A.losses_seen[1] = g_ship_losses[1]; A.losses_seen[2] = g_ship_losses[2];
    }

    /* "now playing" line on the player's profile (only sent when it changes) */
    if (playing && A.in_run && (g_hw_frames & 63) == 0) {
        char t[64];
        snprintf(t, sizeof t, "Stage %d, %s, %s", stage + 1, diff == 0 ? "Easy" : diff == 2 ? "Hard" : "Normal", g_coop ? "2 players" : "1 player");
        rl_ach_presence(t);
    }

    A.st = st; A.stage = stage; A.demo = demo;
    rl_ach_frame();
}

/* F6 while ACHLOG=1: print where the stage is now, to measure the stretches (see STRETCH) */
void ach_mark(void) {
    if (!g_on || !g_log) return;
    fprintf(stderr, "[ach MARK] stage %d distance %04X (lateral position %04X%04X)\n", w8(0x1E62) + 1,
            (unsigned)((0x10000 - w16(0x1E22)) & 0xFFFF), w16(0x5A), w16(0x58));
}

void ach_stop(void) {
    if (!g_on) return;
    rl_ach_shutdown();
    g_on = 0;
}
