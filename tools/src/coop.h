#ifndef COOP_H
#define COOP_H
#include "snes_cpu.h"
/* Two-player co-op. See coop.c for how it works. */
extern int g_coop;          /* co-op on/off */
extern int g_coop_hits;     /* player 2 can be hit and destroyed */

/* hooks called from the translated game code (see PATCH_BEFORE in translate.py) */
void coop_frame_tick(Cpu *c);        /* every frame, every game state */
void coop_frame_begin(Cpu *c);       /* start of a gameplay frame */
void coop_stage_start(Cpu *c);       /* the game has just put player 1's ship into play */
void coop_after_p1_ship(Cpu *c);     /* after player 1's ship update */
void coop_p2_turn_a(Cpu *c);         /* player 2: input, ship, weapons, shots */
void coop_p2_turn_b(Cpu *c);         /* player 2: collisions */
void coop_place_ship(Cpu *c);        /* inside the ship-spawn routine: move player 2 aside */
void coop_boss_clear(Cpu *c);          /* a boss was just destroyed: player 2 gets the same invulnerability as player 1 */
void coop_set_enemy_health(int percent); /* "enemy_health 100..400": enemy health in two-player play, 100 = original */
void coop_scale_damage(Cpu *c);
void coop_health_stats(unsigned long *raw, unsigned long *applied);
void coop_set_join(int on);            /* "join on|off": Start on the other controller brings player 2 into a one-player game */
void coop_before_life_loss(Cpu *c);  /* just before the lives counter is decremented */
void coop_mark_begin(Cpu *c);        /* around the ship's sprite draw: flag player 2's sprites */
void coop_mark_end(Cpu *c);

enum { CAM_P1, CAM_LEAD, CAM_AVERAGE, CAM_STEADY, CAM_COUNT };
extern int g_coop_cam;               /* which ship(s) the stage camera follows */
const char *coop_cam_name(void);
void coop_cam_set(const char *name); /* "p1", "lead" or "average" */
void coop_cam_next(void);            /* cycle (F5) */
uint16_t coop_title_blink_line(void);
void coop_enemy_target(Cpu *c);      /* enemy loop: pick the target for this enemy (02:C4E4) */
void coop_enemy_target_end(Cpu *c);  /* enemy loop tail (02:C4F1): put the positions back */
int coop_aim_active(void);
int coop_aim_in_turn(void);
extern unsigned g_coop_aim_swaps, g_coop_aim_p2, g_coop_aim_leaks;
void coop_title_menu(Cpu *c);        /* title screen: three-item menu (replaces the pad part of 00:B8C1) */
void coop_title_select(Cpu *c);      /* title screen: Start pressed */
void coop_cam_before(Cpu *c);
void coop_cam_after(Cpu *c);
void coop_on_oam_upload(void);       /* from hw.c when the sprite list goes to the video chip */
void coop_reset(void);

/* test harness */
void coop_p2_pos(uint16_t *x, uint16_t *y);
void coop_p2_force_weapon(int type);
int  coop_p2_state(void);
int  coop_p2_shots(void);
int  coop_skip_hud(void);
void coop_draw_overlay(uint8_t *rgba512x480);   /* player 2's weapon icons, painted on the finished frame */
void coop_wsel_count(Cpu *c);
int  coop_wsel_done(Cpu *c);
int  coop_wsel_p1_done(Cpu *c);
int  coop_turbo(void);

/* for the achievement code (ach.c) */
extern unsigned g_ship_losses[3];     /* ships lost so far: [1] player 1, [2] player 2 */
int  coop_in_p2(void);                /* player 2's turn is running (its memory is swapped into the game's) */
int  coop_p2_present(void);           /* player 2 is flying in this stage */
int  coop_enemy_health_percent(void); /* 100 = original; only used in two-player play */
uint16_t coop_p2_word(uint16_t addr); /* a word of player 2's private context ($0322, $0330...) */
#endif
