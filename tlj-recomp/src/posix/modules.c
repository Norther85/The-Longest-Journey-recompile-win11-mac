/*
 * modules.c: the six lifted images, joined to each other and to the shims.
 *
 * On Windows its loader maps the modules (native32/modules32.c). Here each
 * rebased image is copied into guest memory at the address it was lifted at,
 * and its import table is filled in from, in this order:
 *
 *   1. the exports of the other five images (MFC42 is one of them),
 *   2. variables a library exports, which need real guest memory,
 *   3. the shims, ours before the toolkit's,
 *   4. a stub that stops the run and names the import when it is called.
 *
 * All six are mapped before anything else takes guest memory: MFC42 lies in
 * the middle of what the toolkit hands out.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "pe_loader.h"
#include "posix.h"

typedef struct {
    const char *file;                                /* in the rebased folder, and its guest name */
    uint32_t    base;                                /* where run_lift.py lifted it */
    pe_image    img;
    uint32_t    exports;                             /* its export directory, or 0 */
    int         attached;
} module;

static module g_mod[MOD_COUNT] = {
    [MOD_GAME] = { "game.exe",      0x00400000u },
    [MOD_DX]   = { "DX_Module.dll", 0x10000000u },
    [MOD_W]    = { "w_module.dll",  0x10400000u },
    [MOD_S]    = { "s_module.dll",  0x10500000u },
    [MOD_L]    = { "l_module.dll",  0x10600000u },
    [MOD_MFC]  = { "mfc42.dll",     0x6C230000u },
};

uint32_t mod_base(int i)  { return g_mod[i].base; }
uint32_t mod_entry(int i) { return g_mod[i].img.entry; }

static module *mod_of(uint32_t va) {
    for (int i = 0; i < MOD_COUNT; i++)
        if (g_mod[i].img.base && va >= g_mod[i].base && va - g_mod[i].base < g_mod[i].img.span) return &g_mod[i];
    return NULL;
}
int mod_readable(uint32_t va, uint32_t n) {
    module *m = mod_of(va);
    return m && va - m->base + n <= m->img.span;
}
const char *mod_name_at(uint32_t va) {
    module *m = mod_of(va);
    return m ? m->file : hle_name(va) ? hle_name(va) : "no module";
}

int mod_map_all(const char *dir, const char *guest_dir) {
    for (int i = 0; i < MOD_COUNT; i++) {
        module *m = &g_mod[i];
        char path[1024], guest[512];
        snprintf(path, sizeof path, "%s/%s", dir, m->file);
        if (recomp_pe_map(path, &m->img)) return 1;
        if (m->img.base != m->base) {
            fprintf(stderr, "[modules] %s is based at 0x%08X, but its code was lifted at 0x%08X\n", path, m->img.base, m->base);
            return 1;
        }
        uint32_t nt = m->base + MEM32(m->base + 0x3C), rva = MEM32(nt + 24 + 96);
        m->exports = rva ? m->base + rva : 0;
        snprintf(guest, sizeof guest, "%s\\%s", guest_dir, m->file);
        hle_module_add(guest, m->base, m->img.resource_rva, m->img.resource_size, i == MOD_GAME);
    }
    return 0;
}

/* ---- exports: {.., base(16), functions(20), names(24), rvas(28), name rvas(32), ordinals(36)} ---- */

static uint32_t export_at(const module *m, uint32_t index) {
    if (!m->exports || index >= MEM32(m->exports + 20)) return 0;
    uint32_t rva = MEM32(m->base + MEM32(m->exports + 28) + 4 * index);
    return rva ? m->base + rva : 0;
}
static uint32_t export_named(const module *m, const char *name) {
    if (!m->exports) return 0;
    uint32_t names = m->base + MEM32(m->exports + 32), ords = m->base + MEM32(m->exports + 36);
    for (uint32_t lo = 0, hi = MEM32(m->exports + 24); lo < hi; ) {      /* sorted by name */
        uint32_t mid = (lo + hi) / 2;
        int c = strcmp(name, (const char *)hle_ptr(m->base + MEM32(names + 4 * mid)));
        if (!c) return export_at(m, MEM16(ords + 2 * mid));
        if (c < 0) hi = mid; else lo = mid + 1;
    }
    return 0;
}
static uint32_t export_ordinal(const module *m, uint32_t n) { return m->exports ? export_at(m, n - MEM32(m->exports + 16)) : 0; }
uint32_t mod_export(int i, const char *name) { return export_named(&g_mod[i], name); }

