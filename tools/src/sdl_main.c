/* sdl_main.c - window, sound and controls for the recompiled Axelay.
 *
 *   axelay.exe ["Axelay (USA).sfc"]
 *
 * Controls come from axelay_controls.txt (written with defaults on the first run; edit it
 * to remap keys and controller buttons). F11 = fullscreen, Esc = quit.
 * Game controllers: the first two are players 1 and 2; the left stick works as the D-pad.
 */
#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define MAKE_DIR(p) _mkdir(p)
#else
#include <unistd.h>
#define MAKE_DIR(p) mkdir((p), 0777)
#endif
#include "hw.h"
#include "coop.h"
#include "ach.h"

#define AUDIO_RATE 48000
#define SNES_FPS 60.0988

static SDL_Window *g_win;
static SDL_Renderer *g_ren;
static SDL_Texture *g_tex;
static SDL_AudioDeviceID g_audio;
static int16_t g_abuf[AUDIO_RATE / 50 * 2];
static uint8_t g_pix[512 * 480 * 4];
static Uint64 g_freq, g_next;
static SDL_GameController *g_pads[2];      /* the controller each player uses (NULL = none) */
static int g_fullscreen;
extern int g_ppu_alt_tint;

/* which device drives each player (set by "p1_input" / "p2_input" in the controls file) */
enum { IN_AUTO, IN_KEYBOARD, IN_PAD1, IN_PAD2 };
static int g_input_mode[2];
static int g_hw_up;                       /* the emulator exists: only then may buttons be touched */
static int input_mode_from(const char *s) {
    if (strstr(s, "keyboard")) return IN_KEYBOARD;
    if (strstr(s, "controller1") || strstr(s, "pad1")) return IN_PAD1;
    if (strstr(s, "controller2") || strstr(s, "pad2")) return IN_PAD2;
    return IN_AUTO;
}
static int kb_active(int player) { return g_input_mode[player - 1] == IN_AUTO || g_input_mode[player - 1] == IN_KEYBOARD; }

static void quit_now(int code) {
    ach_stop();
    if (g_audio) { SDL_PauseAudioDevice(g_audio, 1); SDL_CloseAudioDevice(g_audio); }
    if (g_tex) SDL_DestroyTexture(g_tex);
    if (g_ren) SDL_DestroyRenderer(g_ren);
    if (g_win) SDL_DestroyWindow(g_win);
    SDL_Quit();
    exit(code);
}

/* ---- controls: read from axelay_controls.txt (created with defaults on first run) ---- */
typedef struct { int key; int player; int button; } KeyBind;
typedef struct { int pad_button; int button; } PadBind;
static KeyBind g_keys[96];
static int g_nkeys;
static PadBind g_pads_map[32];
static int g_npads;

static const char *BTN_NAMES[] = {"A", "B", "SELECT", "START", "UP", "DOWN", "LEFT", "RIGHT", "X", "Y", "L", "R"};

static int button_from_name(const char *n) {
    for (int i = 0; i < 12; i++) if (SDL_strcasecmp(n, BTN_NAMES[i]) == 0) return i;
    return -1;
}

