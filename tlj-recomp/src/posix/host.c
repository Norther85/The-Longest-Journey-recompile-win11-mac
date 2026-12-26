/*
 * The Longest Journey - static recompilation host for the Mac.
 *
 * The Windows program (src/runtime/host.c) and this one run the same lifted
 * code. posix.h says how this one differs; the command line is the same:
 *
 *   build-mac/tlj                 dry run: map, bind, check every import
 *   build-mac/tlj --attach        the same, then the DLLs' DllMain (their
 *                                 static constructors); game.exe is not entered
 *   build-mac/tlj --run           play, in a window (F9 to F12)
 *   build-mac/tlj --run --headless --shot 10 a.bmp    the same with no window,
 *                                 with a picture after 10 s
 *
 * The game's thread is the process's first one: on a Mac only that one may own
 * a window. The toolkit's screen.c shows the picture and takes the input from
 * inside the game's own message loop.
 *
 * Folders. In development the program is in tlj-recomp/build-mac, and finds
 * ../game and ../work-mac/rebased. In an application they are in the bundle's
 * Resources/<language>/, which stays as it was made: what the game writes
 * (saves, preferences.ini) goes to ~/Library/Application Support/The Longest
 * Journey/<language>/, by the toolkit's overlay.
 */
#include <errno.h>
#include <execinfo.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include <SDL2/SDL.h>

#include "host.h"
#include "posix.h"

/* ---- the language ---------------------------------------------------------
 * The Polish release has its own build of the engine DLLs, so its own lift, and
 * so it is a program of its own, tlj-pl, over the same sources. */
#ifdef TLJ_PL
#define LANG "pl"
#define GAME_DIR "game-pl"
#define IMAGE_DIR "work-mac/pl/rebased"
#define TEST_DIR "work-mac/game-test-pl"
#else
#define LANG "en"
#define GAME_DIR "game"
#define IMAGE_DIR "work-mac/rebased"
#define TEST_DIR "work-mac/game-test"
#endif
#define TITLE "The Longest Journey"

enum { DRY_RUN, ATTACH, RUN };
static int  g_mode = DRY_RUN, g_headless;
static char g_exe[1024], g_exe_dir[1024], g_game_dir[1024], g_image_dir[1024], g_data_dir[1024], g_start_dir[1024];
static int  g_app;                                   /* started from an application's bundle */
static char **g_argv;
static uint64_t g_start_ns;                          /* when the game was entered */
static double seconds(void) { return g_start_ns ? (double)(hle_mono_ns() - g_start_ns) / 1e9 : 0; }

/* ---- the ini ---------------------------------------------------------------
 * tlj_recomp.ini, as beside the Windows program: [game] language, [display]
 * scale, vivid, bars, fullscreen. */

static void ini_path(char *out, size_t n) { snprintf(out, n, "%s/tlj_recomp.ini", g_app ? g_data_dir : g_exe_dir); }

/* The file's lines go through fn(section, key, value); it may be missing. */
static void ini_get(const char *section, const char *key, char *out, size_t n) {
    char path[1100], line[512], now[64] = "";
    ini_path(path, sizeof path);
    FILE *f = fopen(path, "r");
    while (f && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *eq = strchr(line, '=');
        if (line[0] == '[') { line[strcspn(line, "]")] = 0; snprintf(now, sizeof now, "%s", line + 1); continue; }
        if (!eq || strcasecmp(now, section)) continue;
        *eq = 0;
        for (char *e = eq; e > line && (e[-1] == ' ' || e[-1] == '\t'); ) *--e = 0;
        if (strcasecmp(line, key)) continue;
        snprintf(out, n, "%s", eq + 1 + strspn(eq + 1, " \t"));
        break;
    }
    if (f) fclose(f);
}
static void ini_set(const char *section, const char *key, const char *value) {
    char path[1100], tmp[1110], line[512], now[64] = "";
    int done = 0;
    ini_path(path, sizeof path);
    snprintf(tmp, sizeof tmp, "%s.new", path);
    FILE *in = fopen(path, "r"), *out = fopen(tmp, "w");
    if (!out) { fprintf(stderr, "[ini] cannot write %s\n", tmp); if (in) fclose(in); return; }
    while (in && fgets(line, sizeof line, in)) {
        line[strcspn(line, "\r\n")] = 0;
        size_t k = strlen(key);
        if (line[0] == '[') {
            if (!done && !strcasecmp(now, section)) fprintf(out, "%s=%s\n", key, value), done = 1;
            snprintf(now, sizeof now, "%s", line + 1);
            now[strcspn(now, "]")] = 0;
        } else if (!strcasecmp(now, section) && !strncasecmp(line, key, k) && line[k + strspn(line + k, " \t")] == '=') {
            if (!done) fprintf(out, "%s=%s\n", key, value);
            done = 1;
            continue;
        }
        fprintf(out, "%s\n", line);
    }
    if (!done && strcasecmp(now, section)) fprintf(out, "[%s]\n", section);
    if (!done) fprintf(out, "%s=%s\n", key, value);
    if (in) fclose(in);
    if (fclose(out) || rename(tmp, path)) fprintf(stderr, "[ini] cannot write %s: %s\n", path, strerror(errno));
}

/* ---- text the game shows, for the Mac ---------------------------------------
 * It is in the release's own code page: 1252, or 1250 in the Polish one. */
