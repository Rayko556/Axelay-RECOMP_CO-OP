/* hw.h - the SNES hardware around the recompiled CPU.
 *
 * The CPU side is our translated C. Everything else (memory map, video chip,
 * sound chip, DMA/HDMA, joypads, multiplier/divider, timers) is LakeSnes
 * (third_party/lakesnes, MIT license) running beside it.
 */
#ifndef HW_H
#define HW_H

#include <stddef.h>
#include <stdint.h>
#include "snes_cpu.h"

extern int g_hw_active;                 /* nonzero once hw_init() succeeded */
uint8_t hw_bus_read(uint32_t addr24);   /* used by rd8() */
void hw_bus_write(uint32_t addr24, uint8_t v);

int hw_init(const uint8_t *rom, size_t len);   /* 1 on success */
void hw_start_cpu(Cpu *c);                     /* power-on state for the recompiled CPU */
void hw_tick(Cpu *c, int master_cycles);       /* advance hardware, deliver NMI/IRQ */
void hw_set_cpu_speed(double speed);          /* 1.0 = original speed (with its slowdown), 2.0 = twice as fast */
void hw_wai(Cpu *c);                           /* WAI: run until the next interrupt */

/* video / audio / input for a frontend */
extern unsigned g_hw_frames;
extern int g_hw_free_time;   /* 1 = emulated time stands still (used for player 2's turn) */
extern uint32_t g_last_pc;
extern unsigned short g_nmi_dur[200000]; extern unsigned long g_nmi_dur_n;
extern unsigned long g_nmi_runs, g_nmi_lines_total, g_nmi_lines_max, g_nmi_over_vblank, g_nmi_nested;
extern unsigned long g_instr_nmi, g_instr_main, g_instr_irq;                     /* address of the last instruction run */
extern void (*g_frame_cb)(Cpu *c);             /* called once per finished frame */
void hw_get_pixels(uint8_t *rgba512x480);      /* 4 bytes/pixel, see hw.c for byte order */
void hw_get_samples(int16_t *stereo, int samples_per_frame);
void hw_set_button(int player, int button, int pressed);
void hw_dump_state(const char *path);
void hw_dump_coverage(const char *path);
extern uint8_t g_ram_touched[0x2000]; extern uint32_t g_ram_lastw[0x2000];
uint8_t hw_peek_wram(uint32_t offset);
void hw_vram_poke(uint16_t addr, uint16_t v);   /* write one word of video memory directly */
uint16_t hw_vram_word(uint16_t addr);
uint16_t hw_cgram(int index);
void hw_ppu_report(unsigned frame);   /* test aid */
uint16_t hw_bg_tile_base(int layer);
int hw_brightness(void);
uint8_t hw_bus_peek(uint32_t addr24);   /* read through the memory map (ROM tables) */
void hw_poke_wram(uint32_t offset, uint8_t v);

enum { BTN_A, BTN_B, BTN_SELECT, BTN_START, BTN_UP, BTN_DOWN, BTN_LEFT, BTN_RIGHT,
       BTN_X, BTN_Y, BTN_L, BTN_R };

#endif