static const char DEFAULT_CONTROLS[] =
    "# Axelay controls. One binding per line.\n"
    "#   key  <player 1|2> <keyboard key name> <SNES button>\n"
    "#   pad  <controller button name> <SNES button>      (applies to every controller)\n"
    "# SNES buttons: A B X Y L R START SELECT UP DOWN LEFT RIGHT\n"
    "# Keyboard key names are SDL names, e.g. Z, Return, Right Shift, Left, Keypad 4.\n"
    "# Controller button names: a b x y back start leftshoulder rightshoulder dpup dpdown dpleft dpright\n"
    "# The left stick always acts as the D-pad.\n"
    "#   cpu_speed <number>    1.0 = original speed (including the original's slowdown when the\n"
    "#                         screen is busy); 2.0 = twice as fast, so much less slowdown.\n"
    "cpu_speed 1.0\n"
    "#   coop on|off           start with two-player co-op switched on (F2 switches it during play)\n"
    "coop off\n"
    "#   coopcam p1|lead|average|steady   what the camera follows in co-op (F5 switches it during play); steady is the default\n"
    "#       p1       player 1 alone sets the scroll, as in a one-player game\n"
    "#       lead     whichever player is pushing hardest sets the scroll (default)\n"
    "#       average  both players' pushes are averaged\n"
    "#       steady   stage 4's rules on stages 1 and 3 too: the camera follows the middle of the two ships and nobody is dragged by the other's push\n"
    "coopcam steady\n"
    "#   p2hits on|off         whether enemies can hit player 2 (off = player 2 cannot be hurt; F3 switches it during play)\n"
    "p2hits on\n"
    "#   join on|off           during a one-player game, Start on the other controller (or the player 2 Start key) brings\n"
    "#                         player 2 in for one spare ship (nothing happens with no spare ship)\n"
    "join on\n"
    "#   enemy_health 100..400  enemy health while two players are flying, in percent (100 = as in the original game;\n"
    "#                         150 = half as many more hits, 200 = twice as many). One player alone is never changed.\n"
    "enemy_health 100\n"
    "#   p2tint on|off         player 2's ship in blue (F4 switches it during play)\n"
    "p2tint on\n"
    "#   p1_input / p2_input   auto | keyboard | controller1 | controller2\n"
    "#       auto: the first free controller, and the keyboard keys below are active too (default)\n"
    "#       keyboard: only the keyboard keys below.  controller1/2: only that controller (in the order Windows lists them)\n"
    "p1_input auto\n"
    "p2_input auto\n"
    "key 1 Z B\nkey 1 X A\nkey 1 A Y\nkey 1 S X\nkey 1 Q L\nkey 1 W R\n"
    "key 1 Return START\nkey 1 Right Shift SELECT\nkey 1 Backspace SELECT\n"
    "key 1 Up UP\nkey 1 Down DOWN\nkey 1 Left LEFT\nkey 1 Right RIGHT\n"
    "# player 2 on the keyboard (for testing without a second controller)\n"
    "key 2 K B\nkey 2 L A\nkey 2 J Y\nkey 2 I X\nkey 2 U L\nkey 2 O R\n"
    "key 2 Keypad Enter START\nkey 2 Keypad . SELECT\n"
    "key 2 Keypad 8 UP\nkey 2 Keypad 5 DOWN\nkey 2 Keypad 4 LEFT\nkey 2 Keypad 6 RIGHT\n"
    "pad a B\npad b A\npad x Y\npad y X\npad leftshoulder L\npad rightshoulder R\n"
    "pad back SELECT\npad start START\npad dpup UP\npad dpdown DOWN\npad dpleft LEFT\npad dpright RIGHT\n";

/* Where the controls file lives: next to the program, or in RECOMPLAUNCHER_DATA when RecompLauncher starts the game
 * (that folder survives updates). Without the variable nothing changes. */
static const char *controls_path(void) {
    static char path[1100];
    if (!path[0]) {
        const char *d = getenv("RECOMPLAUNCHER_DATA");
        if (d && *d) snprintf(path, sizeof path, "%s/axelay_controls.txt", d);
        else snprintf(path, sizeof path, "axelay_controls.txt");
    }
    return path;
}

/* with RecompLauncher: keep the game's messages in <data>/logs/axelay.log (the last two runs), for crash reports */
static void redirect_log(void) {
    const char *d = getenv("RECOMPLAUNCHER_DATA");
    if (!d || !*d) return;
    char dir[1100], cur[1200], prev[1200];
    snprintf(dir, sizeof dir, "%s/logs", d);
    MAKE_DIR(d);
    MAKE_DIR(dir);
    snprintf(cur, sizeof cur, "%s/axelay.log", dir);
    snprintf(prev, sizeof prev, "%s/axelay.prev.log", dir);
    remove(prev);
    rename(cur, prev);
    if (!freopen(cur, "w", stderr)) { /* no log, the game still runs */ }
    setvbuf(stderr, NULL, _IONBF, 0);
}

