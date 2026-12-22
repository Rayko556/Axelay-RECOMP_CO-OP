#ifndef ACH_H
#define ACH_H
/* Recomp Achievements for the Axelay recompilation (see ach.c).
 * Every call does nothing unless RecompLauncher started the game (or RL_ACH_TEST is set for testing). */
void ach_start(void);    /* once, after the ROM is loaded */
void ach_frame(void);    /* once per frame, at the end of the frame (player 1's context in place) */
void ach_mark(void);     /* F6 with ACHLOG=1: print the stage position, for measuring the stretches */
void ach_stop(void);     /* at exit */
#endif