static module *mod_named(const char *dll) {
    for (int i = 0; i < MOD_COUNT; i++) if (!strcasecmp(g_mod[i].file, dll)) return &g_mod[i];
    return NULL;
}

/* ---- binding ---- */

/* fn(dll, name or NULL, ordinal, slot) for every import of m. */
static void each_import(const module *m, void (*fn)(const module *, const char *, const char *, uint32_t, uint32_t)) {
    if (!m->img.import_rva) return;
    for (uint32_t d = m->base + m->img.import_rva; MEM32(d + 12); d += 20) {
        const char *dll = (const char *)hle_ptr(m->base + MEM32(d + 12));
        uint32_t look = m->base + (MEM32(d) ? MEM32(d) : MEM32(d + 16)), slot = m->base + MEM32(d + 16);
        for (; MEM32(look); look += 4, slot += 4) {
            uint32_t v = MEM32(look);
            if (v & 0x80000000u) fn(m, dll, NULL, v & 0xFFFFu, slot);
            else fn(m, dll, (const char *)hle_ptr(m->base + v + 2), 0, slot);
        }
    }
}
static int g_missing, g_verbose;
static void bind_one(const module *m, const char *dll, const char *name, uint32_t ordinal, uint32_t slot) {
    module *from = mod_named(dll);
    char by_ordinal[96];
    uint32_t va = 0;
    if (!name) {
        snprintf(by_ordinal, sizeof by_ordinal, "%s#%u", dll, ordinal);
        for (char *p = by_ordinal; *p; p++) if (*p >= 'A' && *p <= 'Z') *p += 32;
    }
    if (from) va = name ? export_named(from, name) : export_ordinal(from, ordinal);
    else {
        if (name) va = crt_data(name);
        if (name && !va) va = cxxrt_data(name);
        if (!va) va = hle_resolve(name ? name : by_ordinal);
    }
    if (!va) {
        g_missing++;
        if (g_verbose) fprintf(stderr, "[modules] %s needs %s %s: nothing answers it\n", m->file, dll, name ? name : by_ordinal);
        va = hle_resolve_or_stub(name ? name : strdup(by_ordinal));
    }
    MEM32(slot) = va;
}
int mod_bind_all(int verbose) {
    g_missing = 0, g_verbose = verbose;
    for (int i = 0; i < MOD_COUNT; i++) each_import(&g_mod[i], bind_one);
    return g_missing;
}

/* ---- DllMain ---- */

static void attach(module *m);
static void attach_import(const module *m, const char *dll, const char *name, uint32_t ordinal, uint32_t slot) {
    (void)m, (void)name, (void)ordinal, (void)slot;
    module *from = mod_named(dll);
    if (from && !from->attached) attach(from);
}
static void attach(module *m) {
    m->attached = 1;                                 /* first, so that a cycle ends */
    each_import(m, attach_import);
    if (m == &g_mod[MOD_GAME]) return;
    uint32_t args[3] = { m->base, 1, 1 };            /* DLL_PROCESS_ATTACH, loaded with the program */
    if (!hle_call_guest(m->img.entry, 3, args)) hle_fatal("%s: DllMain failed", m->file);
    fprintf(stderr, "[modules] %s attached\n", m->file);
}
/* There is no detach at exit, as in the Windows host: the game's threads are
 * still running then, and tearing the engine down under them can hang. */
void mod_attach_all(void) { attach(&g_mod[MOD_GAME]); }

/* ---- what the guest asks about modules ---- */

recomp_func_t toolkit_shim(const win32hle_shim *table, const char *name) {
    for (; table->name; table++) if (!strcmp(table->name, name)) return table->fn;
    hle_fatal("the toolkit has no %s", name);
    return NULL;
}
/* The toolkit answers GetProcAddress for system DLLs only. */
static void m_GetProcAddress(void) {
    module *m = A32(0) ? mod_of(A32(0)) : NULL;
    if (!m || m->base != A32(0)) { toolkit_shim(win32hle_module, "GetProcAddress")(); return; }
    uint32_t va = A32(1) < 0x10000u ? export_ordinal(m, A32(1)) : export_named(m, ASTR(1));
    if (!va) hle_set_last_error(127);                /* ERROR_PROC_NOT_FOUND */
    RET(va, 2);
}

const win32hle_shim mod_shims[] = {
    { "GetProcAddress", m_GetProcAddress },
    { 0, 0 }
};