/* one setting as it is written in the controls file ("coopcam steady"); 1 when it was one */
static int apply_setting(const char *line) {
    if (strncmp(line, "enemy_health ", 13) == 0) {
        coop_set_enemy_health(atoi(line + 13));
    } else if (strncmp(line, "join ", 5) == 0) {
        coop_set_join(strstr(line + 5, "on") != NULL);
    } else if (strncmp(line, "p2hits ", 7) == 0) {
        g_coop_hits = (strstr(line + 7, "on") != NULL);
    } else if (strncmp(line, "p2tint ", 7) == 0) {
        g_ppu_alt_tint = (strstr(line + 7, "on") != NULL);
    } else if (strncmp(line, "p1_input ", 9) == 0) {
        g_input_mode[0] = input_mode_from(line + 9);
    } else if (strncmp(line, "p2_input ", 9) == 0) {
        g_input_mode[1] = input_mode_from(line + 9);
    } else if (strncmp(line, "coopcam ", 8) == 0) {
        coop_cam_set(line + 8);
    } else if (strncmp(line, "coop ", 5) == 0) {
        g_coop = (strstr(line + 5, "on") != NULL);
    } else if (strncmp(line, "cpu_speed ", 10) == 0) {
        hw_set_cpu_speed(atof(line + 10));
    } else {
        return 0;
    }
    return 1;
}

/* command-line options (RecompLauncher passes the player's picks this way); they win over the controls file.
 * Returns the ROM path: the first argument that is not an option or an option's value. */
static const char *CLI_OPTS[][2] = { {"--coopcam", "coopcam"}, {"--enemy-health", "enemy_health"}, {"--p2hits", "p2hits"},
                                     {"--join", "join"}, {"--p2tint", "p2tint"} };
static const char *cli_rom_path(int argc, char **argv) {
    const char *rom = NULL;
    for (int i = 1; i < argc; i++) {
        int took = 0;
        for (size_t k = 0; k < sizeof CLI_OPTS / sizeof CLI_OPTS[0] && !took; k++) {
            size_t n = strlen(CLI_OPTS[k][0]);
            if (strncmp(argv[i], CLI_OPTS[k][0], n) == 0 && (argv[i][n] == '=' || argv[i][n] == 0)) took = argv[i][n] == '=' ? 1 : 2;
        }
        if (took == 2) i++;
        if (!took && !rom && strncmp(argv[i], "--", 2) != 0) rom = argv[i];
    }
    return rom;
}
static void apply_cli(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        for (size_t k = 0; k < sizeof CLI_OPTS / sizeof CLI_OPTS[0]; k++) {
            size_t n = strlen(CLI_OPTS[k][0]);
            if (strncmp(argv[i], CLI_OPTS[k][0], n) != 0) continue;
            const char *val = argv[i][n] == '=' ? argv[i] + n + 1 : (argv[i][n] == 0 && i + 1 < argc ? argv[i + 1] : NULL);
            if (!val) continue;
            char line[200];
            snprintf(line, sizeof line, "%s %s", CLI_OPTS[k][1], val);
            apply_setting(line);
        }
    }
}

static void load_controls(void) {
    FILE *f = fopen(controls_path(), "rb");
    if (!f) {
        f = fopen(controls_path(), "wb");
        if (f) { fwrite(DEFAULT_CONTROLS, 1, sizeof DEFAULT_CONTROLS - 1, f); fclose(f); }
        f = fopen(controls_path(), "rb");
    }
    char text[8192];
    size_t n = 0;
    if (f) { n = fread(text, 1, sizeof text - 1, f); fclose(f); }
    else { n = sizeof DEFAULT_CONTROLS - 1; memcpy(text, DEFAULT_CONTROLS, n); }
    text[n] = 0;
    char *line = text;
    while (line && *line) {
        char *next = strchr(line, '\n');
        if (next) *next++ = 0;
        char *cr = strchr(line, '\r'); if (cr) *cr = 0;
        while (*line == ' ' || *line == '\t') line++;
        if (apply_setting(line)) {
            /* handled */
        } else if (*line && *line != '#') {
            char *last = strrchr(line, ' ');
            if (strncmp(line, "key ", 4) == 0 && last && g_nkeys < 96) {
                int player = line[4] == '2' ? 2 : 1;
                *last = 0;
                char *name = line + 6;
                int btn = button_from_name(last + 1);
                if (strcmp(name, "Keypad Period") == 0) name = "Keypad .";   /* older default files used this spelling; SDL's name is "Keypad ." */
                SDL_Keycode k = SDL_GetKeyFromName(name);
                if (btn >= 0 && k != SDLK_UNKNOWN) { g_keys[g_nkeys].key = k; g_keys[g_nkeys].player = player; g_keys[g_nkeys].button = btn; g_nkeys++; }
                else fprintf(stderr, "controls: could not understand \"%s\"\n", line);
            } else if (strncmp(line, "pad ", 4) == 0 && last && g_npads < 32) {
                *last = 0;
                int btn = button_from_name(last + 1);
                int pb = SDL_GameControllerGetButtonFromString(line + 4);
                if (btn >= 0 && pb != SDL_CONTROLLER_BUTTON_INVALID) { g_pads_map[g_npads].pad_button = pb; g_pads_map[g_npads].button = btn; g_npads++; }
                else fprintf(stderr, "controls: could not understand \"%s\"\n", line);
            }
        }
        line = next;
    }
}

