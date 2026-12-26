/*
 * cxxrt.c: the C++ runtime classes the lifted modules import.
 *
 *   MSVCRT.DLL    exception, type_info's destructor, dynamic_cast
 *   MSVCP60.DLL   what the game uses of std::string, runtime_error, _Lockit
 *   MSVCIRT.DLL   cerr and two of ostream's functions
 *
 * The objects live in guest memory and lifted code reads their fields (the
 * headers' inline functions are compiled into the game), so the layouts are
 * Visual C++ 6's. Members are thiscall: `this` in ecx, the callee pops the
 * arguments.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "posix.h"

#define THIS g_ecx

static uint32_t zalloc(uint32_t n) { return hle_va(hle_heap_alloc(n, 1)); }
static uint32_t vtable(const win32hle_shim *methods) {
    uint32_t n = 0;
    while (methods[n].name) n++;
    uint32_t v = zalloc(4 * n);
    win32hle_register(methods);
    for (uint32_t i = 0; i < n; i++) MEM32(v + 4 * i) = hle_resolve(methods[i].name);
    return v;
}

/* ---- class exception { vtable; const char *_m_what; int _m_doFree; } ---- */

static uint32_t v_exception, v_runtime_error, d_npos, d_cerr, d_unknown;

static void exception_from(uint32_t self, uint32_t what) {
    MEM32(self) = v_exception;
    MEM32(self + 4) = what ? hle_guest_strdup((const char *)hle_ptr(what)) : 0;
    MEM32(self + 8) = what != 0;
}
static void exception_dtor(uint32_t self) {
    MEM32(self) = v_exception;
    if (MEM32(self + 8)) hle_heap_free(hle_ptr(MEM32(self + 4)));
    MEM32(self + 4) = 0, MEM32(self + 8) = 0;
}
static void x_exception_str(void)  { uint32_t t = THIS; exception_from(t, MEM32(A32(0))); RET(t, 1); }   /* (const char *const &) */
static void x_exception_copy(void) {
    uint32_t t = THIS, o = A32(0);
    if (MEM32(o + 8)) exception_from(t, MEM32(o + 4));
    else MEM32(t) = v_exception, MEM32(t + 4) = MEM32(o + 4), MEM32(t + 8) = 0;
    RET(t, 1);
}
static void x_exception_dtor(void) { exception_dtor(THIS); RETV(0); }
static void x_exception_delete(void) {               /* the vtable's: destroy, and free if asked */
    uint32_t t = THIS;
    exception_dtor(t);
    if (A32(0) & 1) hle_heap_free(hle_ptr(t));
    RET(t, 1);
}
static void x_exception_what(void) { uint32_t w = MEM32(THIS + 4); RET(w ? w : d_unknown, 0); }
static void x_doraise(void)        { hle_fatal("exception::_Doraise"); }

/* A module's type_info objects are constants in its image. */
static void x_type_info_dtor(void) { RETV(0); }

/* ---- std::basic_string<char> { allocator; _Ptr; _Len; _Res; } ----
 * _Ptr[-1] counts the other strings that share the text; 0xFF: never share. */

#define S_PTR(s) MEM32((s) + 4)
#define S_LEN(s) MEM32((s) + 8)
#define S_RES(s) MEM32((s) + 12)
#define REFS(p)  MEM8((p) - 1)
#define FROZEN   0xFFu
#define NPOS     0xFFFFFFFFu
#define MAX_LEN  0xFFFFFFFDu

