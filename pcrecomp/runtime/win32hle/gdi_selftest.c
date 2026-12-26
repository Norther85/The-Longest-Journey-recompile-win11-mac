/*
 * gdi_selftest.c - a GDI game's drawing path and a RIFF read, through the
 * shims as a guest calls them (hle_call_guest on their import VAs):
 *
 *   - a 16-bit 5-5-5 bottom-up DIB section, selected into a memory DC and
 *     BitBlt to a window DC, lands in the window surface the right way up
 *     and converted to 32-bit, and a clip region keeps a column out;
 *   - mmioDescend finds a RIFF form and a chunk in it, mmioRead reads it;
 *   - CreateFontA's width stretches its text as CreateFontIndirectA's lfWidth
 *     does (where a TrueType font is installed to measure);
 *   - DrawTextA breaks lines, measures them and draws inside its rectangle.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "win32hle.h"
#include "host.h"

static int fails;
static void ok(const char *what, int cond) { if (!cond) { printf("FAIL %s\n", what); fails++; } }
static uint32_t call(const char *name, int n, const uint32_t *a) { return hle_call_guest(hle_resolve(name), n, a); }
#define A(p) hle_va(p)                               /* what the guest is handed lives in guest memory */

const recomp_dispatch_entry_t recomp_dispatch_table[1];
const uint32_t recomp_dispatch_count = 0;

