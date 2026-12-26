/*
 * d3d_selftest.c - DirectX 5's Direct3D, called through the objects' own
 * method tables at the offsets a game compiled against the SDK uses.
 *
 *   - a HAL is refused on a target in system memory, a software device is not;
 *   - IDirect3DViewport2::TransformVertices gives places on the screen, the
 *     rectangle around them and clip flags;
 *   - what The Longest Journey does with it: the rectangle a character covers
 *     is asked for, and the depth buffer cleared there before the next frame.
 *     Answered with "ok" and nothing written, the rectangle is empty and the
 *     depths of the last frame cut stripes into this one.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "win32hle.h"
#include "host.h"

static int fails;
static void ok(const char *what, int cond) { if (!cond) { printf("FAIL %s\n", what); fails++; } }
static uint32_t call(const char *name, int n, const uint32_t *a) { return hle_call_guest(hle_resolve(name), n, a); }
/* method at `offset` of an object's table, `this` first */
static uint32_t vcall(uint32_t obj, uint32_t offset, int n, const uint32_t *a) { return hle_call_guest(MEM32(MEM32(obj) + offset), n, a); }
#define V(obj, offset, ...) vcall(obj, offset, (int)(sizeof((uint32_t[]){ obj, __VA_ARGS__ }) / 4), (uint32_t[]){ obj, __VA_ARGS__ })
#define A(p) hle_va(p)

const recomp_dispatch_entry_t recomp_dispatch_table[1];
const uint32_t recomp_dispatch_count = 0;

/* IDirect3D2 */
#define CREATE_VIEWPORT 0x18
#define CREATE_DEVICE 0x20
/* IDirect3DDevice2 */
#define ADD_VIEWPORT 0x18
#define BEGIN_SCENE 0x28
#define END_SCENE 0x2C
#define SET_CURRENT_VIEWPORT 0x34
#define SET_RENDER_STATE 0x5C
#define SET_TRANSFORM 0x68
#define DRAW_PRIMITIVE 0x74
/* IDirect3DViewport2 */
#define TRANSFORM_VERTICES 0x18
#define CLEAR 0x30
#define SET_VIEWPORT2 0x44

static uint32_t f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float u2f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

static uint32_t g_dd4, g_vp, g_dev, g_target;
static uint32_t surface(int w, int h, uint32_t caps) {
    uint32_t d = A(hle_alloc(124)), out = A(hle_alloc(4));
    MEM32(d) = 124;
    MEM32(d + 4) = 0x1 | 0x2 | 0x4 | 0x1000;             /* CAPS HEIGHT WIDTH PIXELFORMAT */
    MEM32(d + 8) = (uint32_t)h, MEM32(d + 12) = (uint32_t)w;
    MEM32(d + 72) = 32;
    if (caps & 0x20000) MEM32(d + 76) = 0x400, MEM32(d + 84) = 16, MEM32(d + 92) = 0xFFFF;
    else MEM32(d + 76) = 0x40, MEM32(d + 84) = 16, MEM32(d + 88) = 0xF800, MEM32(d + 92) = 0x07E0, MEM32(d + 96) = 0x001F;
    MEM32(d + 104) = caps;
    uint32_t a[4] = { g_dd4, d, out, 0 };
    ok("CreateSurface", call("IDirectDraw4::CreateSurface", 4, a) == 0 && MEM32(out));
    return MEM32(out);
}
static uint32_t pixel(int x, int y) {
    uint32_t d = A(hle_alloc(124));
    MEM32(d) = 124;
    uint32_t lk[5] = { g_target, 0, d, 0, 0 }, un[2] = { g_target, 0 };
    call("IDirectDrawSurface::Lock", 5, lk);
    uint32_t c = MEM16(MEM32(d + 36) + (uint32_t)y * MEM32(d + 16) + 2 * (uint32_t)x);
    call("IDirectDrawSurface::Unlock", 2, un);
    return c;
}

/* D3DTRANSFORMDATA and room for four vertices of 32 bytes in and out */
static uint32_t g_t, g_in, g_out, g_hom, g_off;
static uint32_t transform(int n, const float (*p)[3], uint32_t flags) {
    memset(hle_ptr(g_t), 0xCC, 0x34);                    /* what the caller's stack happens to hold */
    memset(hle_ptr(g_out), 0xCC, 4 * 32), memset(hle_ptr(g_hom), 0xCC, 4 * 16);
    MEM32(g_t) = 0x34, MEM32(g_t + 4) = g_in, MEM32(g_t + 8) = 32, MEM32(g_t + 12) = g_out, MEM32(g_t + 16) = 32;
    MEM32(g_t + 20) = g_hom, MEM32(g_t + 24) = 0x3F, MEM32(g_off) = 0xCCCCCCCCu;
    for (int i = 0; i < n; i++) memcpy(hle_ptr(g_in + 32 * (uint32_t)i), p[i], 12);
    return V(g_vp, TRANSFORM_VERTICES, (uint32_t)n, g_t, flags, g_off);
}
static int at(int i, float x, float y, float z, float rhw) {
    uint32_t o = g_out + 32 * (uint32_t)i;
    return u2f(MEM32(o)) == x && u2f(MEM32(o + 4)) == y && u2f(MEM32(o + 8)) == z && u2f(MEM32(o + 12)) == rhw && MEM32(o + 16) == 0xCCCCCCCCu;
}