static void to_utf8(const char *s, char *out, size_t n) {
#ifdef TLJ_PL
    static const struct { uint8_t c; uint16_t u; } pl[] = {
        { 0x8C, 0x15A }, { 0x8F, 0x179 }, { 0x9C, 0x15B }, { 0x9F, 0x17A }, { 0xA3, 0x141 }, { 0xA5, 0x104 }, { 0xAF, 0x17B },
        { 0xB3, 0x142 }, { 0xB9, 0x105 }, { 0xBF, 0x17C }, { 0xC6, 0x106 }, { 0xCA, 0x118 }, { 0xD1, 0x143 }, { 0xE6, 0x107 },
        { 0xEA, 0x119 }, { 0xF1, 0x144 } };
#endif
    size_t k = 0;
    for (const uint8_t *p = (const uint8_t *)(s ? s : ""); *p && k + 3 < n; p++) {
        uint32_t u = *p;
#ifdef TLJ_PL
        for (size_t i = 0; i < sizeof pl / sizeof pl[0]; i++) if (pl[i].c == *p) u = pl[i].u;
#endif
        if (u < 0x80) out[k++] = (char)u;
        else out[k++] = (char)(0xC0 | u >> 6), out[k++] = (char)(0x80 | (u & 0x3F));
    }
    out[k] = 0;
}

/* ---- the game's own fixes, as on Windows ------------------------------------ */

/* While macOS runs a loop of its own on this thread (a message, an open menu)
 * the game stands still, but its other threads go on: one of them mixes the
 * sound, and without it the last second of it is heard again and again. */
void mac_away(int on) {
    static int depth;
    if (on && !depth++) hle_block_begin();
    if (!on && depth && !--depth) hle_block_end();
}
static int ask(const SDL_MessageBoxData *d, int answer) {
    mac_away(1);
    SDL_ShowMessageBox(d, &answer);
    mac_away(0);
    return answer;
}
/* A message box is logged as well as shown: the game's errors are what a test
 * run needs to see, and it never puts one on the user's screen (yes, or OK). */
static void h_MessageBoxA(void) {                    /* (hwnd, text, caption, type) */
    char text[2048], title[256];
    uint32_t kind = A32(3) & 15;
    to_utf8(ASTR(1), text, sizeof text);
    to_utf8(ASTR(2), title, sizeof title);
    fprintf(stderr, "[messagebox] %s: %s\n", title, text);
    int yes_no = kind == 3 || kind == 4;             /* MB_YESNOCANCEL, MB_YESNO */
    int answer = yes_no ? 6 : 1;                     /* IDYES, IDOK */
    if (!g_headless) {
        SDL_MessageBoxButtonData ok[1] = { { SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "OK" } };
        SDL_MessageBoxButtonData okc[2] = { { SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 2, "Cancel" },
                                            { SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "OK" } };
        SDL_MessageBoxButtonData yn[2] = { { SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 7, "No" },
                                           { SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 6, "Yes" } };
        SDL_MessageBoxData d = { SDL_MESSAGEBOX_INFORMATION, hle_screen_sdl_window(), title[0] ? title : TITLE, text,
                                 yes_no || kind == 1 ? 2 : 1, yes_no ? yn : kind == 1 ? okc : ok, NULL };
        answer = ask(&d, answer);
    }
    RET(answer, 4);
}
static void h_OutputDebugStringA(void) {
    const char *s = ASTR(0);
    if (s) fprintf(stderr, "[dbg] %s%s", s, *s && s[strlen(s) - 1] == '\n' ? "" : "\n");
    RETV(1);
}
/* The game holds the pointer inside 0,0-640,480 of the screen and moves it
 * there. Its screen is a picture in our window: the player's pointer is not
 * its to hold.
 * Its yes/no box ("Are you sure...", 0x0041D5F0) holds it inside the box, and
 * is the only one to draw it then, inside the box. So the pointer is put there
 * once, when the box opens, and is the player's again. */
static struct { int left, top, right, bottom; uint32_t drawn_at; } g_box;
static int box_open(void) { return g_box.drawn_at && hle_ticks_ms() - g_box.drawn_at < 200; }
static void h_ClipCursor(void) {                     /* (rect), or NULL: anywhere */
    uint32_t r = A32(0);
    if (r && MEM32(r + 8) - MEM32(r) < 640 && !box_open()) {
        int x, y, was_x, was_y;
        g_box.left = (int)MEM32(r), g_box.top = (int)MEM32(r + 4), g_box.right = (int)MEM32(r + 8), g_box.bottom = (int)MEM32(r + 12);
        hle_input_position(&was_x, &was_y);
        x = was_x < g_box.left + 4 ? g_box.left + 4 : was_x > g_box.right - 28 ? g_box.right - 28 : was_x;
        y = was_y < g_box.top + 4 ? g_box.top + 4 : was_y > g_box.bottom - 32 ? g_box.bottom - 32 : was_y;
        if (x != was_x || y != was_y) {
            hle_input_cursor(x, y);
            if (hle_cursor_hook && SDL_GetMouseFocus()) hle_cursor_hook(x, y);   /* the Mac's own pointer, if it is over the window */
        }
    }
    RET(1, 1);
}
static void h_SetCursorPos(void) { RET(1, 2); }
/* The box draws itself and the pointer at every WM_PAINT (0x0041E2B0, in its
 * message map as the thunk 0x0040169F) and never says that it has, so the next
 * one comes at once: that is how its pointer moves. 120 times a second will do. */
void sub_0040169F(void);
static void box_paint(void) {
    sub_0040169F();
    g_box.drawn_at = hle_ticks_ms();
    hle_block_begin();
    usleep(8000);
    hle_block_end();
}
/* Beyond the box's right and lower edge nothing is left of that pointer: there
 * the window shows the Mac's own. */
static int mac_pointer(void) {
    int x, y;
    hle_input_position(&x, &y);
    return box_open() && (x > g_box.right - 6 || y > g_box.bottom - 6);
}

/* The game stops a voice, then asks it "still playing?" in a bare loop until it
 * is silent (0x0041C6A0, through vtable slot 0x3C: w_module's thunk 0x10403297,
 * which is S_Module's VoiceWrapper_t::IsPlaying). One guest thread runs at a
 * time here, so the loop took the machine from the threads that were to stop it.
 * The same voice asked about again at once now waits a millisecond, with the
 * machine given up. Only then: a scene asks about each of its sounds twice in
 * every frame, and a millisecond for each of those cost it a third of its
 * frames, and kept the loaders below from ever resting. */
