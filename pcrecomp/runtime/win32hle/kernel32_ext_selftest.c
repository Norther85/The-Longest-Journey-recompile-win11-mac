/*
 * kernel32_ext_selftest.c - drives the file-I/O, Global*, and .ini shims from a
 * synthetic lifted guest: write a file and read it back, round-trip a Global
 * block, and write then read an .ini key. Headless, no game.
 */
#define RECOMP_GENERATED_CODE
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include "win32hle.h"

#define ENTRY_VA 0x00401000u
#define GENERIC_WRITE 0x40000000u
#define GENERIC_READ  0x80000000u
#define CREATE_ALWAYS 2u
#define OPEN_EXISTING 3u

static int fails;
static void ok(const char *w, int c) { if (!c) { printf("FAIL %s\n", w); fails++; } }
#define GUEST_PROLOGUE(va) \
    uint32_t _cf = 0; uint32_t _flag_k = FK_NONE; uint32_t _flag_a = 0, _flag_b = 0; RECOMP_ENTER(va)

static uint32_t V_Create, V_Read, V_Write, V_Close, V_GAlloc, V_GLock, V_GFree,
                V_WriteIni, V_GetIni;

/* scratch guest memory (VAs, made in main) */
static const char g_ini_host[] = "/tmp/win32hle_k32ext.ini";
static uint32_t g_path, g_ini, g_sec, g_key, g_val, g_payload, g_readbuf, g_inibuf;
static uint32_t g_io;     /* bytes read/written out-param */

static int mem_eq;
static uint32_t g_global_ptr;
static int ini_ok;

static void guest(void) {
    GUEST_PROLOGUE(ENTRY_VA);

    /* h = CreateFileA(path, GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0) */
    PUSH32(esp, 0); PUSH32(esp, 0); PUSH32(esp, CREATE_ALWAYS); PUSH32(esp, 0);
    PUSH32(esp, 0); PUSH32(esp, GENERIC_WRITE); PUSH32(esp, g_path);
    RECOMP_ICALL(V_Create);
    uint32_t h = eax;
    /* WriteFile(h, payload, 16, &io, 0) */
    PUSH32(esp, 0); PUSH32(esp, g_io); PUSH32(esp, 16);
    PUSH32(esp, g_payload); PUSH32(esp, h);
    RECOMP_ICALL(V_Write);
    PUSH32(esp, h); RECOMP_ICALL(V_Close);

    /* h = CreateFileA(path, GENERIC_READ, 0, 0, OPEN_EXISTING, 0, 0); ReadFile */
    PUSH32(esp, 0); PUSH32(esp, 0); PUSH32(esp, OPEN_EXISTING); PUSH32(esp, 0);
    PUSH32(esp, 0); PUSH32(esp, GENERIC_READ); PUSH32(esp, g_path);
    RECOMP_ICALL(V_Create);
    h = eax;
    PUSH32(esp, 0); PUSH32(esp, g_io); PUSH32(esp, 16);
    PUSH32(esp, g_readbuf); PUSH32(esp, h);
    RECOMP_ICALL(V_Read);
    PUSH32(esp, h); RECOMP_ICALL(V_Close);
    mem_eq = (MEM32(g_io) == 16) && memcmp(hle_ptr(g_payload), hle_ptr(g_readbuf), 16) == 0;

    /* p = GlobalAlloc(GMEM_ZEROINIT, 32); GlobalLock(p); write; GlobalFree */
    PUSH32(esp, 32); PUSH32(esp, 0x40); RECOMP_ICALL(V_GAlloc);
    uint32_t p = eax;
    PUSH32(esp, p); RECOMP_ICALL(V_GLock);
    uint32_t locked = eax;
    MEM32(locked) = 0xABCD1234u;
    g_global_ptr = (p && locked == p && MEM32(p) == 0xABCD1234u);
    PUSH32(esp, p); RECOMP_ICALL(V_GFree);

    /* WritePrivateProfileStringA(sec,key,val,ini); GetPrivateProfileStringA back */
    PUSH32(esp, g_ini); PUSH32(esp, g_val);
    PUSH32(esp, g_key); PUSH32(esp, g_sec);
    RECOMP_ICALL(V_WriteIni);
    PUSH32(esp, g_ini); PUSH32(esp, 64);
    PUSH32(esp, g_inibuf); PUSH32(esp, 0 /*default*/);
    PUSH32(esp, g_key); PUSH32(esp, g_sec);
    RECOMP_ICALL(V_GetIni);
    ini_ok = strcmp((const char *)hle_ptr(g_inibuf), "1024") == 0;

    eax = 0;
}