/* a square of one colour at distance z, two triangles of D3DLVERTEX */
static void square(float half, float z, uint32_t color) {
    static const float c[6][2] = { { -1, 1 }, { 1, 1 }, { 1, -1 }, { -1, 1 }, { 1, -1 }, { -1, -1 } };
    uint32_t v = A(hle_alloc(6 * 32));
    for (uint32_t i = 0; i < 6; i++)
        MEM32(v + 32 * i) = f2u(c[i][0] * half), MEM32(v + 32 * i + 4) = f2u(c[i][1] * half), MEM32(v + 32 * i + 8) = f2u(z), MEM32(v + 32 * i + 16) = color;
    V(g_dev, BEGIN_SCENE);
    ok("DrawPrimitive", V(g_dev, DRAW_PRIMITIVE, 4, 2, v, 6, 0) == 0);
    V(g_dev, END_SCENE);
}

int main(void) {
    recomp_host_init();
    uint32_t out = A(hle_alloc(4)), iid = A(hle_alloc(16));
    uint32_t a0[3] = { 0, out, 0 };
    call("DirectDrawCreate", 3, a0);
    uint32_t dd = MEM32(out);
    static const uint8_t dd4[16] = { 0x9A, 0x50, 0x59, 0x9C, 0xBD, 0x39, 0xD1, 0x11, 0x8C, 0x4A, 0x00, 0xC0, 0x4F, 0xD9, 0x30, 0xC5 };
    static const uint8_t d3d2[16] = { 0xC1, 0x1E, 0xAE, 0x6A, 0x2A, 0x66, 0xD0, 0x11, 0x88, 0x9D, 0x00, 0xAA, 0x00, 0xBB, 0xB7, 0x6A };
    static const uint8_t hal[16] = { 0xE0, 0x3D, 0xE6, 0x84, 0xAA, 0x46, 0xCF, 0x11, 0x81, 0x6F, 0x00, 0x00, 0xC0, 0x20, 0x15, 0x6E };
    static const uint8_t rgb[16] = { 0x60, 0x5C, 0x66, 0xA4, 0x73, 0x26, 0xCF, 0x11, 0xA3, 0x1A, 0x00, 0xAA, 0x00, 0xB9, 0x33, 0x56 };
    memcpy(hle_ptr(iid), dd4, 16);
    ok("IDirectDraw4", V(dd, 0, iid, out) == 0);
    g_dd4 = MEM32(out);
    memcpy(hle_ptr(iid), d3d2, 16);
    ok("IDirect3D2", V(dd, 0, iid, out) == 0 && MEM32(out));
    uint32_t d3d = MEM32(out);

    /* offscreen | 3D device, in system memory; and its z-buffer */
    g_target = surface(64, 48, 0x40 | 0x2000 | 0x800);
    uint32_t z = surface(64, 48, 0x20000 | 0x800), attach[2] = { g_target, z };
    call("IDirectDrawSurface::AddAttachedSurface", 2, attach);
    memcpy(hle_ptr(iid), hal, 16);
    ok("a HAL is refused in system memory", V(d3d, CREATE_DEVICE, iid, g_target, out) == 0x887602F5u);
    memcpy(hle_ptr(iid), rgb, 16);
    ok("a software device is not", V(d3d, CREATE_DEVICE, iid, g_target, out) == 0 && MEM32(out));
    g_dev = MEM32(out);
    V(d3d, CREATE_VIEWPORT, out, 0);
    g_vp = MEM32(out);
    V(g_dev, ADD_VIEWPORT, g_vp);
    uint32_t p = A(hle_alloc(44));                       /* D3DVIEWPORT2: 8,4 40x20 */
    const uint32_t vp2[11] = { 44, 8, 4, 40, 20, f2u(-1), f2u(1), f2u(2), f2u(2), 0, f2u(1) };
    memcpy(hle_ptr(p), vp2, 44);
    V(g_vp, SET_VIEWPORT2, p);
    V(g_dev, SET_CURRENT_VIEWPORT, g_vp);
    uint32_t m = A(hle_alloc(64));                       /* x/z, y/z, 1 - 1/z */
    const float proj[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 0, 0, -1, 0 };
    memcpy(hle_ptr(m), proj, 64);
    V(g_dev, SET_TRANSFORM, 3, m);

    g_t = A(hle_alloc(0x34)), g_in = A(hle_alloc(4 * 32)), g_out = A(hle_alloc(4 * 32)), g_hom = A(hle_alloc(4 * 16)), g_off = A(hle_alloc(4));
    static const float two[2][3] = { { 0, 0, 2 }, { 1, 1, 2 } };
    ok("TransformVertices", transform(2, two, 2) == 0);
    ok("the middle of the view", at(0, 28, 14, 0.5f, 0.5f));
    ok("half way to its corner", at(1, 38, 9, 0.5f, 0.5f));
    ok("the rectangle around both", MEM32(g_t + 0x24) == 28 && MEM32(g_t + 0x28) == 9 && MEM32(g_t + 0x2C) == 38 && MEM32(g_t + 0x30) == 14);
    ok("no clip flags unasked", MEM32(g_t + 0x1C) == 0 && MEM32(g_t + 0x20) == 0 && MEM32(g_off) == 0 && MEM32(g_hom) == 0xCCCCCCCCu);
    static const float wide[2][3] = { { -4, 0, 2 }, { 4, 0, 2 } };
    ok("a place beyond the edge, unclipped", transform(2, wide, 2) == 0 && at(0, -12, 14, 0.5f, 0.5f) && at(1, 68, 14, 0.5f, 0.5f));

    static const float out4[4][3] = { { -4, 0, 2 }, { 4, 3, 2 }, { 0, -3, 2 }, { 0, 0, 0.5f } };
    ok("clipped", transform(4, out4, 1) == 0);
    ok("left; right and top; bottom; front", MEM32(g_hom) == 1 && MEM32(g_hom + 16) == 6 && MEM32(g_hom + 32) == 8 && MEM32(g_hom + 48) == 0x10);
    ok("x y z before the division", u2f(MEM32(g_hom + 4)) == -4 && u2f(MEM32(g_hom + 8)) == 0 && u2f(MEM32(g_hom + 12)) == 1);
    ok("no one edge has them all outside", MEM32(g_t + 0x1C) == 0 && MEM32(g_t + 0x20) == 0x1F && MEM32(g_off) == 0);
    static const float left[2][3] = { { -4, 0, 2 }, { -3, 1, 2 } }, mixed[2][3] = { { -4, 0, 2 }, { 1, 1, 2 } };
    transform(2, left, 1);
    ok("all of them left of it", MEM32(g_t + 0x1C) == 1 && MEM32(g_t + 0x20) == 1 && MEM32(g_off) == 1);
    transform(2, mixed, 1);
    ok("one of them", MEM32(g_t + 0x1C) == 0 && MEM32(g_t + 0x20) == 1 && MEM32(g_off) == 0 && at(1, 38, 9, 0.5f, 0.5f) && MEM32(g_out) == 0xCCCCCCCCu);
    MEM32(g_t) = 0x30;
    ok("a wrong size is refused", V(g_vp, TRANSFORM_VERTICES, 2, g_t, 2, g_off) == 0x80070057u);

    /* a frame with a near thing, and the next, in which it is farther away */
    uint32_t whole = A(hle_alloc(16)), part = A(hle_alloc(16));
    MEM32(whole) = 8, MEM32(whole + 4) = 4, MEM32(whole + 8) = 48, MEM32(whole + 12) = 24;
    V(g_dev, SET_RENDER_STATE, 23, 2);                   /* ZFUNC less */
    V(g_dev, SET_RENDER_STATE, 22, 1);                   /* CULLMODE none */
    V(g_vp, CLEAR, 1, whole, 3);
    square(1, 2, 0xFFFF0000u);
    ok("drawn where TransformVertices puts it", pixel(28, 14) == 0xF800 && pixel(37, 10) == 0xF800 && pixel(39, 10) == 0 && pixel(37, 8) == 0);
    square(1, 3, 0xFF0000FFu);
    ok("hidden by the depths of the last frame", pixel(28, 14) == 0xF800);
    transform(2, (const float[2][3]){ { -1, 1, 2 }, { 1, -1, 2 } }, 2);
    for (uint32_t i = 0; i < 4; i++) MEM32(part + 4 * i) = MEM32(g_t + 0x24 + 4 * i);
    V(g_vp, CLEAR, 1, part, 2);
    square(1, 3, 0xFF0000FFu);
    ok("seen once they are cleared", pixel(28, 14) == 0x001F);

    if (!fails) printf("ok\n");
    return fails != 0;
}