void sub_10403297(void);
static volatile uint32_t g_waited_at;                /* when the game last waited for its other threads */
static void still_playing(void) {
    static uint32_t voice;
    static uint64_t asked_ns;
    static int again;
    uint32_t v = g_ecx;
    sub_10403297();
    if (!g_eax) return;
    again = v == voice && hle_mono_ns() - asked_ns < 200000 ? again + 1 : 0;
    if (again >= 4) {
        g_waited_at = hle_ticks_ms();
        hle_block_begin();
        usleep(1000);
        hle_block_end();
    }
    voice = v, asked_ns = hle_mono_ns();
}
/* The game's idle work (OnIdle, 0x0040D3A0, in the vtable as the thunk
 * 0x00401A82) is called for as long as no message waits, and does nothing but
 * look at the clock until half a step of the game's time has passed: a
 * processor core kept busy with looking. One that did no more than that is
 * followed by half a millisecond of rest, with the machine given up. */
void sub_00401A82(void);
static void idle(void) {
    uint64_t from = hle_mono_ns();
    sub_00401A82();
    if (hle_mono_ns() - from > 200000) return;       /* it drew a picture */
    hle_block_begin();
    usleep(500);
    hle_block_end();
}
recomp_func_t recomp_lookup_manual(uint32_t va) {
    return va == 0x10403297u ? still_playing : va == 0x00401A82u ? idle : va == 0x0040169Fu ? box_paint : NULL;
}

/* Two loader threads (w_module 0x104131CB, l_module 0x10603FBB) ask "stop?"
 * with WaitForSingleObject(h, 0) and look for something to load, in a loop that
 * never rests. The game gives them a low priority, which the machine lock does
 * not know: they took turns from the thread that draws. So a low-priority
 * thread's look waits up to a millisecond with the machine given up, except
 * while the game waits for something, when the loaders are what it waits for. */
static void h_WaitForSingleObject(void) {
    static recomp_func_t plain;
    if (!A32(1) && hle_thread_priority() < 0 && hle_ticks_ms() - g_waited_at > 100) {
        uint32_t h = A32(0);
        RET(hle_wait(1, &h, 0, 1), 2);
    }
    if (!plain) plain = toolkit_shim(win32hle_kernel32, "WaitForSingleObject");
    plain();
}

/* The game sleeps in two places only, both waiting for a file from the loaders
 * (w_module 0x1041451E, a saved game or a location's archive; l_module
 * 0x10603A42): they hurry then. Resting at every look, they took eight seconds
 * over a saved game. */
static void h_Sleep(void) {
    static recomp_func_t plain;
    if (!plain) plain = toolkit_shim(win32hle_kernel32, "Sleep");
    g_waited_at = hle_ticks_ms();
    plain();
}

/* While a movie plays, the game does nothing but ask BinkWait whether the next
 * frame is due: 350,000 times a second, a whole core of the Mac. While it is
 * not, each question takes half a millisecond, and the other threads run. */
static void h_BinkWait(void) {
    static recomp_func_t plain;
    if (!plain) plain = toolkit_shim(win32hle_bink, "_BinkWait@4");
    plain();
    if (!g_eax) return;
    hle_block_begin();
    usleep(500);
    hle_block_end();
}
/* The game judges the computer by its logo movie, 1402.bbb: if a tenth of the
 * frames it showed were skipped, it says so and keeps to its low resolution
 * movies from then on (0x100232AF). A tenth of fewer than ten frames is 0, and
 * 0 were skipped, so Esc in the first 0.7 s made a fast computer a slow one. */
static void h_BinkGetSummary(void) {                 /* (bink, summary): its tenth field is the frames shown */
    static recomp_func_t plain;
    uint32_t s = A32(1);
    if (!plain) plain = toolkit_shim(win32hle_bink, "_BinkGetSummary@8");
    plain();
    if (s && MEM32(s + 36) < 10) MEM32(s + 36) = 10;
}

static const win32hle_shim host_shims[] = {
    { "MessageBoxA", h_MessageBoxA }, { "OutputDebugStringA", h_OutputDebugStringA },
    { "ClipCursor", h_ClipCursor }, { "SetCursorPos", h_SetCursorPos },
    { "WaitForSingleObject", h_WaitForSingleObject }, { "Sleep", h_Sleep }, { "_BinkWait@4", h_BinkWait },
    { "_BinkGetSummary@8", h_BinkGetSummary },
    { 0, 0 }
};

/* GOG's installer writes HKCU\Software\Paper Sun\Roots (goggame-*.script); ours
 * is only unpacked. game.exe and l_module.dll read their folders there, and
 * fall back to c:\defaultroot\ without it. */
static void private_registry(const char *guest_dir) {
    static const char *names[] = { "Root", "Sound", "Fmv", "Levels", "Program", "Global", "Static" };
    for (int i = 0; i < 7; i++) {
        char v[1100];
        snprintf(v, sizeof v, "%s\\%s%s", guest_dir, i >= 5 ? names[i] : "", i >= 5 ? "\\" : "");
        hle_reg_set_string(0x80000001u, "Software\\Paper Sun\\Roots", names[i], v);
    }
}

/* ---- diagnostics ------------------------------------------------------------ */

/* Every address the game and MFC42 import is a function we can call, or data. */
static int check_entry(void) {
    if (recomp_lookup(mod_entry(MOD_GAME))) return 0;
    fprintf(stderr, "the entry point 0x%08X is not lifted\n", mod_entry(MOD_GAME));
    return 1;
}

static void where(void) {
    fprintf(stderr, "  in sub_%08X (%s), last import %s, %.1f s after the start\n", g_cur_func, mod_name_at(g_cur_func),
            g_cur_import ? g_cur_import : "none", seconds());
    fprintf(stderr, "  eax=%08X ebx=%08X ecx=%08X edx=%08X esi=%08X edi=%08X ebp=%08X esp=%08X\n",
            g_eax, g_ebx, g_ecx, g_edx, g_esi, g_edi, g_ebp, g_esp);
}
/* Started from the Finder this program has no terminal to say it in, and no
 * window soon: another program shows the message. */
