/*
 * winmore.c: Windows calls that MFC42 and the game make and the toolkit's
 * win32hle has no answer for.
 *
 * On Windows MFC42.DLL runs natively; here it is lifted, and its own imports
 * have to be answered. Most of them belong to parts of MFC the game never
 * enters (printing, metafiles, clipboard, menus): those are not here, and
 * calling one stops the run with its name (hle_resolve_or_stub). What is here
 * is what MFC's window, dialog and drawing classes call as a matter of
 * course, and the handful the game calls itself.
 *
 * Windows are the toolkit's (user32.c). A call that only needs what its own
 * calls can tell is built from those, by name.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "posix.h"

/* Another answered call, from here: its arguments go on the guest's stack. */
#define CALL(name, ...) call(name, (int)(sizeof((uint32_t[]){ __VA_ARGS__ }) / 4), (uint32_t[]){ __VA_ARGS__ })
static uint32_t call(const char *name, int n, const uint32_t *args) {
    uint32_t va = hle_resolve(name);
    if (!va) hle_fatal("%s is not answered", name);
    return hle_call_guest(va, n, args);
}
static void put_rect(uint32_t r, int l, int t, int rr, int b) {
    if (r) MEM32(r) = (uint32_t)l, MEM32(r + 4) = (uint32_t)t, MEM32(r + 8) = (uint32_t)rr, MEM32(r + 12) = (uint32_t)b;
}

/* Calls whose whole answer is a constant. */
#define ANSWER(fn, value, argc) static void fn(void) { RET(value, argc); }

/* ---------------------------------------------------------------- KERNEL32 */

static void k_FindResourceExA(void) {                /* (module, type, name, language) */
    RET(CALL("FindResourceA", A32(0), A32(2), A32(1)), 4);
}
ANSWER(k_GetProfileIntA, A32(2), 3)                  /* win.ini has nothing: the default */
static void k_GetShortPathNameA(void) {              /* (long, short, size): names here have no short form */
    uint32_t n = (uint32_t)strlen(ASTR(0));
    if (!A32(1) || A32(2) <= n) RET(n + 1, 3);
    memmove(APTR(1), APTR(0), n + 1);
    RET(n, 3);
}
ANSWER(k_IsBadStringPtr, A32(0) == 0, 2)
ANSWER(k_IsDBCSLeadByte, 0, 1)
ANSWER(k_SearchPathA, 0, 6)                          /* not found */
static void k_lstrcpyW(void) {
    uint32_t d = A32(0), s = A32(1);
    for (uint32_t i = 0; ; i += 2) if (!(MEM16(d + i) = MEM16(s + i))) break;
    RET(d, 2);
}

/* ------------------------------------------------------------------ USER32 */

static void u_CharNextA(void) { uint32_t s = A32(0); RET(s && MEM8(s) ? s + 1 : s, 1); }
static void u_CharToOemA(void) { if (A32(0) != A32(1)) strcpy(ASTR(1), ASTR(0)); RET(1, 2); }

/* Properties: MFC keeps the window procedure it replaced in one. */
static struct { uint32_t h, value; char name[48]; } g_prop[256];
static int prop_of(uint32_t h, uint32_t name) {
    char n[48];
    if (name < 0x10000u) snprintf(n, sizeof n, "#%u", name); else snprintf(n, sizeof n, "%s", (const char *)hle_ptr(name));
    int empty = -1;
    for (int i = 0; i < 256; i++) {
        if (g_prop[i].h == h && !strcasecmp(g_prop[i].name, n)) return i;
        if (!g_prop[i].h && empty < 0) empty = i;
    }
    if (empty >= 0) strcpy(g_prop[empty].name, n);
    return empty;
}
static void u_SetPropA(void) {
    int i = prop_of(A32(0), A32(1));
    if (i < 0) RET(0, 3);
    g_prop[i].h = A32(0), g_prop[i].value = A32(2);
    RET(1, 3);
}
static void u_GetPropA(void) { int i = prop_of(A32(0), A32(1)); RET(i >= 0 && g_prop[i].h ? g_prop[i].value : 0, 2); }
static void u_RemovePropA(void) {
    int i = prop_of(A32(0), A32(1));
    uint32_t v = i >= 0 && g_prop[i].h ? g_prop[i].value : 0;
    if (i >= 0) g_prop[i].h = 0;
    RET(v, 2);
}

