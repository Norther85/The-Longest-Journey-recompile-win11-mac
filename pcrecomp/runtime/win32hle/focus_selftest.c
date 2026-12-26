/*
 * focus_selftest.c - who has the keyboard, the keys that are commands, input
 * coming in while a window waits to be painted, a window that is painted
 * without end, and a window that opens under the mouse.
 *
 * The Longest Journey makes two hidden dialogs, whose first control takes the
 * focus, and gives the keyboard back to its own window with SetActiveWindow.
 * All its keys are in an accelerator table, as an MFC frame's are.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "win32hle.h"
#include "host.h"

#define PROC_VA 0x00401000u
#define WM_ACTIVATE 0x0006u
#define WM_SETFOCUS 0x0007u
#define WM_KILLFOCUS 0x0008u
#define WM_PAINT 0x000Fu
#define WM_ACTIVATEAPP 0x001Cu
#define WM_KEYDOWN 0x0100u
#define WM_KEYUP 0x0101u
#define WM_SYSCHAR 0x0106u
#define WM_COMMAND 0x0111u
#define WM_SYSCOMMAND 0x0112u
#define WM_MOUSEMOVE 0x0200u

static int fails;
static void ok(const char *what, int cond) { if (!cond) { printf("FAIL %s\n", what); fails++; } }
static uint32_t call(const char *name, int n, const uint32_t *a) { return hle_call_guest(hle_resolve(name), n, a); }
#define CALL(name, ...) call(name, (int)(sizeof((uint32_t[]){ __VA_ARGS__ }) / 4), (uint32_t[]){ __VA_ARGS__ })

/* The windows' procedure: notes the messages looked for, then the default. */
static struct { uint32_t h, m, w, l; } g_log[64];
static int g_n;
static uint32_t g_endless;                               /* a window that paints, and does not say it has */
static void window_proc(void) {
    uint32_t a[4] = { A32(0), A32(1), A32(2), A32(3) };
    switch (a[1]) {
    case WM_PAINT: if (a[0] == g_endless) RET(0, 4); break;
    case WM_ACTIVATE: case WM_SETFOCUS: case WM_KILLFOCUS: case WM_ACTIVATEAPP: case WM_COMMAND: case WM_SYSCOMMAND:
        if (g_n < 64) g_log[g_n].h = a[0], g_log[g_n].m = a[1], g_log[g_n].w = a[2], g_log[g_n++].l = a[3];
        if (a[1] == WM_SYSCOMMAND) RET(0, 4);
    }
    RET(call("DefWindowProcA", 4, a), 4);
}
static int got(uint32_t h, uint32_t m, uint32_t w, uint32_t l) {
    for (int i = 0; i < g_n; i++) if (g_log[i].h == h && g_log[i].m == m && g_log[i].w == w && g_log[i].l == l) return 1;
    return 0;
}
static int any(uint32_t h, uint32_t m) { for (int i = 0; i < g_n; i++) if (g_log[i].h == h && g_log[i].m == m) return 1; return 0; }

const recomp_dispatch_entry_t recomp_dispatch_table[] = { { PROC_VA, window_proc } };
const uint32_t recomp_dispatch_count = 1;

static uint32_t g_msg_va, g_window, g_table;
static uint32_t translate(uint32_t message, uint32_t key) {
    MEM32(g_msg_va) = g_window, MEM32(g_msg_va + 4) = message, MEM32(g_msg_va + 8) = key, MEM32(g_msg_va + 12) = 0;
    g_n = 0;
    return CALL("TranslateAcceleratorA", g_window, g_table, g_msg_va);
}

/* the host's pump: the user presses A at its first call */
static int g_pumped;
static void press_a_key(void) { if (!g_pumped++) hle_post_message(g_window, WM_KEYDOWN, 'A', 0); }
static uint32_t peek(uint32_t remove) { return CALL("PeekMessageA", g_msg_va, g_window, 0, 0, remove) ? MEM32(g_msg_va + 4) : 0; }