static int g_unseen;
static void tell(const char *what) {
    extern char **environ;
    static char text[2400];
    char *args[] = { "osascript", "-e", text, NULL };
    pid_t pid;
    if (!g_unseen) return;
    snprintf(text, sizeof text, "display alert \"" TITLE "\" message \"%s What happened is written in %s/tlj.log\" giving up after 300", what, g_data_dir);
    posix_spawn(&pid, "/usr/bin/osascript", NULL, NULL, args, environ);
}
static void crash(int sig, siginfo_t *si, void *context) {
    static volatile int once;
    (void)context;
    if (__sync_lock_test_and_set(&once, 1)) { for (;;) pause(); }     /* another thread is reporting */
    uintptr_t at = (uintptr_t)si->si_addr, off = at - (uintptr_t)g_mem_base;
    if (sig == SIGABRT) fprintf(stderr, "\n[crash] stopped\n");
    else if (g_mem_base && !((uint64_t)off >> 32))
        fprintf(stderr, "\n[crash] signal %d at guest address 0x%08X (%s)\n", sig, (uint32_t)off, mod_name_at((uint32_t)off));
    else fprintf(stderr, "\n[crash] signal %d at %p\n", sig, (void *)at);
    where();
    void *pc[64];
    backtrace_symbols_fd(pc, backtrace(pc, 64), 2);
    fflush(NULL);
    tell("The game has stopped because of an error.");
    _exit(3);
}
static void catch_crashes(void) {
    static char room[1 << 16];
    stack_t alt = { .ss_sp = room, .ss_size = sizeof room };
    sigaltstack(&alt, NULL);                         /* the first thread's: a stack overflow there can say so */
    struct sigaction sa = { .sa_sigaction = crash, .sa_flags = SA_SIGINFO | SA_ONSTACK };
    int sigs[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT };
    for (size_t i = 0; i < sizeof sigs / sizeof sigs[0]; i++) sigaction(sigs[i], &sa, NULL);
}

static unsigned g_watchdog_s;
static void *watchdog(void *unused) {
    (void)unused;
    sleep(g_watchdog_s);
    fprintf(stderr, "\n[watchdog] %u s\n", g_watchdog_s);
    where();
    fflush(NULL);
    _exit(4);
}

/* ---- the picture ------------------------------------------------------------ */

static uint8_t *g_frame;                             /* the last picture shown, for --shot */
static int  g_frame_w, g_frame_h, g_frame_pitch, g_frame_bpp;
static long g_presents;
static int  g_shots_left;

static void on_frame(const uint8_t *px, int w, int h, int pitch, int bpp) {
    static uint32_t last;
    uint32_t now = hle_ticks_ms();
    if (last && now - last > 500) fprintf(stderr, "[present] no new picture for %u ms\n", now - last);
    last = now, g_presents++;
    if (w != g_frame_w || h != g_frame_h || bpp != g_frame_bpp || pitch != g_frame_pitch) {
        fprintf(stderr, "[present] %dx%d %d bpp\n", w, h, bpp);
        free(g_frame);
        g_frame = calloc((size_t)pitch, (size_t)h);
        g_frame_w = w, g_frame_h = h, g_frame_bpp = bpp, g_frame_pitch = pitch;
    }
    if (g_shots_left && g_frame) memcpy(g_frame, px, (size_t)pitch * (size_t)h);
}
static void shot(const char *file, double at) {
    printf("[shot] %.0f s: %ld frames shown, in sub_%08X (%s), last import %s\n", at, g_presents, g_cur_func,
           mod_name_at(g_cur_func), g_cur_import ? g_cur_import : "none");
    for (uint32_t h = 0x10000u; h < 0x18000u; h += 16) {
        int l, t, r, b;
        if (hle_is_window(h) && hle_window_screen_rect(h, &l, &t, &r, &b))
            printf("   %05X in %05X class \"%s\" %dx%d at %d,%d%s\n", h, hle_window_parent(h), hle_window_class(h), r - l, b - t, l, t,
                   hle_window_style(h) & 0x10000000u ? "" : " hidden");
    }
    FILE *f = g_frame ? fopen(file, "wb") : NULL;
    if (!f) { printf("[shot] no picture, or cannot write %s\n", file); return; }
    uint32_t size = 4u * (uint32_t)(g_frame_w * g_frame_h), head[13] = { 54 + size, 0, 54, 40, (uint32_t)g_frame_w,
        (uint32_t)-g_frame_h, 1 | 32u << 16, 0, size, 0, 0, 0, 0 };
    fwrite("BM", 1, 2, f);
    fwrite(head, 4, 13, f);
    for (int y = 0; y < g_frame_h; y++)
        for (int x = 0; x < g_frame_w; x++) {
            const uint8_t *row = g_frame + (size_t)y * (size_t)g_frame_pitch;
            uint32_t c = 0;
            if (g_frame_bpp == 32) memcpy(&c, row + 4 * x, 4);
            else {
                uint32_t p = row[2 * x] | (uint32_t)row[2 * x + 1] << 8;
                c = (p >> 11) * 255 / 31 << 16 | (p >> 5 & 63) * 255 / 63 << 8 | (p & 31) * 255 / 31;
            }
            c |= 0xFF000000u;
            fwrite(&c, 4, 1, f);
        }
    fclose(f);
}

/* ---- a test run's events -----------------------------------------------------
 * --shot S FILE, --click S X Y (in the 640x480 picture), --key S SCANCODE, at S
 * seconds after the game is entered, one after the other. They are looked at
 * whenever the game reads its messages. */
typedef struct { double s; char what; int a, b; char file[1024]; } event_t;
static event_t g_ev[64];
static int g_nev, g_ev_i, g_ev_step;
static double g_ev_since, g_quit_at;
static void choose(int id);
static void menu_bar(void);
enum { WM_KEY = 0x100, WM_MOUSEMOVE = 0x200, WM_LBUTTONDOWN = 0x201, WM_LBUTTONUP = 0x202, WM_CLOSE = 0x10, WM_COMMAND = 0x111 };
enum { ID_EN = 1, ID_PL, ID_FULL, ID_MUTE, ID_QUIT, ID_BLUR, ID_BLACK, ID_VIVID, ID_MENU, ID_SCALE };