static void u_IsChild(void) {                        /* (parent, window) */
    uint32_t h = A32(1);
    while (h && (hle_window_style(h) & 0x40000000u) && (h = hle_window_parent(h)) != A32(0)) { }
    RET(h != 0 && h == A32(0), 2);
}
ANSWER(u_IsIconic, 0, 1)
ANSWER(u_IsZoomed, 0, 1)
ANSWER(u_GetLastActivePopup, A32(0), 1)
ANSWER(u_ShowOwnedPopups, 1, 2)
ANSWER(u_InSendMessage, 0, 0)
ANSWER(u_GetSystemMenu, 0, 2)
ANSWER(u_SetMenuItemBitmaps, 1, 5)
ANSWER(u_GetMenuCheckMarkDimensions, 13u | 13u << 16, 0)
ANSWER(u_TranslateMDISysAccel, 0, 2)
ANSWER(u_SetWindowContextHelpId, 1, 2)
ANSWER(u_UnregisterClassA, 1, 2)
ANSWER(u_DestroyCursor, 1, 1)
ANSWER(u_DestroyIcon, 1, 1)
ANSWER(u_CountClipboardFormats, 0, 0)
ANSWER(u_IsClipboardFormatAvailable, 0, 1)
ANSWER(u_RegisterClipboardFormatA, CALL("RegisterWindowMessageA", A32(0)), 1)
ANSWER(u_GetDoubleClickTime, 500, 0)
ANSWER(u_GetDialogBaseUnits, 8u | 16u << 16, 0)
static void u_MapDialogRect(void) {                  /* the toolkit's dialog units: 6 x 13 pixels to 4 x 8 */
    uint32_t r = A32(1);
    MEM32(r) = (uint32_t)((int)MEM32(r) * 6 / 4), MEM32(r + 4) = (uint32_t)((int)MEM32(r + 4) * 13 / 8);
    MEM32(r + 8) = (uint32_t)((int)MEM32(r + 8) * 6 / 4), MEM32(r + 12) = (uint32_t)((int)MEM32(r + 12) * 13 / 8);
    RET(1, 2);
}

/* The time and place of the message last taken from the queue: near enough,
 * now and where the cursor is. */
ANSWER(u_GetMessageTime, hle_ticks_ms(), 0)
static void u_GetMessagePos(void) {
    int x, y;
    hle_input_position(&x, &y);
    RET(((uint32_t)x & 0xFFFFu) | (uint32_t)y << 16, 0);
}
/* The game's windows are all made by its main thread. */
static uint32_t g_window_thread;
static void u_GetWindowThreadProcessId(void) {       /* (window, &process) */
    if (!g_window_thread) g_window_thread = hle_thread_id();
    if (A32(1)) MEM32(A32(1)) = CALL("GetCurrentProcessId", 0);
    RET(hle_is_window(A32(0)) ? g_window_thread : 0, 2);
}
static void u_GetClassLongA(void) {                  /* only GCL_STYLE is asked for, for the bit of an input method's window */
    RET(0, 2);
}
static void u_GetWindowPlacement(void) {
    int l, t, r, b;
    uint32_t p = A32(1);
    if (!hle_window_screen_rect(A32(0), &l, &t, &r, &b)) RET(0, 2);
    memset(hle_ptr(p + 4), 0, 40);
    MEM32(p + 8) = (hle_window_style(A32(0)) & 0x10000000u) ? 1u : 0u;      /* SW_SHOWNORMAL, SW_HIDE */
    put_rect(p + 28, l, t, r, b);
    RET(1, 2);
}
static void u_SetWindowPlacement(void) {
    uint32_t p = A32(1), l = MEM32(p + 28), t = MEM32(p + 32);
    CALL("MoveWindow", A32(0), l, t, MEM32(p + 36) - l, MEM32(p + 40) - t, 1);
    CALL("ShowWindow", A32(0), MEM32(p + 8));
    RET(1, 2);
}

static void u_SetDlgItemInt(void) {                  /* (dialog, id, value, signed) */
    char s[16];
    snprintf(s, sizeof s, A32(3) ? "%d" : "%u", A32(2));
    uint32_t mark = hle_scratch_mark(), va = hle_scratch_copy(s, sizeof s);
    uint32_t r = CALL("SetDlgItemTextA", A32(0), A32(1), va);
    hle_scratch_release(mark);
    RET(r, 4);
}
static void u_GetDlgItemInt(void) {                  /* (dialog, id, &ok, signed) */
    char s[32] = "", *end;
    uint32_t mark = hle_scratch_mark(), va = hle_scratch_copy(s, sizeof s);
    CALL("GetDlgItemTextA", A32(0), A32(1), va, sizeof s);
    memcpy(s, hle_ptr(va), sizeof s);
    hle_scratch_release(mark);
    long v = strtol(s, &end, 10);
    if (A32(2)) MEM32(A32(2)) = end != s;
    RET(v, 4);
}
static void u_CheckRadioButton(void) {               /* (dialog, first, last, checked) */
    for (uint32_t id = A32(1); id <= A32(2); id++) {
        uint32_t c = hle_dialog_item(A32(0), id);
        if (c) hle_send(c, 0x00F1u /* BM_SETCHECK */, id == A32(3), 0);
    }
    RET(1, 4);
}