int main(void) {
    recomp_host_init();

    /* the screen: 4x2, 32-bit */
    static uint32_t screen[4 * 2];
    hle_gdi_window_surface((uint8_t *)screen, 4, 2, 16, 32);

    /* a 2x2 BI_RGB 16bpp DIB: bottom-up, so its first row in memory is the bottom one */
    uint8_t *bmi = (uint8_t *)hle_alloc(40);
    bmi[0] = 40, bmi[4] = 2, bmi[8] = 2, bmi[12] = 1, bmi[14] = 16;
    uint32_t *bits = (uint32_t *)hle_alloc(4);
    uint32_t a1[6] = { 0, A(bmi), 0, A(bits), 0, 0 };
    uint32_t dib = call("CreateDIBSection", 6, a1);
    ok("CreateDIBSection", dib && *bits);
    uint16_t *px = (uint16_t *)hle_ptr(*bits);         /* rows are 4 bytes: 2 pixels */
    px[0] = 0x7C00, px[1] = 0x03E0;                       /* bottom row: red, green */
    px[2] = 0x001F, px[3] = 0x7FFF;                       /* top row: blue, white */

    uint32_t z = 0;
    uint32_t mem = call("CreateCompatibleDC", 1, &z);
    uint32_t a2[2] = { mem, dib };
    call("SelectObject", 2, a2);
    uint32_t win = call("GetDC", 1, &z);
    uint32_t a3[9] = { win, 1, 0, 2, 2, mem, 0, 0, 0x00CC0020u };   /* SRCCOPY to (1,0) */
    call("BitBlt", 9, a3);
    ok("top row blue", screen[1] == 0x0000FF);
    ok("top row white", screen[2] == 0xFFFFFF);
    ok("bottom row red", screen[4 + 1] == 0xFF0000);
    ok("bottom row green", screen[4 + 2] == 0x00FF00);
    ok("left of the blit untouched", screen[0] == 0 && screen[4] == 0);

    /* clip to x < 2: the second column stays */
    memset(screen, 0, sizeof screen);
    uint32_t *rc = (uint32_t *)hle_alloc(16);
    rc[2] = rc[3] = 2;
    uint32_t rgn = call("CreateRectRgnIndirect", 1, (uint32_t[]){ A(rc) });
    call("SelectClipRgn", 2, (uint32_t[]){ win, rgn });
    call("BitBlt", 9, a3);
    ok("clipped: inside", screen[1] == 0x0000FF);
    ok("clipped: outside", screen[2] == 0);

    /* RIFF: "RIFF" n "WAVE" "fmt " 4 [1 2 3 4] "data" 2 [9 9] */
    static const uint8_t riff[] = { 'R','I','F','F', 26,0,0,0, 'W','A','V','E', 'f','m','t',' ', 4,0,0,0, 1,2,3,4,
                                    'd','a','t','a', 2,0,0,0, 9,9 };
    FILE *f = fopen("/tmp/hle_selftest.wav", "wb");
    fwrite(riff, 1, sizeof riff, f);
    fclose(f);
    hle_set_drive('Z', "/");
    uint32_t h = call("mmioOpenA", 3, (uint32_t[]){ hle_scratch_copy("Z:\\tmp\\hle_selftest.wav", 25), 0, 0 });
    ok("mmioOpenA", h != 0);
    uint32_t *form = (uint32_t *)hle_alloc(20), *ck = (uint32_t *)hle_alloc(20);
    form[2] = 0x45564157u;                               /* 'WAVE' */
    ok("descend RIFF WAVE", call("mmioDescend", 4, (uint32_t[]){ h, A(form), 0, 0x20 }) == 0);
    ck[0] = 0x61746164u;                                 /* 'data': past 'fmt ' */
    ok("find data", call("mmioDescend", 4, (uint32_t[]){ h, A(ck), A(form), 0x10 }) == 0 && ck[1] == 2);
    uint8_t *got = (uint8_t *)hle_alloc(4);
    ok("read data", call("mmioRead", 3, (uint32_t[]){ h, A(got), 4 }) == 2 && got[0] == 9 && got[1] == 9);
    call("mmioClose", 2, (uint32_t[]){ h, 0 });

    /* a font's width: CreateFontA's as LOGFONT's lfWidth */
    {
        uint32_t dc = call("CreateCompatibleDC", 1, (uint32_t[]){ 0 });
        const char *face = "Arial";
        uint32_t fa = hle_scratch_copy(face, (uint32_t)strlen(face) + 1);
        uint32_t *sz = (uint32_t *)hle_alloc(8);
        uint32_t text = hle_scratch_copy("MMMM", 5);
        int cx[3];
        for (int i = 0; i < 3; i++) {
            uint32_t f;
            if (i < 2) {
                uint32_t a[14] = { (uint32_t)-20, i ? 20u : 0u, 0, 0, 400, 0, 0, 0, 0, 0, 0, 0, 0, fa };
                f = call("CreateFontA", 14, a);
            } else {                                     /* LOGFONTA: height, width, ..., face at +28 */
                uint8_t *lf = (uint8_t *)hle_alloc(60);
                memset(lf, 0, 60);
                ((int32_t *)lf)[0] = -20, ((int32_t *)lf)[1] = 20, ((int32_t *)lf)[4] = 400;
                memcpy(lf + 28, face, strlen(face) + 1);
                f = call("CreateFontIndirectA", 1, (uint32_t[]){ A(lf) });
            }
            call("SelectObject", 2, (uint32_t[]){ dc, f });
            sz[0] = sz[1] = 0;
            call("GetTextExtentPoint32A", 4, (uint32_t[]){ dc, text, 4, A(sz) });
            cx[i] = (int)sz[0];
        }
        if (cx[0] > 0) {
            ok("CreateFontA's width widens its text", cx[1] > cx[0]);
            ok("...as CreateFontIndirectA's lfWidth does", cx[1] == cx[2]);
        } else {
            printf("(no TrueType font to measure: CreateFontA's width not checked)\n");
        }
    }

    /* DrawTextA into a 32-bit surface of 200x100 */
    {
        static uint32_t surface[200 * 100];
        uint32_t dc = hle_gdi_surface_dc((uint8_t *)surface, 200, 100, 800, 32), face = hle_guest_strdup("Arial"), *b = (uint32_t *)hle_alloc(16);
        uint32_t a[14] = { (uint32_t)-11, 0, 0, 0, 400, 0, 0, 0, 0, 0, 0, 0, 0, face };
        call("SelectObject", 2, (uint32_t[]){ dc, call("CreateFontA", 14, a) });
        call("SetBkMode", 2, (uint32_t[]){ dc, 1 });
        call("SetTextColor", 2, (uint32_t[]){ dc, 0x0000FFu });       /* red */
#define DRAW(text, l, t, r, bo, fmt) (b[0] = (uint32_t)(l), b[1] = (uint32_t)(t), b[2] = (uint32_t)(r), b[3] = (uint32_t)(bo), \
        call("DrawTextA", 5, (uint32_t[]){ dc, hle_guest_strdup(text), 0xFFFFFFFFu, A(b), (uint32_t)(fmt) }))
        uint32_t h = DRAW("word", 10, 20, 11, 21, 0x400), word = b[2] - 10;
        ok("DT_CALCRECT: one line", h > 8 && b[3] == 20 + h && b[0] == 10 && b[1] == 20 && word > 10);
        ok("DT_CALCRECT: CR LF, LF, and one at the end", DRAW("word\r\nword\nword\n", 0, 0, 0, 0, 0x400) == 3 * h && b[2] == word);
        ok("DT_WORDBREAK: two lines of two words", DRAW("word word word word", 0, 0, (int)(2 * word + word / 2), 0, 0x410) == 2 * h &&
           b[2] > 2 * word && b[2] < 3 * word);
        ok("DT_WORDBREAK: a word wider than the room", DRAW("word word", 0, 0, 3, 0, 0x410) == 2 * h && b[2] == word);
        uint32_t amp = (DRAW("a&b", 0, 0, 0, 0, 0x400), b[2]);
        ok("DT_NOPREFIX keeps the '&'", (DRAW("a&b", 0, 0, 0, 0, 0xC00), b[2]) > amp && (DRAW("ab", 0, 0, 0, 0, 0xC00), b[2]) == amp);
        uint32_t tab = (DRAW("\t", 0, 0, 0, 0, 0x440), b[2]);
        ok("DT_EXPANDTABS", tab > 8 && (DRAW("a\t", 0, 0, 0, 0, 0x440), b[2]) == tab);
        DRAW("word word word word word", 50, 40, 120, 48, 0x111 & ~0x100);     /* centred, wrapped, cut off by the rectangle */
        int in = 0, out = 0, other = 0;
        for (int i = 0; i < 200 * 100; i++) {
            int x = i % 200, y = i / 200;
            if (!surface[i]) continue;
            if (x >= 50 && x < 120 && y >= 40 && y < 48) in++; else out++;
            other |= (surface[i] & 0xFFFF) != 0;
        }
        ok("DrawTextA draws in its rectangle only, in its colour", in > 20 && !out && !other);
        hle_gdi_release_dc(dc);
    }

    printf("%s: %d failure(s)\n", fails ? "FAIL" : "ok", fails);
    return fails != 0;
}