static int key_of(int scan) {                        /* a Windows scan code's virtual key, by the toolkit's own table */
    static recomp_func_t map;
    if (!map) map = toolkit_shim(win32hle_user32, "MapVirtualKeyA");
    uint32_t args[2] = { (uint32_t)scan & 0xFFu, 1 };
    return (int)hle_call_guest(hle_resolve("MapVirtualKeyA"), 2, args);
}
/* --wander: the mouse of a player looking around, with the 1,000 reports a
 * second of a fast one. Those since the last look come together, as SDL hands
 * them over. The other events go on meanwhile. */
static double g_wander_at, g_wander_to;
static void wander(double now) {
    for (; g_wander_at < g_wander_to && g_wander_at < now; g_wander_at += 0.001)
        hle_input_mouse(WM_MOUSEMOVE, 320 + (int)(300 * sin(g_wander_at * 1.9)), 240 + (int)(220 * sin(g_wander_at * 2.7)));
}
static void events(void) {
    double now = seconds();
    wander(now);
    while (g_ev_i < g_nev && now >= g_ev[g_ev_i].s) {
        event_t *e = &g_ev[g_ev_i];
        double in = now - g_ev_since;                /* how long this one's step has lasted */
        switch (e->what) {
        case 's': shot(e->file, e->s); g_shots_left--; break;
        case 'f': { int full; hle_screen_settings(NULL, &full); hle_screen_fullscreen(!full); break; }
        case 'l': printf("[event] %.0f s: switch the language\n", e->s); g_ev_i++; choose(LANG[0] == 'p' ? ID_EN : ID_PL); return;
        case 'x':                                    /* the game asks "are you sure?", which nobody answers */
            if (hle_first_hwnd()) hle_post_message(hle_first_hwnd(), WM_CLOSE, 0, 0);
            g_quit_at = now + 2;
            break;
        case 'w': g_wander_at = now, g_wander_to = now + e->a; break;
        case 'c':
            if (g_ev_step == 0) hle_input_mouse(WM_MOUSEMOVE, e->a, e->b);
            else if (g_ev_step == 1) { if (in < 0.3) return; hle_input_mouse(WM_LBUTTONDOWN, e->a, e->b); }
            else { if (in < 0.08) return; hle_input_mouse(WM_LBUTTONUP, e->a, e->b); break; }
            g_ev_step++, g_ev_since = now;
            return;
        case 'k':
            if (g_ev_step == 0) { hle_input_key(1, (uint32_t)key_of(e->a), (uint32_t)e->a); g_ev_step++, g_ev_since = now; return; }
            if (in < 0.08) return;
            hle_input_key(0, (uint32_t)key_of(e->a), (uint32_t)e->a);
            break;
        }
        if (e->what != 's') printf("[event] %.0f s: %c %d %d\n", e->s, e->what, e->a, e->b);
        g_ev_i++, g_ev_step = 0;
    }
}

/* The game's launcher (a dialog with the player's name, 1003, and the video
 * driver, 1004) offers what our window does not need: Play! is pressed for the
 * player, again until the game's own window (an MFC frame) is there. */
static void press_play(void) {
    static uint32_t next;
    static int done;
    if (done || (int32_t)(hle_ticks_ms() - next) < 0) return;
    next = hle_ticks_ms() + 100;
    for (uint32_t h = 0x10000u; h < 0x18000u; h += 16) {
        if (!hle_is_window(h)) continue;
        if (!strncmp(hle_window_class(h), "Afx:", 4) && !hle_window_parent(h) && (hle_window_style(h) & 0x10000000u)) { done = 1; return; }
        if (hle_dialog_item(h, 1003) && hle_dialog_item(h, 1004)) {
            hle_post_message(h, WM_COMMAND, 1, hle_dialog_item(h, 1));
            return;
        }
    }
}
static void on_poll(void) {
    press_play();
    events();
    menu_bar();
    if (g_quit_at && seconds() >= g_quit_at) hle_exit(0);
}

/* ---- F9, F10 and the menu bar --------------------------------------------------- */

static int g_muted;
static void other_exe(char *out, size_t n) { snprintf(out, n, "%s/%s", g_exe_dir, LANG[0] == 'p' ? "tlj" : "tlj-pl"); }
static int  other_there(void) { char p[1100]; other_exe(p, sizeof p); return access(p, X_OK) == 0; }

/* The other language is the other program, in this one's place. TLJ_SWITCHES
 * counts the changes, so that the new one keeps the language it was asked for. */