static int pad_to_button(Uint8 b) {
    for (int i = 0; i < g_npads; i++) if (g_pads_map[i].pad_button == b) return g_pads_map[i].button;
    return -1;
}

static int pad_slot_of(SDL_JoystickID id) {
    for (int p = 0; p < 2; p++)
        if (g_pads[p] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(g_pads[p])) == id) return p;
    return -1;
}

/* every opened controller, in the order Windows lists them */
#define MAXPADS 8
static SDL_GameController *g_all[MAXPADS];
static int g_nall;

static int all_index_of(SDL_JoystickID id) {
    for (int i = 0; i < g_nall; i++)
        if (SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(g_all[i])) == id) return i;
    return -1;
}

/* decide which controller each player uses: explicit choices (controller1 / controller2) first, then the
 * players on "auto" take the next free controller, first one = player 1 */
static void assign_pads(void) {
    int used[MAXPADS] = {0};
    SDL_GameController *old[2] = { g_pads[0], g_pads[1] };
    g_pads[0] = g_pads[1] = NULL;
    for (int p = 0; p < 2; p++) {
        int idx = g_input_mode[p] == IN_PAD1 ? 0 : g_input_mode[p] == IN_PAD2 ? 1 : -1;
        if (idx >= 0 && idx < g_nall) { g_pads[p] = g_all[idx]; used[idx] = 1; }
    }
    for (int p = 0; p < 2; p++) {
        if (g_input_mode[p] != IN_AUTO) continue;
        for (int i = 0; i < g_nall; i++) if (!used[i]) { g_pads[p] = g_all[i]; used[i] = 1; break; }
    }
    for (int p = 0; p < 2; p++) {
        if (old[p] == g_pads[p]) continue;
        if (g_hw_up) for (int b = 0; b < 12; b++) hw_set_button(p + 1, b, 0);   /* let go of everything */
        if (g_pads[p]) fprintf(stderr, "controller -> player %d\n", p + 1);
    }
}

static void open_pads(void) {
    for (int i = 0; i < SDL_NumJoysticks(); i++) {
        if (!SDL_IsGameController(i)) continue;
        if (all_index_of(SDL_JoystickGetDeviceInstanceID(i)) >= 0 || g_nall >= MAXPADS) continue;
        SDL_GameController *gc = SDL_GameControllerOpen(i);
        if (gc) g_all[g_nall++] = gc;
    }
    assign_pads();
}

static void close_pad(SDL_JoystickID id) {
    int i = all_index_of(id);
    if (i < 0) return;
    SDL_GameControllerClose(g_all[i]);
    for (int k = i; k < g_nall - 1; k++) g_all[k] = g_all[k + 1];
    g_nall--;
    fprintf(stderr, "a controller was removed\n");
    assign_pads();
}

static int pad_player(SDL_JoystickID id) {
    int p = pad_slot_of(id);
    return p >= 0 ? p + 1 : 0;
}