int main(void) {
    recomp_host_init();
    uint32_t cls = hle_va(hle_alloc(40)), name = hle_guest_strdup("Frame"), edit = hle_guest_strdup("Edit");
    memset(hle_ptr(cls), 0, 40);
    MEM32(cls + 4) = PROC_VA, MEM32(cls + 36) = name;
    ok("RegisterClassA", CALL("RegisterClassA", cls) != 0);

    /* activation */
    uint32_t frame = CALL("CreateWindowExA", 0, name, 0, 0x10000000u, 0, 0, 640, 480, 0, 0, 0, 0);
    uint32_t field = CALL("CreateWindowExA", 0, edit, 0, 0x50000000u, 0, 0, 100, 20, frame, 1, 0, 0);
    uint32_t box = CALL("CreateWindowExA", 0, name, 0, 0x80000000u, 0, 0, 200, 100, 0, 0, 0, 0);      /* hidden */
    uint32_t inside = CALL("CreateWindowExA", 0, edit, 0, 0x50000000u, 0, 0, 100, 20, box, 1, 0, 0);
    ok("the first visible window is active", frame && field && box && inside && call("GetActiveWindow", 0, NULL) == frame);
    CALL("SetFocus", inside);
    ok("SetFocus into a hidden window makes that the active one", call("GetFocus", 0, NULL) == inside && call("GetActiveWindow", 0, NULL) == box);
    g_n = 0;
    ok("SetActiveWindow says which window was active", CALL("SetActiveWindow", frame) == box);
    ok("...takes the focus from the other window's control", call("GetFocus", 0, NULL) == frame);
    ok("...and sends the messages", got(frame, WM_ACTIVATE, 1, box) && any(frame, WM_SETFOCUS) && !any(frame, WM_ACTIVATEAPP));
    CALL("SetFocus", field);
    CALL("SetActiveWindow", frame);
    ok("a control of the active window keeps the focus", call("GetFocus", 0, NULL) == field);
    CALL("SetFocus", frame);

    /* accelerators: flags, key, command, padding; the last one has 0x80 */
    static const uint16_t entries[] = {
        0x12, '+', 0x8047, 0,        /* Alt and a character */
        0x0B, 'Q', 0xE141, 0,        /* Ctrl+Q */
        0x03, 0x1B, 0x802A, 0,       /* Esc */
        0x07, 0x1B, 0x8001, 0,       /* Shift+Esc */
        0x83, 0x73, 0xF060, 0,       /* F4: close, from the window's own menu */
    };
    g_table = hle_va(hle_alloc(sizeof entries)), g_msg_va = hle_va(hle_alloc(28)), g_window = frame;
    memcpy(hle_ptr(g_table), entries, sizeof entries);
    ok("Esc is a command", translate(WM_KEYDOWN, 0x1B) == 1 && got(frame, WM_COMMAND, 0x1802Au, 0));
    ok("...when it goes down only", translate(WM_KEYUP, 0x1B) == 0 && !g_n);
    ok("Q is not Ctrl+Q", translate(WM_KEYDOWN, 'Q') == 0 && !g_n);
    ok("a key that is not in the table", translate(WM_KEYDOWN, 0x20) == 0 && !g_n);
    ok("a command of the window's menu", translate(WM_KEYDOWN, 0x73) == 1 && got(frame, WM_SYSCOMMAND, 0xF060u, 0x10000u));
    hle_input_key(1, 0x11, 0x1D);
    ok("Ctrl+Q", translate(WM_KEYDOWN, 'Q') == 1 && got(frame, WM_COMMAND, 0x1E141u, 0));
    ok("Ctrl+Esc is not Esc", translate(WM_KEYDOWN, 0x1B) == 0 && !g_n);
    hle_input_key(0, 0x11, 0x1D);
    hle_input_key(1, 0x10, 0x2A);
    ok("Shift+Esc", translate(WM_KEYDOWN, 0x1B) == 1 && got(frame, WM_COMMAND, 0x18001u, 0));
    hle_input_key(0, 0x10, 0x2A);
    hle_input_key(1, 0x12, 0x38);
    ok("Alt and a character", translate(WM_SYSCHAR, '+') == 1 && got(frame, WM_COMMAND, 0x18047u, 0));
    hle_input_key(0, 0x12, 0x38);
    CALL("EnableWindow", frame, 0);
    ok("a disabled window gets no command", translate(WM_KEYDOWN, 0x1B) == 1 && !any(frame, WM_COMMAND));
    CALL("EnableWindow", frame, 1);
    g_table = CALL("LoadAcceleratorsA", 0, 137);
    ok("a table that is not there has no keys", g_table != 0 && translate(WM_KEYDOWN, 0x1B) == 0);

    /* a window that is not repainted offers its WM_PAINT at every look */
    while (peek(1) && MEM32(g_msg_va + 4) != WM_PAINT) {}
    CALL("InvalidateRect", frame, 0, 0);
    ok("a window to paint", peek(0) == WM_PAINT);
    hle_set_pump_hook(press_a_key);
    ok("a WM_PAINT does not hold up the input", peek(1) == WM_KEYDOWN && g_pumped);
    ok("...and is still there after it", peek(1) == WM_PAINT && g_pumped > 1);
    hle_set_pump_hook(0);

    /* ...as long as its own procedure does not validate it, a dialog's too */
    uint32_t dialog = CALL("CreateWindowExA", 0, hle_guest_strdup("#32770"), 0, 0x90000000u, 0, 0, 50, 50, 0, 0, 0, 0);
    g_window = dialog;
    ok("a dialog to paint", peek(1) == WM_PAINT);
    CALL("DispatchMessageA", g_msg_va);
    ok("Windows' own procedure has painted it", peek(1) == 0);
    CALL("SetWindowLongA", dialog, (uint32_t)-4, PROC_VA);
    g_endless = dialog;
    CALL("InvalidateRect", dialog, 0, 0);
    for (int i = 0; i < 3; i++) {
        ok("a procedure in its place that does not say so gets another", peek(1) == WM_PAINT);
        CALL("DispatchMessageA", g_msg_va);
        CALL("UpdateWindow", dialog);
    }
    CALL("ValidateRect", dialog, 0);
    ok("...until it does", peek(1) == 0);
    CALL("DestroyWindow", dialog);
    CALL("SetActiveWindow", frame);
    g_window = frame;

    /* a window that opens under the mouse hears where the mouse is */
#define MOVED() (usleep(20000), CALL("PeekMessageA", g_msg_va, 0, WM_MOUSEMOVE, WM_MOUSEMOVE, 1))
    hle_input_mouse(WM_MOUSEMOVE, 50, 60);
    ok("a movement", MOVED() && MEM32(g_msg_va) == frame);
    ok("a mouse at rest over the same window sends nothing", !MOVED());
    CALL("MoveWindow", box, 10, 20, 200, 100, 0);
    CALL("ShowWindow", box, 5);
    ok("a window opens under it", MOVED() && MEM32(g_msg_va) == box && MEM32(g_msg_va + 12) == (40u << 16 | 40u));
    ok("...and is told once", !MOVED());
    CALL("ShowWindow", box, 0);
    ok("...and closes again", MOVED() && MEM32(g_msg_va) == frame);

    printf("%s: %d failure(s)\n", fails ? "FAIL" : "ok", fails);
    return fails != 0;
}