const recomp_dispatch_entry_t recomp_dispatch_table[] = { { ENTRY_VA, guest } };
const uint32_t recomp_dispatch_count = 1;

int main(void) {
    remove(g_ini_host);
    static const uint8_t payload[16] = { 1,2,3,4,5,6,7,8, 9,10,11,12,13,14,15,16 };
    g_path = hle_guest_strdup("/tmp/win32hle_k32ext.dat"), g_ini = hle_guest_strdup(g_ini_host);
    g_sec = hle_guest_strdup("video"), g_key = hle_guest_strdup("width"), g_val = hle_guest_strdup("1024");
    g_payload = hle_va(hle_alloc(16)), memcpy(hle_ptr(g_payload), payload, 16);
    g_readbuf = hle_va(hle_alloc(16)), g_inibuf = hle_va(hle_alloc(64)), g_io = hle_va(hle_alloc(4));
    win32hle_register(win32hle_kernel32);
    win32hle_register(win32hle_kernel32_ext);
    V_Create   = hle_resolve("CreateFileA");
    V_Read     = hle_resolve("ReadFile");
    V_Write    = hle_resolve("WriteFile");
    V_Close    = hle_resolve("CloseHandle");
    V_GAlloc   = hle_resolve("GlobalAlloc");
    V_GLock    = hle_resolve("GlobalLock");
    V_GFree    = hle_resolve("GlobalFree");
    V_WriteIni = hle_resolve("WritePrivateProfileStringA");
    V_GetIni   = hle_resolve("GetPrivateProfileStringA");
    ok("all kernel32_ext shims resolve",
       V_Create && V_Read && V_Write && V_Close && V_GAlloc && V_GLock && V_GFree && V_WriteIni && V_GetIni);

    mach_enter();
    guest();
    mach_leave();

    ok("file write then read round-trips", mem_eq);
    ok("GlobalAlloc/Lock write-through",    g_global_ptr);
    ok(".ini write then read round-trips",  ini_ok);

    /* .ini: a write changes its one line and leaves the rest of the file */
    {
        static const char *before = "; mine\r\n\r\n[One]\r\nalpha = 1\t; a note\r\nBeta = \"two words\"\r\n;gone=1\r\n\r\n[Two]\r\nalpha=3\r\ngone=1";
        static const char *after = "; mine\r\n\r\n[One]\r\nalpha=7\r\nBeta = \"two words\"\r\n;gone=1\r\ngamma=4\r\n\r\n[Two]\r\nalpha=3\r\n[Three]\r\nx=y\r\n";
        static const char *set[][3] = { { "one", "alpha", "7" }, { "One", "gamma", "4" }, { "Two", "gone", NULL }, { "Three", "x", "y" },
                                        { "Two", "never", NULL }, { "Four", "z", "1" }, { "Four", NULL, NULL } };
        char got[1024] = "";
        uint32_t out = hle_va(hle_alloc(64)), a[6];
        FILE *f = fopen(g_ini_host, "wb");
        fputs(before, f), fclose(f);
#define INI_GET(sec, key, size) (a[0] = (sec) ? hle_guest_strdup(sec) : 0, a[1] = (key) ? hle_guest_strdup(key) : 0, \
        a[2] = hle_guest_strdup("none"), a[3] = out, a[4] = (size), a[5] = g_ini, hle_call_guest(V_GetIni, 6, a))
        mach_enter();
        ok(".ini: a quoted value", INI_GET("ONE", "beta", 64) == 9 && !strcmp((char *)hle_ptr(out), "two words"));
        ok(".ini: a short buffer", INI_GET("ONE", "beta", 4) == 3 && !strcmp((char *)hle_ptr(out), "two"));
        ok(".ini: the default", INI_GET("One", "gone", 64) == 4 && !strcmp((char *)hle_ptr(out), "none"));
        ok(".ini: a section's keys", INI_GET("two", (char *)NULL, 64) == 11 && !memcmp(hle_ptr(out), "alpha\0gone\0", 12));
        ok(".ini: the sections", INI_GET((char *)NULL, (char *)NULL, 64) == 8 && !memcmp(hle_ptr(out), "One\0Two\0", 9));
        a[0] = hle_guest_strdup("One"), a[1] = hle_guest_strdup("alpha"), a[2] = 9, a[3] = g_ini;
        ok(".ini: a number with a note after it", hle_call_guest(hle_resolve("GetPrivateProfileIntA"), 4, a) == 1);
        for (size_t i = 0; i < sizeof set / sizeof set[0]; i++) {
            for (int k = 0; k < 3; k++) a[k] = set[i][k] ? hle_guest_strdup(set[i][k]) : 0;
            a[3] = g_ini;
            ok(".ini: written", hle_call_guest(V_WriteIni, 4, a) == 1);
        }
        mach_leave();
        f = fopen(g_ini_host, "rb");
        got[fread(got, 1, sizeof got - 1, f)] = 0;
        fclose(f);
        ok(".ini: lines replaced, added and removed in place", !strcmp(got, after));
        if (strcmp(got, after)) printf("%s\n", got);
    }

    /* A version resource: a PE file with one, made here. */
    {
        static const char *host = "/tmp/win32hle_k32ext.dll";
        uint8_t pe[0x400] = { 'M', 'Z' }, *r = pe + 0x200;
#define PUT16(at, v) (pe[at] = (uint8_t)(v), pe[(at) + 1] = (uint8_t)((v) >> 8))
#define PUT32(at, v) (PUT16(at, v), PUT16((at) + 2, (uint32_t)(v) >> 16))
        PUT32(0x3C, 0x40), PUT32(0x40, 0x4550), PUT16(0x46, 1), PUT16(0x54, 0xE0), PUT16(0x58, 0x10B);
        PUT32(0xC8, 0x1000), PUT32(0xCC, 0x200);         /* the resource directory */
        PUT32(0x144, 0x1000), PUT32(0x148, 0x200), PUT32(0x14C, 0x200);      /* its section */
        PUT16(0x20E, 1), PUT32(0x210, 16), PUT32(0x214, 0x80000018u);
        PUT16(0x226, 1), PUT32(0x228, 1), PUT32(0x22C, 0x80000030u);
        PUT16(0x23E, 1), PUT32(0x240, 0x409), PUT32(0x244, 0x48);
        PUT32(0x248, 0x1060);
        /* nodes: the root with a 4-byte value, one table, one text */
        uint32_t at = 0x60, root = at, info, table, item;
#define NODE(var, vlen, istext, key) do { at = (at + 3) & ~3u; var = at; r[at + 2] = (vlen), r[at + 4] = (istext); at += 6; \
        for (const char *q = key; ; q++, at += 2) { r[at] = (uint8_t)*q; if (!*q) break; } at = (at + 2 + 3) & ~3u; } while (0)
        NODE(root, 4, 0, "VS_VERSION_INFO"); r[at] = 0xBD, r[at + 1] = 0x04, r[at + 2] = 0xEF, r[at + 3] = 0xFE, at += 4;
        NODE(info, 0, 1, "StringFileInfo");
        NODE(table, 0, 1, "040904b0");
        NODE(item, 4, 1, "PrivateBuild"); r[at] = '1', r[at + 2] = '4', r[at + 4] = '2', at += 8;
        r[root] = (uint8_t)(at - root), r[root + 1] = (uint8_t)((at - root) >> 8);
        r[info] = (uint8_t)(at - info), r[table] = (uint8_t)(at - table), r[item] = (uint8_t)(at - item);
        PUT32(0x24C, at - root);
        FILE *f = fopen(host, "wb");
        fwrite(pe, 1, sizeof pe, f), fclose(f);
        hle_path_changed();
        win32hle_register(win32hle_advapi32);
        uint32_t name = hle_guest_strdup(host), out = hle_va(hle_alloc(16)), a[4] = { name, out };
        mach_enter();
        uint32_t size = hle_call_guest(hle_resolve("GetFileVersionInfoSizeA"), 2, a);
        uint32_t buf = hle_va(hle_alloc(size + 4));
        a[1] = 0, a[2] = size, a[3] = buf;
        ok("version: the resource is found", size >= at - root && hle_call_guest(hle_resolve("GetFileVersionInfoA"), 4, a) == 1);
        a[0] = buf, a[1] = hle_guest_strdup("\\StringFileInfo\\040904B0\\privatebuild"), a[2] = out, a[3] = out + 4;
        ok("version: a text", hle_call_guest(hle_resolve("VerQueryValueA"), 4, a) == 1 && MEM32(out + 4) == 4 &&
           !strcmp((char *)hle_ptr(MEM32(out)), "142"));
        a[1] = hle_guest_strdup("\\");
        ok("version: the fixed part", hle_call_guest(hle_resolve("VerQueryValueA"), 4, a) == 1 && MEM32(out + 4) == 4 &&
           MEM32(MEM32(out)) == 0xFEEF04BDu);
        a[1] = hle_guest_strdup("\\StringFileInfo\\040904b0\\Private");
        ok("version: no such text", hle_call_guest(hle_resolve("VerQueryValueA"), 4, a) == 0);
        a[0] = g_ini, a[1] = out;
        ok("version: a file without one", hle_call_guest(hle_resolve("GetFileVersionInfoSizeA"), 2, a) == 0);
        mach_leave();
        remove(host);
    }

    /* A mod's overlay: its file read instead of the game's, the game's where
     * it has none, writes into the overlay (the game's file copied first when
     * kept), and the game's files untouched. */
    {
        char p[1024], q[1024];
        FILE *f;
        system("rm -rf /tmp/hleov && mkdir -p /tmp/hleov/game/maps /tmp/hleov/mod");
        /* Paths come back resolved (macOS's /tmp is /private/tmp), and a
         * case-insensitive disk (APFS) finds a file by the spelling asked. */
        char root[4096], want[4200];                      /* realpath's buffer is PATH_MAX (fortified glibc checks) */
        if (!realpath("/tmp/hleov", root)) snprintf(root, sizeof root, "/tmp/hleov");
        f = fopen("/tmp/hleov/game/rules.ini", "w"); fputs("base", f); fclose(f);
        f = fopen("/tmp/hleov/game/maps/a.map", "w"); fputs("map", f); fclose(f);
        f = fopen("/tmp/hleov/mod/RULES.INI", "w"); fputs("mod", f); fclose(f);
        hle_set_drive('C', "/tmp/hleov/game");
        hle_set_overlay("/tmp/hleov/game", "/tmp/hleov/mod");
        ok("overlay: the mod's file is read", hle_host_path("C:\\rules.ini", p, sizeof p) && strcasestr(p, "/mod/RULES.INI"));
        ok("overlay: the game's where the mod has none", hle_host_path("C:\\maps\\a.map", p, sizeof p) && strstr(p, "/game/maps/a.map"));
        hle_host_path_for_write("C:\\saves\\one.sav", p, sizeof p, 0);
        snprintf(want, sizeof want, "%s/mod/saves/one.sav", root);
        ok("overlay: a new file goes to the mod, its directory made", !strcmp(p, want) &&
           access("/tmp/hleov/mod/saves", F_OK) == 0);
        hle_host_path_for_write("C:\\maps\\a.map", p, sizeof p, 1);
        f = fopen(p, "r");
        ok("overlay: a kept file is copied into the mod first", f && fgets(q, sizeof q, f) && !strcmp(q, "map") &&
           strstr(p, "/mod/maps/a.map"));
        if (f) fclose(f);
        ok("overlay: the game's files untouched", access("/tmp/hleov/game/saves", F_OK) != 0);
        snprintf(want, sizeof want, "%s/game", root);
        ok("overlay: a directory stays the game's (the cwd)", hle_host_path("C:\\", p, sizeof p) && !strcmp(p, want));
        chdir("/tmp/hleov/game");
        ok("overlay: a name relative to the game's folder", hle_host_path("rules.ini", p, sizeof p) && strcasestr(p, "/mod/RULES.INI"));
        hle_set_overlay(NULL, NULL);
        ok("overlay off: the game's file again", hle_host_path("C:\\rules.ini", p, sizeof p) && strstr(p, "/game/rules.ini"));
    }

    /* The guest's printf: arguments read from guest memory, and a spec of 19
     * flags, a 10-digit * width and ll stays inside its buffer (under ASan
     * this overflowed it). */
    {
        char out[64];
        uint32_t a = hle_va(hle_alloc(16));
        MEM32(a) = 42, MEM32(a + 4) = hle_guest_strdup("ok");
        hle_guest_format(out, sizeof out, "%04d %s", a);
        ok("guest format: %04d %s", !strcmp(out, "0042 ok"));
        MEM32(a) = (uint32_t)-100000000, MEM32(a + 4) = 7, MEM32(a + 8) = 0;
        hle_guest_format(out, sizeof out, "%-------------------*lld", a);
        ok("guest format: a long spec stays in its buffer", out[0] == '7');
    }

    if (fails == 0) printf("kernel32_ext_selftest: all checks passed\n");
    return fails != 0;
}