static void pump_events(void) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        switch (e.type) {
        case SDL_QUIT:
            quit_now(0);
            break;
        case SDL_KEYDOWN:
            if (e.key.repeat) break;
            if (e.key.keysym.sym == SDLK_ESCAPE) quit_now(0);
            if (e.key.keysym.sym == SDLK_F2) { g_coop = !g_coop; if (!g_coop) coop_reset(); }            /* co-op on/off */
            if (e.key.keysym.sym == SDLK_F6) ach_mark();                                                   /* measuring aid (ACHLOG=1) */
            if (e.key.keysym.sym == SDLK_F5) coop_cam_next();                                            /* camera mode */
            if (e.key.keysym.sym == SDLK_F3) g_coop_hits = !g_coop_hits;                                /* player 2 can be hit */
            if (e.key.keysym.sym == SDLK_F4) g_ppu_alt_tint = !g_ppu_alt_tint;   /* player 2 in blue */
            if (e.key.keysym.sym == SDLK_F11) {
                g_fullscreen = !g_fullscreen;
                SDL_SetWindowFullscreen(g_win, g_fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
            } else {
                for (int i = 0; i < g_nkeys; i++)
                    if (g_keys[i].key == e.key.keysym.sym && kb_active(g_keys[i].player)) hw_set_button(g_keys[i].player, g_keys[i].button, 1);
            }
            break;
        case SDL_KEYUP:
            for (int i = 0; i < g_nkeys; i++)
                if (g_keys[i].key == e.key.keysym.sym && kb_active(g_keys[i].player)) hw_set_button(g_keys[i].player, g_keys[i].button, 0);
            break;
        case SDL_CONTROLLERAXISMOTION: {
            int p = pad_player(e.caxis.which);
            if (p && (e.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX || e.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY)) {
                int v = e.caxis.value;
                if (e.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX) { hw_set_button(p, BTN_LEFT, v < -12000); hw_set_button(p, BTN_RIGHT, v > 12000); }
                else { hw_set_button(p, BTN_UP, v < -12000); hw_set_button(p, BTN_DOWN, v > 12000); }
            }
            break;
        }
        case SDL_CONTROLLERBUTTONDOWN:
        case SDL_CONTROLLERBUTTONUP: {
            int p = pad_player(e.cbutton.which), b = pad_to_button(e.cbutton.button);
            if (p && b >= 0) hw_set_button(p, b, e.type == SDL_CONTROLLERBUTTONDOWN);
            break;
        }
        case SDL_CONTROLLERDEVICEADDED:
            open_pads();
            break;
        case SDL_CONTROLLERDEVICEREMOVED:
            close_pad(e.cdevice.which);
            break;
        default:
            break;
        }
    }
}

static void frame_cb(Cpu *c) {
    (void)c;
    pump_events();
    ach_frame();              /* Recomp Achievements: does nothing unless RecompLauncher started the game */

    /* show the real frame rate in the title bar */
    {
        static Uint32 last_ms; static int frames;
        frames++;
        Uint32 now_ms = SDL_GetTicks();
        if (now_ms - last_ms >= 1000) {
            char title[128], cam[40] = "";
            if (g_coop) snprintf(cam, sizeof cam, " - camera: %s", coop_cam_name());
            snprintf(title, sizeof title, "Axelay (recompiled) - %d fps%s%s%s", frames,
                     g_coop ? " - co-op" : "", cam, (g_coop && !g_coop_hits) ? " (player 2 cannot be hit)" : "");
            SDL_SetWindowTitle(g_win, title);
            frames = 0; last_ms = now_ms;
        }
    }

    /* sound */
    int want = AUDIO_RATE / 60;
    hw_get_samples(g_abuf, want);
    if (coop_turbo()) { g_next = 0; return; }       /* weapon select reloading for player 2: run on without showing it */
    if (SDL_GetQueuedAudioSize(g_audio) <= (Uint32)(want * 4 * 6))
        SDL_QueueAudio(g_audio, g_abuf, (Uint32)(want * 4));

    /* picture */
    hw_get_pixels(g_pix);
    SDL_UpdateTexture(g_tex, NULL, g_pix, 512 * 4);
    SDL_RenderClear(g_ren);
    SDL_RenderCopy(g_ren, g_tex, NULL, NULL);
    SDL_RenderPresent(g_ren);

    /* keep to the real console's frame rate */
    Uint64 now = SDL_GetPerformanceCounter();
    if (g_next == 0) g_next = now;
    g_next += (Uint64)((double)g_freq / SNES_FPS);
    if (now < g_next) {
        Uint64 ms = (g_next - now) * 1000 / g_freq;
        if (ms > 1) SDL_Delay((Uint32)(ms - 1));
        while (SDL_GetPerformanceCounter() < g_next) { /* spin the last millisecond */ }
    } else if (now > g_next + g_freq / 10) {
        g_next = now;                      /* fell far behind: resync instead of racing */
    }
}