/* SystemParametersInfo(action, param, data, flags). The game turns the smooth
 * edges of fonts off while it runs: its texts are drawn over a colour that
 * means "nothing here". */
static void u_SystemParametersInfoA(void) {
    uint32_t p = A32(2);
    switch (A32(0)) {
    case 0x10: case 0x53: case 0x54: case 0x72:      /* screen saver active, low power, power off, running */
        if (p) MEM32(p) = 0;
        RET(1, 4);
    case 0x0E: if (p) MEM32(p) = 0; RET(1, 4);       /* screen saver timeout */
    case 0x4A: if (p) MEM32(p) = 0; RET(1, 4);       /* font smoothing: off already */
    case 0x0F: case 0x11: case 0x4B: case 0x55: case 0x56: RET(1, 4);
    case 0x30: put_rect(p, 0, 0, (int)CALL("GetSystemMetrics", 0), (int)CALL("GetSystemMetrics", 1)); RET(1, 4);
    case 0x68: if (p) MEM32(p) = 3; RET(1, 4);       /* wheel lines */
    default:
        fprintf(stderr, "[user32] SystemParametersInfo(0x%X): not answered\n", A32(0));
        RET(0, 4);
    }
}

/* Scroll bars: none of the game's windows has one. */
ANSWER(u_GetScrollInfo, 0, 3)
ANSWER(u_SetScrollInfo, 0, 4)
ANSWER(u_GetScrollPos, 0, 2)
ANSWER(u_SetScrollPos, 0, 4)
static void u_GetScrollRange(void) { if (A32(2)) MEM32(A32(2)) = 0; if (A32(3)) MEM32(A32(3)) = 0; RET(1, 4); }
ANSWER(u_SetScrollRange, 1, 5)
ANSWER(u_ShowScrollBar, 1, 3)

/* Drawing. The dialogs that would show these are not drawn here. */
ANSWER(u_DrawFocusRect, 1, 2)
ANSWER(u_DrawEdge, 1, 4)
ANSWER(u_InvertRect, 1, 2)
ANSWER(u_InvalidateRgn, CALL("InvalidateRect", A32(0), 0, A32(2)), 3)
ANSWER(u_GetWindowDC, CALL("GetDC", A32(0)), 1)
ANSWER(u_GetDCEx, CALL("GetDC", A32(0)), 3)
static void u_TabbedTextOutA(void) {                 /* (dc, x, y, text, n, ntabs, tabs, origin) */
    CALL("TextOutA", A32(0), A32(1), A32(2), A32(3), A32(4));
    RET(0, 8);
}

/* ------------------------------------------------------------------- GDI32 */

ANSWER(g_GetMapMode, 1, 1)                           /* MM_TEXT, and it stays */
ANSWER(g_SetMapMode, 1, 2)
ANSWER(g_LPtoDP, 1, 3)
ANSWER(g_GetROP2, 13, 1)                             /* R2_COPYPEN */
ANSWER(g_SetROP2, 13, 2)
ANSWER(g_GetPolyFillMode, 1, 1)
ANSWER(g_SetPolyFillMode, 1, 2)
ANSWER(g_GetStretchBltMode, 3, 1)                    /* COLORONCOLOR: how blits scale here */
ANSWER(g_SetStretchBltMode, 3, 2)
ANSWER(g_SetMapperFlags, 0, 2)
ANSWER(g_SetTextCharacterExtra, 0, 2)
ANSWER(g_SetTextJustification, 1, 3)
ANSWER(g_GetTextAlign, 0, 1)
ANSWER(g_UnrealizeObject, 1, 1)
static void g_SetBrushOrgEx(void) { if (A32(3)) MEM32(A32(3)) = 0, MEM32(A32(3) + 4) = 0; RET(1, 4); }
ANSWER(g_GetNearestColor, A32(1), 2)
static void one_by_one(uint32_t p) { if (p) MEM32(p) = 1, MEM32(p + 4) = 1; }
static void at_zero(uint32_t p) { if (p) MEM32(p) = 0, MEM32(p + 4) = 0; }
static void g_GetExt(void) { one_by_one(A32(1)); RET(1, 2); }
static void g_GetOrg(void) { at_zero(A32(1)); RET(1, 2); }
static void g_SetExt(void) { one_by_one(A32(3)); RET(1, 4); }
/* Clipping: there is none but the surface's edge. */
static void g_GetClipBox(void) {
    put_rect(A32(1), 0, 0, (int)CALL("GetSystemMetrics", 0), (int)CALL("GetSystemMetrics", 1));
    RET(2, 2);                                       /* SIMPLEREGION */
}
ANSWER(g_IntersectClipRect, 2, 5)
ANSWER(g_ExcludeClipRect, 2, 5)
ANSWER(g_OffsetClipRgn, 2, 3)
ANSWER(g_ExtSelectClipRgn, 2, 3)
ANSWER(g_PtVisible, 1, 3)
ANSWER(g_RectVisible, 1, 2)
static void g_ExtTextOutA(void) {                    /* (dc, x, y, options, rect, text, n, widths) */
    if (A32(5) && A32(6)) CALL("TextOutA", A32(0), A32(1), A32(2), A32(5), A32(6));
    RET(1, 8);
}