static void str_tidy(uint32_t s, int built) {
    uint32_t p = S_PTR(s);
    if (built && p) {
        if (REFS(p) == 0 || REFS(p) == FROZEN) hle_heap_free(hle_ptr(p - 1));
        else REFS(p)--;
    }
    S_PTR(s) = 0, S_LEN(s) = 0, S_RES(s) = 0;
}
static void str_eos(uint32_t s, uint32_t n) { S_LEN(s) = n; MEM8(S_PTR(s) + n) = 0; }
static void str_copy(uint32_t s, uint32_t n) {       /* its own block of at least n */
    uint32_t cap = n | 31, old = S_LEN(s);
    if (cap > MAX_LEN) cap = n;
    uint32_t b = crt_malloc(cap + 2);
    if (!b) hle_fatal("no memory for a string of %u", n);
    if (old > cap) old = cap;
    if (old) memcpy(hle_ptr(b + 1), hle_ptr(S_PTR(s)), old);
    str_tidy(s, 1);
    S_PTR(s) = b + 1;
    REFS(b + 1) = 0;
    S_RES(s) = cap;
    str_eos(s, old);
}
/* Room for n characters in a block of its own; false for an empty string. */
static int str_grow(uint32_t s, uint32_t n, int trim) {
    if (n > MAX_LEN) hle_fatal("string too long");
    uint32_t p = S_PTR(s);
    if (p && REFS(p) != 0 && REFS(p) != FROZEN) {
        if (!n) { REFS(p)--; str_tidy(s, 0); return 0; }
        str_copy(s, n);
        return 1;
    }
    if (!n) {
        if (trim) str_tidy(s, 1);
        else if (p) str_eos(s, 0);
        return 0;
    }
    if (trim && (S_RES(s) > 31 || S_RES(s) < n)) { str_tidy(s, 1); str_copy(s, n); }
    else if (!trim && S_RES(s) < n) str_copy(s, n);
    return 1;
}
static void str_assign(uint32_t s, uint32_t from, uint32_t n) {
    if (str_grow(s, n, 1)) { memmove(hle_ptr(S_PTR(s)), hle_ptr(from), n); str_eos(s, n); }
}
static void str_assign_part(uint32_t s, uint32_t o, uint32_t at, uint32_t n) {
    if (at > S_LEN(o)) hle_fatal("string: position %u past the end", at);
    if (n > S_LEN(o) - at) n = S_LEN(o) - at;
    if (s == o) {                                    /* keep only [at, at+n) of itself */
        if (!S_PTR(s)) return;
        if (REFS(S_PTR(s)) != 0 && REFS(S_PTR(s)) != FROZEN) str_copy(s, S_LEN(s));
        memmove(hle_ptr(S_PTR(s)), hle_ptr(S_PTR(s) + at), n);
        str_eos(s, n);
    } else if (n && n == S_LEN(o) && REFS(S_PTR(o)) < FROZEN - 1) {
        str_tidy(s, 1);
        S_PTR(s) = S_PTR(o), S_LEN(s) = S_LEN(o), S_RES(s) = S_RES(o);
        REFS(S_PTR(s))++;
    } else str_assign(s, S_PTR(o) + at, n);
}
static void x_str_dtor(void)   { str_tidy(THIS, 1); RETV(0); }
static void x_str_tidy(void)   { str_tidy(THIS, (A32(0) & 0xFF) != 0); RETV(1); }
static void x_str_eos(void)    { str_eos(THIS, A32(0)); RETV(1); }
static void x_str_copy(void)   { str_copy(THIS, A32(0)); RETV(1); }
static void x_str_grow(void)   { uint32_t t = THIS; RET(str_grow(t, A32(0), (A32(1) & 0xFF) != 0), 2); }
static void x_str_assign_sub(void) { uint32_t t = THIS; str_assign_part(t, A32(0), A32(1), A32(2)); RET(t, 3); }
static void x_str_assign_n(void)   { uint32_t t = THIS; str_assign(t, A32(0), A32(1)); RET(t, 2); }
static void x_xlen(void)       { hle_fatal("std::_Xlen: string too long"); }

/* ---- class runtime_error : exception { string _Str; } ---- */

static void runtime_error_dtor(uint32_t t) { str_tidy(t + 12, 1); exception_dtor(t); }
static void x_rte_copy(void) {
    uint32_t t = THIS, o = A32(0);
    MEM32(t + 4) = 0, MEM32(t + 8) = 0;
    if (MEM32(o + 8)) exception_from(t, MEM32(o + 4)); else MEM32(t + 4) = MEM32(o + 4);
    memset(hle_ptr(t + 12), 0, 16);
    MEM8(t + 12) = MEM8(o + 12);
    str_assign_part(t + 12, o + 12, 0, NPOS);
    MEM32(t) = v_runtime_error;
    RET(t, 1);
}
static void x_rte_dtor(void) { runtime_error_dtor(THIS); RETV(0); }
static void x_rte_delete(void) {
    uint32_t t = THIS;
    runtime_error_dtor(t);
    if (A32(0) & 1) hle_heap_free(hle_ptr(t));
    RET(t, 1);
}
static void x_rte_what(void) { uint32_t p = S_PTR(THIS + 12); RET(p ? p : d_npos + 4, 0); }   /* "" when empty */

/* The library's global lock. One thread at a time runs lifted code, and
 * nothing it guards here waits, so there is nothing to lock. */
static void x_lockit(void)      { RET(THIS, 0); }
static void x_lockit_dtor(void) { RETV(0); }

/* ---- cerr ---- */

static void x_ostream_str(void)   { uint32_t t = THIS; fputs(ASTR(0) ? ASTR(0) : "", stderr); RET(t, 1); }
static void x_ostream_write(void) { uint32_t t = THIS; fwrite(APTR(0), 1, A32(1), stderr); RET(t, 2); }