static void on_trap(uint32_t addr, const char *what) {
    char msg[400], where[200];
    shadow_describe(where, sizeof where);
    snprintf(msg, sizeof msg, "The game reached code that was never translated (%s at %02X:%04X).\n"
             "The last instruction that ran was at %06X.\n%s\nPlease send this message.",
             what, (unsigned)(addr >> 16), (unsigned)(addr & 0xFFFF), (unsigned)g_last_pc, where);
    fprintf(stderr, "%s\n", msg);
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Axelay", msg, g_win);
    quit_now(2);
}

static uint32_t crc32_buf(const uint8_t *p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) { c ^= p[i]; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u))); }
    return ~c;
}

int main(int argc, char **argv) {
    SDL_SetMainReady();
    redirect_log();
    const char *path = cli_rom_path(argc, argv);
    if (!path) path = "Axelay (USA).sfc";
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "Cannot open ROM: %s\n", path); return 1; }
    uint8_t *rom = malloc(0x800000);
    size_t len = fread(rom, 1, 0x800000, f);
    fclose(f);

    {   /* keep axelay_controls.txt and game_log.txt next to axelay.exe, whatever folder a launcher starts us from
         * (the ROM was opened above, relative to the caller, so a relative ROM path still works) */
        char *base = SDL_GetBasePath();
        if (base) {
#ifdef _WIN32
            if (_chdir(base) != 0) { /* stay where we are */ }
#else
            if (chdir(base) != 0) { /* stay where we are */ }
#endif
            SDL_free(base);
        }
    }

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) != 0) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    if (!getenv("AXELAY_NOCHECK")) {        /* the translated game only fits the clean USA ROM: say so instead of crashing */
        const uint8_t *r = rom; size_t n = len;
        if (n == 0x100000 + 512) { r += 512; n -= 512; }      /* copier header */
        uint32_t crc = n == 0x100000 ? crc32_buf(r, n) : 0;
        if (crc != 0xF812B533u) {
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Axelay",
                "This game was built for the clean Axelay (USA) ROM (checksum F812B533), and the file you gave it is not that ROM.\n\n"
                "Use the launcher's \"Load ROM file\" button to pick the right file.", NULL);
            SDL_Quit();
            return 1;
        }
    }
    g_win = SDL_CreateWindow("Axelay (recompiled)", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                             768, 720, SDL_WINDOW_RESIZABLE);
    if (!g_win) { fprintf(stderr, "Window failed: %s\n", SDL_GetError()); return 1; }
    g_ren = SDL_CreateRenderer(g_win, -1, SDL_RENDERER_ACCELERATED);
    if (!g_ren) g_ren = SDL_CreateRenderer(g_win, -1, SDL_RENDERER_SOFTWARE);
    if (!g_ren) { fprintf(stderr, "Renderer failed: %s\n", SDL_GetError()); return 1; }
    SDL_RenderSetLogicalSize(g_ren, 512, 480);
    g_tex = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_RGBX8888, SDL_TEXTUREACCESS_STREAMING, 512, 480);
    if (!g_tex) { fprintf(stderr, "Texture failed: %s\n", SDL_GetError()); return 1; }

    SDL_AudioSpec want, have;
    SDL_memset(&want, 0, sizeof want);
    want.freq = AUDIO_RATE;
    want.format = AUDIO_S16;
    want.channels = 2;
    want.samples = 1024;
    want.callback = NULL;
    g_audio = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (g_audio) SDL_PauseAudioDevice(g_audio, 0);
    else fprintf(stderr, "No audio device: %s (continuing without sound)\n", SDL_GetError());
    load_controls();          /* it says which player uses which device */
    apply_cli(argc, argv);    /* options from the command line win over the file */

    if (!hw_init(rom, len)) { fprintf(stderr, "Could not load ROM\n"); quit_now(1); }
    g_hw_up = 1;
    open_pads();              /* after hw_init: assigning controllers lets go of buttons in the emulator */
    free(rom);
    Cpu c;
    hw_start_cpu(&c);
    ach_start();
    uint32_t reset = hw_bus_read(0x00FFFC) | (hw_bus_read(0x00FFFD) << 8);

    g_freq = SDL_GetPerformanceFrequency();
    g_trap_cb = on_trap;
    g_frame_cb = frame_cb;
    call_addr(&c, reset);      /* the game never returns; frames are driven from the CPU hook */
    quit_now(0);
    return 0;
}