/* SetDIBits(dc, bitmap, first, lines, bits, info, usage): the pixels become a
 * bitmap of their own, which is blitted into the other. DX_Module.dll turns a
 * picture into a bitmap this way. */
static void g_SetDIBits(void) {
    const uint8_t *bmi = (const uint8_t *)APTR(5);
    int32_t w, h;
    uint16_t bpp;
    uint32_t used, size, comp, masks[3] = { 0, 0, 0 };
    memcpy(&size, bmi, 4), memcpy(&w, bmi + 4, 4), memcpy(&h, bmi + 8, 4), memcpy(&bpp, bmi + 14, 2);
    memcpy(&comp, bmi + 16, 4), memcpy(&used, bmi + 32, 4);
    int lines = (int)A32(3), down = h < 0;
    if (h < 0) h = -h;
    if (comp == 3) memcpy(masks, bmi + size, 12);
    int colors = bpp <= 8 ? (int)(used ? used : 1u << bpp) : 0;
    uint32_t src = hle_gdi_make_dib(w, lines, bpp, (uint8_t *)APTR(4), down, colors ? (const uint32_t *)(bmi + size) : NULL,
                                    colors, masks[1] != 0x07E0u);
    uint32_t a = CALL("CreateCompatibleDC", 0), b = CALL("CreateCompatibleDC", 0);
    uint32_t olda = CALL("SelectObject", a, src), oldb = CALL("SelectObject", b, A32(1));
    int top = down ? (int)A32(2) : h - (int)A32(2) - lines;
    CALL("BitBlt", b, 0, (uint32_t)top, (uint32_t)w, (uint32_t)lines, a, 0, 0, 0x00CC0020u);
    CALL("SelectObject", a, olda), CALL("SelectObject", b, oldb);
    CALL("DeleteDC", a), CALL("DeleteDC", b), CALL("DeleteObject", src);
    RET(lines, 7);
}

/* ------------------------------------------------------- WINMM, ADVAPI32 */

/* The "auxiliary" devices are a sound card's own CD and line inputs. */
ANSWER(m_auxGetNumDevs, 0, 0)
ANSWER(m_auxGetDevCapsA, 2, 3)                       /* MMSYSERR_BADDEVICEID */
ANSWER(m_auxGetVolume, 2, 2)
ANSWER(m_auxSetVolume, 2, 2)
ANSWER(a_RegFlushKey, 0, 1)