static void switch_language(int switches) {
    char p[1100], n[16];
    other_exe(p, sizeof p);
    snprintf(n, sizeof n, "%d", switches);
    setenv("TLJ_SWITCHES", n, 1);
    fflush(NULL);
    if (SDL_WasInit(0)) SDL_Quit();
    if (g_start_dir[0] && chdir(g_start_dir)) {}     /* where the paths in the arguments count from */
    execv(p, g_argv);
    fprintf(stderr, "cannot start %s: %s\n", p, strerror(errno));
    exit(1);
}
static void choose(int id) {
    static const char *scales[] = { "sharp", "smooth", "crt", "nearest", "integer" };
    int full;
    hle_screen_settings(NULL, &full);
    if (id >= ID_SCALE) { hle_screen_scale(scales[id - ID_SCALE]); ini_set("display", "scale", scales[id - ID_SCALE]); }
    else if (id == ID_FULL) hle_screen_fullscreen(!full);
    else if (id == ID_BLUR || id == ID_BLACK) { hle_screen_bars(id == ID_BLUR); ini_set("display", "bars", id == ID_BLUR ? "blur" : "black"); }
    else if (id == ID_VIVID) { hle_screen_vivid(!hle_screen_is_vivid()); ini_set("display", "vivid", hle_screen_is_vivid() ? "1" : "0"); }
    else if (id == ID_MUTE) g_muted = !g_muted, hle_dsound_set_master(g_muted ? 0.f : 1.f);
    else if (id == ID_QUIT) { uint32_t h = hle_first_hwnd(); if (h) hle_post_message(h, WM_CLOSE, 0, 0); else hle_exit(0); }
    else if (id != (LANG[0] == 'p' ? ID_PL : ID_EN)) {
        int yes = 1;
        if (!g_headless) {
            SDL_MessageBoxButtonData b[2] = { { SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "No" }, { SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Yes" } };
            SDL_MessageBoxData d = { SDL_MESSAGEBOX_INFORMATION, hle_screen_sdl_window(), TITLE,
                LANG[0] == 'p' ? "Switch to English? The game starts again, and anything not saved is lost."
                               : "Switch to Polish? The game starts again, and anything not saved is lost.", 2, b, NULL };
            yes = ask(&d, 0);
        }
        if (yes != 1) return;
        ini_set("game", "language", LANG[0] == 'p' ? "en" : "pl");
        switch_language(atoi(getenv("TLJ_SWITCHES") ? getenv("TLJ_SWITCHES") : "0") + 1);
    }
}
static const hle_menu_item_t *menu_items(int *count) {
    static hle_menu_item_t scale[5], bars[2], lang[2], top[9];
    static const char *names[] = { "Sharp", "Smooth", "CRT", "Nearest", "Whole pixels" };
    static const char *keys[] = { "sharp", "smooth", "crt", "nearest", "integer" };
    int blur, full, pl = LANG[0] == 'p', other = other_there();
    const char *now = hle_screen_settings(&blur, &full);
    for (int i = 0; i < 5; i++) scale[i] = (hle_menu_item_t){ .label = names[i], .id = ID_SCALE + i, .checked = !strcmp(now, keys[i]) };
    bars[0] = (hle_menu_item_t){ .label = "A blur of the picture", .id = ID_BLUR, .checked = blur };
    bars[1] = (hle_menu_item_t){ .label = "Black", .id = ID_BLACK, .checked = !blur };
    lang[0] = (hle_menu_item_t){ .label = "English", .id = pl && !other ? 0 : ID_EN, .checked = !pl };
    lang[1] = (hle_menu_item_t){ .label = "Polski", .id = !pl && !other ? 0 : ID_PL, .checked = pl };
    int n = 0;
    top[n++] = (hle_menu_item_t){ .label = "Full screen", .hint = "F11", .id = ID_FULL, .checked = full };
    top[n++] = (hle_menu_item_t){ .label = "Scaling", .hint = "F12", .sub = scale, .nsub = 5 };
    top[n++] = (hle_menu_item_t){ .label = "Vivid color", .hint = "F9", .id = ID_VIVID, .checked = hle_screen_is_vivid() };
    top[n++] = (hle_menu_item_t){ .label = "Beside the picture", .sub = bars, .nsub = 2 };
    top[n++] = (hle_menu_item_t){ .label = "Mute", .id = ID_MUTE, .checked = g_muted };
    top[n++] = (hle_menu_item_t){ 0 };
    top[n++] = (hle_menu_item_t){ .label = "Language", .sub = lang, .nsub = 2 };
    top[n++] = (hle_menu_item_t){ 0 };
    top[n++] = (hle_menu_item_t){ .label = "Quit", .id = ID_QUIT };
    *count = n;
    return top;
}
static void open_menu(void) {
    int n;
    const hle_menu_item_t *items = menu_items(&n);
    if (!hle_screen_menu_open()) hle_screen_menu(items, n, choose);
}
/* F10, or Cmd and the comma, the Mac's own keys for settings: macOS may keep
 * F10 for itself. */
static int on_key(int scancode, int down) {
    if (scancode == SDL_SCANCODE_F9) { if (down) choose(ID_VIVID); return 1; }
    if (scancode != SDL_SCANCODE_F10 && !((SDL_GetModState() & KMOD_GUI) && SDL_GetKeyFromScancode((SDL_Scancode)scancode) == SDLK_COMMA)) return 0;
    if (down) open_menu();
    return 1;
}
/* What was chosen in the menu bar is done here, once macOS has closed the menu. */
static int g_from_bar;
static void from_bar(int id) { g_from_bar = id; }
static void menu_bar(void) {
    int id = g_from_bar;
    g_from_bar = 0;
    if (id == ID_MENU) open_menu();
    else if (id) choose(id);
}
static void on_settings(const char *scale, int bars, int fullscreen) {
    ini_set("display", "scale", scale);
    ini_set("display", "bars", bars ? "blur" : "black");
    ini_set("display", "fullscreen", fullscreen ? "1" : "0");
}

/* ---- start --------------------------------------------------------------------- */

static void usage(void) {
    printf("usage: tlj [--dry-run | --attach | --run] [--game DIR | --test] [--rebased DIR] [--watchdog S]\n"
           "           [--headless] [--shot S FILE.bmp] [--click S X Y] [--key S SCANCODE] [--f11 S] [--close S] [--switch S] [--wander S SECONDS]\n"
           "           [--lang en|pl] [--fullscreen | --windowed] [--scale sharp|smooth|crt|nearest|integer] [--look natural|vivid] [-- GAME ARGS...]\n"
           "In development DIR defaults to tlj-recomp's " GAME_DIR " and " IMAGE_DIR ".\n"
           "Events after --switch S happen in the other language, timed from its start. The default is --dry-run\n"
           "in a terminal, and --run in the application.\n");
}
static int is_dir(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISDIR(st.st_mode); }
static void absolute(const char *p, char *out, size_t n) {
    char real[PATH_MAX];
    snprintf(out, n, "%s", realpath(p, real) ? real : p);
}

static void folders(const char *game, const char *rebased, int test) {
    char p[2200], base[1100];
    snprintf(base, sizeof base, "%s/../Resources/" LANG, g_exe_dir);
    if (g_app) {
        snprintf(p, sizeof p, "%s/game", base);
        absolute(game ? game : p, g_game_dir, sizeof g_game_dir);
        snprintf(p, sizeof p, "%s/images", base);
        absolute(rebased ? rebased : p, g_image_dir, sizeof g_image_dir);
        return;
    }
    snprintf(p, sizeof p, "%s/../%s", g_exe_dir, test ? TEST_DIR : GAME_DIR);
    absolute(game ? game : p, g_game_dir, sizeof g_game_dir);
    snprintf(p, sizeof p, "%s/../" IMAGE_DIR, g_exe_dir);
    absolute(rebased ? rebased : p, g_image_dir, sizeof g_image_dir);
}
static int is_nowhere(int fd) {                      /* /dev/null, which is what the Finder gives a program */
    struct stat a, b;
    return fstat(fd, &a) || (!stat("/dev/null", &b) && S_ISCHR(a.st_mode) && a.st_rdev == b.st_rdev);
}
static void application(void) {                      /* are we one? then where its data goes, and its log */
    char p[1100];
    snprintf(p, sizeof p, "%s/../Resources/" LANG "/game", g_exe_dir);
    if (!(g_app = is_dir(p))) return;
    const char *home = getenv("HOME");
    snprintf(g_data_dir, sizeof g_data_dir, "%s/Library/Application Support/" TITLE, home ? home : "/tmp");
    mkdir(g_data_dir, 0755);
    g_unseen = getenv("TLJ_UNSEEN") != NULL;         /* the other language's program, started by this one */
    if (is_nowhere(2)) {
        snprintf(p, sizeof p, "%s/tlj.log", g_data_dir);
        if (freopen(p, "w", stderr)) dup2(2, 1);
        setenv("TLJ_UNSEEN", "1", g_unseen = 1);
    }
}

int main(int argc, char **argv) {
    const char *game = NULL, *rebased = NULL, *lang = NULL, *scale = NULL;
    const char *before = getenv("TLJ_SWITCHES");
    int test = 0, full = -1, look = -1, part = 0, now = before ? atoi(before) : 0, keep = -1;
    char rest[2048] = "", v[64] = "", p[2200];

    g_argv = argv;
    if (!getcwd(g_start_dir, sizeof g_start_dir)) g_start_dir[0] = 0;
    if (!hle_exe_path(g_exe, sizeof g_exe)) absolute(argv[0], g_exe, sizeof g_exe);
    absolute(g_exe, g_exe_dir, sizeof g_exe_dir);
    char *slash = strrchr(g_exe_dir, '/');
    if (slash) *slash = 0;
    application();
    setvbuf(stdout, NULL, _IONBF, 0);
    if (g_app) g_mode = RUN;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        int left = argc - 1 - i;
        event_t *e = &g_ev[g_nev < 64 ? g_nev : 63];
        if (!strcmp(a, "--")) {
            while (++i < argc) {
                size_t at = strlen(rest);
                snprintf(rest + at, sizeof rest - at, strpbrk(argv[i], " \t") ? " \"%s\"" : " %s", argv[i]);
            }
        }
        else if (!strcmp(a, "--dry-run")) g_mode = DRY_RUN;
        else if (!strcmp(a, "--attach")) g_mode = ATTACH;
        else if (!strcmp(a, "--run")) g_mode = RUN;
        else if (!strcmp(a, "--headless")) g_headless = 1;
        else if (!strcmp(a, "--test")) test = 1;
        else if (!strcmp(a, "--fullscreen")) full = 1;
        else if (!strcmp(a, "--windowed")) full = 0;
        /* these are the folders of the language it was started in, not of the other one */
        else if (!strcmp(a, "--game") && left >= 1) game = now & 1 ? NULL : argv[i + 1], i++;
        else if (!strcmp(a, "--rebased") && left >= 1) rebased = now & 1 ? NULL : argv[i + 1], i++;
        else if (!strcmp(a, "--scale") && left >= 1) scale = argv[++i];
        else if (!strcmp(a, "--look") && left >= 1) look = !strcmp(argv[++i], "vivid");
        else if (!strcmp(a, "--watchdog") && left >= 1) g_watchdog_s = (unsigned)atoi(argv[++i]);
        else if (!strcmp(a, "--lang") && left >= 1 && (!strcmp(argv[i + 1], "en") || !strcmp(argv[i + 1], "pl"))) lang = argv[++i];
        else if (!strncmp(a, "-psn_", 5)) continue;  /* what the Finder once gave every application */
        else if (g_nev >= 64) { usage(); return 1; }
        else if (!strcmp(a, "--shot") && left >= 2) {
            e->what = 's', e->s = atof(argv[++i]);
            if (argv[++i][0] == '/') snprintf(e->file, sizeof e->file, "%s", argv[i]);
            else snprintf(e->file, sizeof e->file, "%s/%s", getcwd(p, sizeof p) ? p : ".", argv[i]);
            g_nev++;
        }
        else if (!strcmp(a, "--click") && left >= 3) e->what = 'c', e->s = atof(argv[++i]), e->a = atoi(argv[++i]), e->b = atoi(argv[++i]), g_nev++;
        else if (!strcmp(a, "--wander") && left >= 2) e->what = 'w', e->s = atof(argv[++i]), e->a = atoi(argv[++i]), g_nev++;
        else if (!strcmp(a, "--key") && left >= 2) e->what = 'k', e->s = atof(argv[++i]), e->a = (int)strtol(argv[++i], NULL, 0), g_nev++;
        else if (!strcmp(a, "--close") && left >= 1) e->what = 'x', e->s = atof(argv[++i]), g_nev++;
        else if (!strcmp(a, "--f11") && left >= 1) e->what = 'f', e->s = atof(argv[++i]), g_nev++;
        else if (!strcmp(a, "--switch") && left >= 1) {
            e->what = 'l', e->s = atof(argv[++i]), g_nev++;
            if (part < now) g_nev = 0;               /* what came before was an earlier run's */
            else if (part == now) keep = g_nev;      /* what comes after is a later one's */
            part++;
        }
        else { usage(); return strcmp(a, "--help") != 0; }
    }
    if (keep >= 0) g_nev = keep;
    for (int i = 1; i < g_nev; i++)                  /* in the order they happen, however they were given */
        for (int k = i; k > 0 && g_ev[k].s < g_ev[k - 1].s; k--) { event_t t = g_ev[k]; g_ev[k] = g_ev[k - 1]; g_ev[k - 1] = t; }
    for (int i = 0; i < g_nev; i++) g_shots_left += g_ev[i].what == 's';

    /* tlj starts the language used last, tlj-pl always Polish; --lang wins, for this run,
     * and with folders of its own it is the program they were given to. */
    if (g_mode == RUN && !before) {
        snprintf(v, sizeof v, LANG);
        if (LANG[0] == 'e' && !game && !rebased) ini_get("game", "language", v, sizeof v);
        if (lang) snprintf(v, sizeof v, "%s", lang);
        if ((!strcmp(v, "en") || !strcmp(v, "pl")) && strcmp(v, LANG)) {
            if (other_there()) switch_language(0);
            fprintf(stderr, "the program for \"%s\" is not here: starting in " LANG "\n", v);
        }
    }

    folders(game, rebased, test);
    catch_crashes();
    printf("The Longest Journey recomp host (" LANG ", Mac)\n  %u lifted functions\n  game %s\n  images %s\n",
           recomp_dispatch_count, g_game_dir, g_image_dir);
    if (!is_dir(g_game_dir)) { fprintf(stderr, "%s: no such folder\n", g_game_dir); return 1; }

    /* The guest sees the folder the game's is in as its drive C. */
    char parent[1024], guest_dir[1100];
    snprintf(parent, sizeof parent, "%s", g_game_dir);
    slash = strrchr(parent, '/');
    snprintf(guest_dir, sizeof guest_dir, "C:\\%s", slash ? slash + 1 : parent);
    if (slash) *slash = 0;
    hle_mem_init();
    hle_set_drive('C', parent[0] ? parent : "/");
    if (g_app) {                                     /* what the game writes stays out of the application */
        snprintf(p, sizeof p, "%s/" LANG, g_data_dir);
        mkdir(p, 0755);
        hle_set_overlay(g_game_dir, p);
    }
    if (mod_map_all(g_image_dir, guest_dir)) return 1;   /* first: all six before anything takes guest memory */

    win32hle_register(host_shims);                   /* the first table with a name answers it */
    win32hle_register(mod_shims);
    win32hle_register(eh_shims);
    win32hle_register(crt_shims);
    win32hle_register(cxxrt_shims);
    win32hle_register(winmore_shims);
    win32hle_register(smack_shims);
    hle_bink_version = 8;                            /* the game came with binkw32.dll 0.8i */
    hle_gdi_smooth_text(0);                          /* the game's texts have hard edges: see SystemParametersInfoA */
#ifdef TLJ_PL
    hle_code_page = 1250;
#endif
    recomp_host_init();
    snprintf(p, sizeof p, "\"%s\\game.exe\"%s", guest_dir, rest);
    hle_set_command_line(p);
    crt_init(p);
    cxxrt_init();
    eh_init();
    private_registry(guest_dir);
    int missing = mod_bind_all(g_mode == DRY_RUN);
    printf("  %d shims, %d imports with no answer (each stops the run if it is called)\n", hle_shim_total(), missing);
    if (check_entry()) return 1;
    win32hle_trace = getenv("TLJ_TRACE") != NULL;    /* a line in the log for every call to Windows: long */
    if (g_mode == DRY_RUN) {
        printf("\ndry run OK; --run would enter 0x%08X\n", mod_entry(MOD_GAME));
        return 0;
    }
    if (chdir(g_game_dir)) { fprintf(stderr, "cannot enter %s: %s\n", g_game_dir, strerror(errno)); return 1; }
    if (g_watchdog_s) { pthread_t t; pthread_create(&t, NULL, watchdog, NULL); }

    if (g_mode == RUN) {
        char k[32] = "sharp", b[16] = "blur", f[8] = "0", c[8] = "0";
        ini_get("display", "scale", k, sizeof k);
        ini_get("display", "bars", b, sizeof b);
        ini_get("display", "fullscreen", f, sizeof f);
        ini_get("display", "vivid", c, sizeof c);
        hle_screen_vivid(look >= 0 ? look : atoi(c));
        if (!hle_screen_scale(scale ? scale : k)) hle_screen_scale("sharp");
        hle_screen_bars(strcasecmp(b, "black") != 0);
        hle_screen_confine(0);
        if (hle_screen_open(TITLE, full >= 0 ? full : atoi(f), g_headless)) return 1;
        hle_screen_settings_hook = on_settings;
        hle_screen_frame_hook = on_frame;
        hle_screen_poll_hook = on_poll;
        hle_screen_key_hook = on_key;
        hle_screen_cursor_hook = mac_pointer;
#ifdef __APPLE__
        if (!g_headless) mac_menu(menu_items, from_bar, ID_MENU);
#endif
        /* a test run is silent on the user's speakers, unless it was told
         * where its sound goes: SDL_AUDIODRIVER=disk writes it to a file */
        if (g_headless && !getenv("SDL_AUDIODRIVER")) hle_dsound_set_master(0.f);
    }
    mod_attach_all();
    if (g_mode == ATTACH) { printf("\nattach OK: every DllMain ran\n"); fflush(NULL); _exit(0); }
    printf("  entering 0x%08X\n\n", mod_entry(MOD_GAME));
    g_start_ns = hle_mono_ns();
    uint32_t code = hle_call_guest(mod_entry(MOD_GAME), 0, NULL);
    printf("\nentry returned eax=%08X\n", code);
    hle_exit((int)code);
    return (int)code;
}