/* ---- dynamic_cast ----
 * vtable[-1] is the complete object locator {signature, offset, cdOffset,
 * type, hierarchy}; the hierarchy {signature, attributes, count, array} lists
 * every base, itself first: {type, contained bases, mdisp, pdisp, vdisp,
 * attributes}. Types are compared by name: each module has its own. */

static int same_type(uint32_t a, uint32_t b) {
    return a == b || !strcmp((const char *)hle_ptr(a + 8), (const char *)hle_ptr(b + 8));
}
static uint32_t base_at(uint32_t object, uint32_t bcd) {
    int32_t mdisp = (int32_t)MEM32(bcd + 8), pdisp = (int32_t)MEM32(bcd + 12), vdisp = (int32_t)MEM32(bcd + 16);
    uint32_t p = object;
    if (pdisp >= 0) p += (uint32_t)pdisp, p += MEM32(MEM32(p) + (uint32_t)vdisp);
    return p + (uint32_t)mdisp;
}
static void x_dynamic_cast(void) {                   /* (object, vfptr offset, source type, target type, reference) */
    uint32_t in = A32(0), target = A32(3), found = 0;
    if (!in) RET(0, 0);
    uint32_t vf = in + A32(1), col = MEM32(MEM32(vf) - 4);
    uint32_t whole = vf - MEM32(col + 4);
    if (MEM32(col + 8)) whole -= MEM32(vf - MEM32(col + 8));      /* under construction: a vtordisp */
    uint32_t chd = MEM32(col + 16), n = MEM32(chd + 8), array = MEM32(chd + 12);
    for (uint32_t i = 0; i < n && !found; i++) {
        uint32_t bcd = MEM32(array + 4 * i);
        if (same_type(MEM32(bcd), target) && !(MEM32(bcd + 20) & 1)) found = base_at(whole, bcd);   /* 1: not visible */
    }
    if (!found && A32(4)) hle_fatal("bad_cast from guest 0x%08X", g_cur_func);
    RET(found, 0);
}

static const win32hle_shim exception_methods[] = {
    { "exception::`scalar deleting destructor'", x_exception_delete },
    { "exception::what", x_exception_what },
    { "exception::_Doraise", x_doraise },
    { 0, 0 }
};
static const win32hle_shim runtime_error_methods[] = {
    { "std::runtime_error::`scalar deleting destructor'", x_rte_delete },
    { "std::runtime_error::what", x_rte_what },
    { "std::runtime_error::_Doraise", x_doraise },
    { 0, 0 }
};

void cxxrt_init(void) {
    v_exception = vtable(exception_methods);
    v_runtime_error = vtable(runtime_error_methods);
    d_npos = zalloc(8);                              /* and an empty string after it */
    MEM32(d_npos) = NPOS;
    d_cerr = zalloc(128);
    d_unknown = hle_guest_strdup("Unknown exception");
}
uint32_t cxxrt_data(const char *name) {
    if (!strcmp(name, "??_7runtime_error@std@@6B@")) return v_runtime_error;
    if (!strcmp(name, "?npos@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@2IB")) return d_npos;
    if (!strcmp(name, "?cerr@@3Vostream_withassign@@A")) return d_cerr;
    return 0;
}

#define STR(member) "?" member "@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@"
const win32hle_shim cxxrt_shims[] = {
    { "??0exception@@QAE@ABQBD@Z", x_exception_str },
    { "??0exception@@QAE@ABV0@@Z", x_exception_copy },
    { "??1exception@@UAE@XZ", x_exception_dtor },
    { "??1type_info@@UAE@XZ", x_type_info_dtor },
    { "__RTDynamicCast", x_dynamic_cast },
    { "??1?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAE@XZ", x_str_dtor },
    { STR("_Tidy") "AAEX_N@Z", x_str_tidy },
    { STR("_Eos") "AAEXI@Z", x_str_eos },
    { STR("_Copy") "AAEXI@Z", x_str_copy },
    { STR("_Grow") "AAE_NI_N@Z", x_str_grow },
    { STR("assign") "QAEAAV12@ABV12@II@Z", x_str_assign_sub },
    { STR("assign") "QAEAAV12@PBDI@Z", x_str_assign_n },
    { "?_Xlen@std@@YAXXZ", x_xlen },
    { "??0runtime_error@std@@QAE@ABV01@@Z", x_rte_copy },
    { "??1runtime_error@std@@UAE@XZ", x_rte_dtor },
    { "??0_Lockit@std@@QAE@XZ", x_lockit },
    { "??1_Lockit@std@@QAE@XZ", x_lockit_dtor },
    { "??6ostream@@QAEAAV0@PBD@Z", x_ostream_str },
    { "?write@ostream@@QAEAAV1@PBDH@Z", x_ostream_write },
    { 0, 0 }
};