const win32hle_shim winmore_shims[] = {
    { "FindResourceExA", k_FindResourceExA }, { "GetProfileIntA", k_GetProfileIntA },
    { "GetShortPathNameA", k_GetShortPathNameA }, { "IsBadStringPtrA", k_IsBadStringPtr },
    { "IsBadStringPtrW", k_IsBadStringPtr }, { "IsDBCSLeadByte", k_IsDBCSLeadByte }, { "SearchPathA", k_SearchPathA },
    { "lstrcpyW", k_lstrcpyW },

    { "CharNextA", u_CharNextA }, { "CharToOemA", u_CharToOemA }, { "OemToCharA", u_CharToOemA },
    { "SetPropA", u_SetPropA }, { "GetPropA", u_GetPropA }, { "RemovePropA", u_RemovePropA },
    { "IsChild", u_IsChild }, { "IsIconic", u_IsIconic }, { "IsZoomed", u_IsZoomed },
    { "GetLastActivePopup", u_GetLastActivePopup }, { "ShowOwnedPopups", u_ShowOwnedPopups },
    { "InSendMessage", u_InSendMessage }, { "GetSystemMenu", u_GetSystemMenu },
    { "SetMenuItemBitmaps", u_SetMenuItemBitmaps }, { "GetMenuCheckMarkDimensions", u_GetMenuCheckMarkDimensions },
    { "TranslateMDISysAccel", u_TranslateMDISysAccel }, { "SetWindowContextHelpId", u_SetWindowContextHelpId },
    { "UnregisterClassA", u_UnregisterClassA }, { "DestroyCursor", u_DestroyCursor }, { "DestroyIcon", u_DestroyIcon },
    { "CountClipboardFormats", u_CountClipboardFormats }, { "IsClipboardFormatAvailable", u_IsClipboardFormatAvailable },
    { "RegisterClipboardFormatA", u_RegisterClipboardFormatA }, { "GetDoubleClickTime", u_GetDoubleClickTime },
    { "GetDialogBaseUnits", u_GetDialogBaseUnits }, { "MapDialogRect", u_MapDialogRect },
    { "GetMessageTime", u_GetMessageTime }, { "GetMessagePos", u_GetMessagePos },
    { "GetWindowThreadProcessId", u_GetWindowThreadProcessId }, { "GetClassLongA", u_GetClassLongA },
    { "GetWindowPlacement", u_GetWindowPlacement }, { "SetWindowPlacement", u_SetWindowPlacement },
    { "SetDlgItemInt", u_SetDlgItemInt }, { "GetDlgItemInt", u_GetDlgItemInt }, { "CheckRadioButton", u_CheckRadioButton },
    { "SystemParametersInfoA", u_SystemParametersInfoA },
    { "GetScrollInfo", u_GetScrollInfo }, { "SetScrollInfo", u_SetScrollInfo }, { "GetScrollPos", u_GetScrollPos },
    { "SetScrollPos", u_SetScrollPos }, { "GetScrollRange", u_GetScrollRange }, { "SetScrollRange", u_SetScrollRange },
    { "ShowScrollBar", u_ShowScrollBar },
    { "DrawFocusRect", u_DrawFocusRect }, { "DrawEdge", u_DrawEdge }, { "InvertRect", u_InvertRect },
    { "InvalidateRgn", u_InvalidateRgn }, { "GetWindowDC", u_GetWindowDC }, { "GetDCEx", u_GetDCEx },
    { "TabbedTextOutA", u_TabbedTextOutA },

    { "GetMapMode", g_GetMapMode }, { "SetMapMode", g_SetMapMode }, { "LPtoDP", g_LPtoDP },
    { "GetROP2", g_GetROP2 }, { "SetROP2", g_SetROP2 }, { "GetPolyFillMode", g_GetPolyFillMode },
    { "SetPolyFillMode", g_SetPolyFillMode }, { "GetStretchBltMode", g_GetStretchBltMode },
    { "SetStretchBltMode", g_SetStretchBltMode }, { "SetMapperFlags", g_SetMapperFlags },
    { "SetTextCharacterExtra", g_SetTextCharacterExtra }, { "SetTextJustification", g_SetTextJustification },
    { "GetTextAlign", g_GetTextAlign }, { "UnrealizeObject", g_UnrealizeObject }, { "SetBrushOrgEx", g_SetBrushOrgEx },
    { "GetNearestColor", g_GetNearestColor },
    { "GetViewportExtEx", g_GetExt }, { "GetWindowExtEx", g_GetExt }, { "GetViewportOrgEx", g_GetOrg },
    { "GetWindowOrgEx", g_GetOrg }, { "SetViewportExtEx", g_SetExt }, { "SetWindowExtEx", g_SetExt },
    { "GetClipBox", g_GetClipBox }, { "IntersectClipRect", g_IntersectClipRect }, { "ExcludeClipRect", g_ExcludeClipRect },
    { "OffsetClipRgn", g_OffsetClipRgn }, { "ExtSelectClipRgn", g_ExtSelectClipRgn },
    { "PtVisible", g_PtVisible }, { "RectVisible", g_RectVisible }, { "ExtTextOutA", g_ExtTextOutA },
    { "SetDIBits", g_SetDIBits },

    { "auxGetNumDevs", m_auxGetNumDevs }, { "auxGetDevCapsA", m_auxGetDevCapsA },
    { "auxGetVolume", m_auxGetVolume }, { "auxSetVolume", m_auxSetVolume }, { "RegFlushKey", a_RegFlushKey },
    { 0, 0 }
};
