/*
 * crt.c: MSVCRT.DLL for the lifted modules.
 *
 * The game and MFC42 link the C runtime dynamically, so its functions are
 * imports. On Windows the real msvcrt.dll answers them; here they are written
 * from the documented behaviour, on the host's C library. Three things differ
 * from just calling the host:
 *
 *   - Whatever the guest sees the address of is in guest memory: blocks from
 *     malloc, FILE objects, struct tm, errno, the exported variables.
 *   - A FILE is the guest's own 32-byte struct (_ptr, _cnt, _base, _flag,
 *     _file, ...). feof and ferror are macros that read _flag, so it is kept
 *     up to date. _file indexes the table of open files below.
 *   - Text mode is Windows' own: CR LF reads as LF, LF writes as CR LF, and
 *     Ctrl+Z ends a file.
 *
 * Every function is cdecl: RET(value, 0) pops only the return address.
 */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "posix.h"

/* ------------------------------------------------------- exported variables */

static uint32_t d_acmdln, d_adjust_fdiv, d_iob, d_mbctype, d_fmode, d_commode, d_argc, d_argv, d_envp;

#define FILE_SIZE   32u
#define F_FLAG(f)   MEM32((f) + 12)
#define F_FILE(f)   MEM32((f) + 16)
#define IOREAD 0x01u
#define IOWRT  0x02u
#define IOEOF  0x10u
#define IOERR  0x20u
#define IORW   0x80u

/* Blocks come back zeroed, new ones and used ones. The real malloc promises
 * nothing, and one game object depends on what it gets: the sound mixer reads
 * [mixer+0x24] before anything has written it, and unless it is 0 the sound
 * is noise (docs/plan.md; the Windows host clears that one field). */
uint32_t crt_malloc(uint32_t n) { return hle_va(hle_heap_alloc(n, 1)); }
static uint32_t zalloc(uint32_t n) { return hle_va(hle_heap_alloc(n, 1)); }

/* argv from a command line, by the C runtime's rules: blanks separate, quotes
 * group, 2n backslashes before a quote are n backslashes and the quote. */
static void split_args(const char *s) {
    uint32_t argv = zalloc(4 * 64), argc = 0;
    char *buf = (char *)malloc(strlen(s) + 1);
    while (argc < 63) {
        while (*s == ' ' || *s == '\t') s++;
        if (!*s) break;
        size_t n = 0;
        for (int quoted = 0; *s && (quoted || (*s != ' ' && *s != '\t')); ) {
            int bs = 0;
            while (*s == '\\') bs++, s++;
            if (*s == '"') {
                for (int k = 0; k < bs / 2; k++) buf[n++] = '\\';
                if (bs & 1) buf[n++] = '"'; else quoted = !quoted;
                s++;
            } else {
                while (bs--) buf[n++] = '\\';
                if (*s && (quoted || (*s != ' ' && *s != '\t'))) buf[n++] = *s++;
            }
        }
        buf[n] = 0;
        MEM32(argv + 4 * argc++) = hle_guest_strdup(buf);
    }
    free(buf);
    MEM32(d_argc) = argc;
    MEM32(d_argv) = argv;
}

static void files_init(void);

void crt_init(const char *command_line) {
    d_acmdln = zalloc(4), d_adjust_fdiv = zalloc(4);
    d_iob = zalloc(20 * FILE_SIZE);
    d_mbctype = zalloc(260);                 /* a single-byte code page: no lead bytes */
    d_fmode = zalloc(4), d_commode = zalloc(4), d_argc = zalloc(4), d_argv = zalloc(4);
    d_envp = zalloc(4);
    MEM32(d_acmdln) = hle_guest_strdup(command_line);
    split_args(command_line);
    files_init();
}

uint32_t crt_data(const char *name) {
    if (!strcmp(name, "_acmdln")) return d_acmdln;
    if (!strcmp(name, "_adjust_fdiv")) return d_adjust_fdiv;
    if (!strcmp(name, "_iob")) return d_iob;
    if (!strcmp(name, "_mbctype")) return d_mbctype;
    return 0;
}

/* errno and _doserrno, one of each per thread. The numbers a program tests
 * (ENOENT, EACCES, EEXIST, ERANGE, ...) are the same here as on Windows. */
static __thread uint32_t t_errno;
static uint32_t errno_va(void) { if (!t_errno) t_errno = zalloc(8); return t_errno; }
static void set_errno(int e) { MEM32(errno_va()) = (uint32_t)e; }
static void c_errno(void)     { RET(errno_va(), 0); }
static void c_doserrno(void)  { RET(errno_va() + 4, 0); }

/* ------------------------------------------------------------------ memory */

static void c_malloc(void)  { RET(crt_malloc(A32(0)), 0); }
static void c_calloc(void)  { RET(zalloc(A32(0) * A32(1)), 0); }
static void c_free(void)    { hle_heap_free(APTR(0)); RETV(0); }
static void c_realloc(void) {
    uint32_t n = A32(1);
    if (A32(0) && !n) { hle_heap_free(APTR(0)); RET(0, 0); }
    RETP(hle_heap_realloc(APTR(0), n, 0), 0);
}
static void c_msize(void)   { RET(hle_heap_size(APTR(0)), 0); }
static void c_expand(void) {                         /* in place or not at all */
    void *p = APTR(0);
    if (!hle_heap_ok(p) || A32(1) > hle_heap_size(p)) RET(0, 0);
    hle_heap_resize(p, A32(1));
    RETP(p, 0);
}
static void c_memcpy(void)  { memmove(APTR(0), APTR(1), A32(2)); RET(A32(0), 0); }
static void c_memset(void)  { memset(APTR(0), (int)A32(1), A32(2)); RET(A32(0), 0); }
static int sign(int r) { return (r > 0) - (r < 0); }
static void c_memcmp(void)  { RET(sign(memcmp(APTR(0), APTR(1), A32(2))), 0); }

/* ----------------------------------------------------------------- strings
 * The _mbs functions are here too: the game runs in a single-byte code page,
 * where each of them is its str counterpart. Case is ASCII's, as in the "C"
 * locale nothing here ever leaves. */

static int low(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int icmp(const char *a, const char *b, uint32_t n) {
    for (; n; n--, a++, b++) {
        int x = low((uint8_t)*a), y = low((uint8_t)*b);
        if (x != y) return x < y ? -1 : 1;
        if (!x) break;
    }
    return 0;
}
static void c_strlen(void)   { RET(strlen(ASTR(0)), 0); }
static void c_strchr(void)   { RETP(strchr(ASTR(0), (int)(A32(1) & 0xFF)), 0); }
static void c_strrchr(void)  { RETP(strrchr(ASTR(0), (int)(A32(1) & 0xFF)), 0); }
static void c_strstr(void)   { RETP(strstr(ASTR(0), ASTR(1)), 0); }
static void c_strcmp(void)   { RET(sign(strcmp(ASTR(0), ASTR(1))), 0); }
static void c_strncmp(void)  { RET(sign(strncmp(ASTR(0), ASTR(1), A32(2))), 0); }
static void c_stricmp(void)  { RET(icmp(ASTR(0), ASTR(1), 0xFFFFFFFFu), 0); }
static void c_strnicmp(void) { RET(icmp(ASTR(0), ASTR(1), A32(2)), 0); }
static void c_strncpy(void)  { strncpy(ASTR(0), ASTR(1), A32(2)); RET(A32(0), 0); }
static void c_strdup(void)   { RET(A32(0) ? hle_guest_strdup(ASTR(0)) : 0, 0); }
static void c_strcspn(void)  { RET(strcspn(ASTR(0), ASTR(1)), 0); }
static void c_strspn(void)   { RET(strspn(ASTR(0), ASTR(1)), 0); }
static void c_strpbrk(void)  { RETP(strpbrk(ASTR(0), ASTR(1)), 0); }
static void c_strlwr(void)   { for (char *s = ASTR(0); *s; s++) *s = (char)low((uint8_t)*s); RET(A32(0), 0); }
static void c_strupr(void)   { for (char *s = ASTR(0); *s; s++) if (*s >= 'a' && *s <= 'z') *s -= 32; RET(A32(0), 0); }
static void c_strrev(void) {
    char *s = ASTR(0);
    for (size_t i = 0, j = strlen(s); j-- > i; i++) { char t = s[i]; s[i] = s[j], s[j] = t; }
    RET(A32(0), 0);
}
static void c_strtok(void) {
    static __thread uint32_t t_next;
    uint32_t s = A32(0) ? A32(0) : t_next;
    const char *sep = ASTR(1);
    if (!s) RET(0, 0);
    while (MEM8(s) && strchr(sep, MEM8(s))) s++;
    if (!MEM8(s)) { t_next = 0; RET(0, 0); }
    uint32_t e = s;
    while (MEM8(e) && !strchr(sep, MEM8(e))) e++;
    if (MEM8(e)) { MEM8(e) = 0; t_next = e + 1; } else t_next = 0;
    RET(s, 0);
}
static void c_mbsinc(void)    { RET(A32(0) + 1, 0); }
static void c_mbsdec(void)    { RET(A32(1) > A32(0) ? A32(1) - 1 : 0, 0); }
static void c_mbclen(void)    { RET(1, 0); }
static void c_ismbcdigit(void) { RET(A32(0) >= '0' && A32(0) <= '9', 0); }
static void c_ismbcspace(void) { RET(A32(0) == ' ' || (A32(0) >= 9 && A32(0) <= 13), 0); }
static void c_setmbcp(void)   { RET(0, 0); }

static uint32_t wlen(uint32_t s) { uint32_t n = 0; while (MEM16(s + 2 * n)) n++; return n; }
static void c_wcslen(void)  { RET(wlen(A32(0)), 0); }
static void c_wcscpy(void)  { memmove(APTR(0), APTR(1), 2 * wlen(A32(1)) + 2); RET(A32(0), 0); }
static void c_wcsncpy(void) {
    uint32_t d = A32(0), s = A32(1), n = A32(2), i = 0;
    for (; i < n && MEM16(s + 2 * i); i++) MEM16(d + 2 * i) = MEM16(s + 2 * i);
    for (; i < n; i++) MEM16(d + 2 * i) = 0;
    RET(d, 0);
}

/* ----------------------------------------------------------------- numbers */

/* strtol's family, 32 bits wide as on Windows; `uns` for strtoul. */
static uint32_t to_long(const char *s, const char **end, int base, int uns) {
    const char *p = s;
    while (isspace((uint8_t)*p)) p++;
    int neg = *p == '-';
    if (*p == '-' || *p == '+') p++;
    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] | 32) == 'x') p += 2, base = 16;
    else if (base == 0) base = *p == '0' ? 8 : 10;
    uint64_t v = 0;
    int any = 0, over = 0;
    for (;; p++, any = 1) {
        int c = (uint8_t)*p, d = isdigit(c) ? c - '0' : isalpha(c) ? low(c) - 'a' + 10 : 99;
        if (d >= base) break;
        v = v * (uint64_t)base + (uint64_t)d;
        if (v > 0xFFFFFFFFull) over = 1, v = 0xFFFFFFFFull;
    }
    if (end) *end = any ? p : s;
    if (uns) { if (over) { set_errno(ERANGE); return 0xFFFFFFFFu; } return neg ? 0u - (uint32_t)v : (uint32_t)v; }
    if (over || v > (neg ? 0x80000000ull : 0x7FFFFFFFull)) { set_errno(ERANGE); return neg ? 0x80000000u : 0x7FFFFFFFu; }
    return neg ? 0u - (uint32_t)v : (uint32_t)v;
}
static void c_strtol(void) {
    const char *e;
    uint32_t v = to_long(ASTR(0), &e, (int)A32(2), 0);
    if (A32(1)) MEM32(A32(1)) = hle_va(e);
    RET(v, 0);
}
static void c_strtoul(void) {
    const char *e;
    uint32_t v = to_long(ASTR(0), &e, (int)A32(2), 1);
    if (A32(1)) MEM32(A32(1)) = hle_va(e);
    RET(v, 0);
}
static void c_atoi(void) {                           /* no range check: digits wrap */
    const char *p = ASTR(0);
    while (isspace((uint8_t)*p)) p++;
    int neg = *p == '-';
    if (*p == '-' || *p == '+') p++;
    uint32_t v = 0;
    while (isdigit((uint8_t)*p)) v = v * 10 + (uint32_t)(*p++ - '0');
    RET(neg ? 0u - v : v, 0);
}
/* A decimal number only: the host's strtod would also take "inf", "nan" and
 * hexadecimal, which this runtime did not. */
static double to_double(const char *s, const char **end) {
    const char *p = s;
    char buf[400];
    size_t n = 0;
    int digits = 0;
    while (isspace((uint8_t)*p)) p++;
    if (*p == '-' || *p == '+') buf[n++] = *p++;
    for (; isdigit((uint8_t)*p); p++, digits++) if (n < 350) buf[n++] = *p;
    if (*p == '.') {
        if (n < 350) buf[n++] = '.';
        for (p++; isdigit((uint8_t)*p); p++, digits++) if (n < 350) buf[n++] = *p;
    }
    if (!digits) { if (end) *end = s; return 0.0; }
    if ((*p | 32) == 'e' || (*p | 32) == 'd') {
        const char *q = p + 1;
        if (*q == '-' || *q == '+') q++;
        if (isdigit((uint8_t)*q)) {
            buf[n++] = 'e';
            for (p++; p < q || isdigit((uint8_t)*p); p++) if (n < 390) buf[n++] = *p;
        }
    }
    buf[n] = 0;
    if (end) *end = p;
    return strtod(buf, NULL);
}
static void c_atof(void) { RET_F64(to_double(ASTR(0), NULL)); }
static void c_strtod(void) {
    const char *e;
    double v = to_double(ASTR(0), &e);
    if (A32(1)) MEM32(A32(1)) = hle_va(e);
    RET_F64(v);
}
static void put_radix(uint32_t v, char *out, uint32_t base, int neg) {
    char t[40];
    int n = 0;
    if (neg) *out++ = '-', v = 0u - v;
    do { uint32_t d = v % base; t[n++] = (char)(d < 10 ? '0' + d : 'a' + d - 10); v /= base; } while (v);
    while (n) *out++ = t[--n];
    *out = 0;
}
static void c_itoa(void)  { put_radix(A32(0), ASTR(1), A32(2), A32(2) == 10 && (int32_t)A32(0) < 0); RET(A32(1), 0); }
static void c_ultoa(void) { put_radix(A32(0), ASTR(1), A32(2), 0); RET(A32(1), 0); }
static void c_abs(void)   { RET((int32_t)A32(0) < 0 ? 0u - A32(0) : A32(0), 0); }

/* The generator every program built with Visual C++ knows; one seed a thread. */
static __thread uint32_t t_seed = 1;
static void c_srand(void) { t_seed = A32(0); RETV(0); }
static void c_rand(void)  { t_seed = t_seed * 214013u + 2531011u; RET(t_seed >> 16 & 0x7FFFu, 0); }

/* -------------------------------------------------------- floating point
 * Arguments and results on the lifted x87 stack; see native32/x87crt.c. */

static void c_floor(void) { RET_F64(floor(arg_f64(0))); }
static void c_ceil(void)  { RET_F64(ceil(arg_f64(0))); }
static void c_fabs(void)  { RET_F64(fabs(arg_f64(0))); }
static void c_modf(void) {
    double ip, f = modf(arg_f64(0), &ip);
    MEMD(A32(2)) = ip;
    RET_F64(f);
}
/* _ftol: st(0) truncated to a 64-bit integer in edx:eax. */
static void c_ftol(void) {
    int64_t q = fp_st0_to_i64(g_stp[0], g_sti64p[0], 0x0C7F);
    (void)fp_pop_ring();
    g_edx = (uint32_t)((uint64_t)q >> 32);
    RET((uint32_t)q, 0);
}
static void c_CIacos(void) { double x = fp_pop_ring(); RET_F64(acos(x)); }

/* _controlfp's word is not the FPU's: the same choices under other bits. Only
 * the rounding bits matter to lifted code (g_fpu_cw, read by fist and
 * frndint); the rest is kept so that a program reads back what it set. */
static uint32_t cw_to_abstract(uint16_t cw) {
    uint32_t a = 0;
    if (cw & 0x01) a |= 0x10;                        /* invalid */
    if (cw & 0x02) a |= 0x80000;                     /* denormal */
    if (cw & 0x04) a |= 0x08;                        /* divide by zero */
    if (cw & 0x08) a |= 0x04;                        /* overflow */
    if (cw & 0x10) a |= 0x02;                        /* underflow */
    if (cw & 0x20) a |= 0x01;                        /* inexact */
    a |= (uint32_t)(cw >> 10 & 3) << 8;              /* rounding: the same order */
    a |= (cw >> 8 & 3) == 0 ? 0x20000u : (cw >> 8 & 3) == 2 ? 0x10000u : 0;   /* 24, 53, 64 bits */
    if (cw & 0x1000) a |= 0x40000;
    return a;
}
static uint16_t cw_from_abstract(uint32_t a) {
    uint16_t cw = 0;
    if (a & 0x10) cw |= 0x01;
    if (a & 0x80000) cw |= 0x02;
    if (a & 0x08) cw |= 0x04;
    if (a & 0x04) cw |= 0x08;
    if (a & 0x02) cw |= 0x10;
    if (a & 0x01) cw |= 0x20;
    cw |= (uint16_t)((a >> 8 & 3) << 10);
    cw |= (a & 0x30000) == 0x20000 ? 0x000 : (a & 0x30000) == 0x10000 ? 0x200 : 0x300;
    if (a & 0x40000) cw |= 0x1000;
    return cw;
}
static void c_controlfp(void) {                      /* (new, mask) */
    uint32_t mask = A32(1) & ~0x80000u;              /* _controlfp, unlike _control87, keeps the denormal mask */
    uint32_t a = (cw_to_abstract(g_fpu_cw) & ~mask) | (A32(0) & mask);
    if (mask) g_fpu_cw = cw_from_abstract(a);
    RET(cw_to_abstract(g_fpu_cw), 0);
}
static void c_setusermatherr(void) { RETV(0); }

/* ------------------------------------------------------------------ printf
 * The guest's arguments are read from guest memory one by one; a va_list
 * cannot be made from them. Unlike the toolkit's hle_guest_format (wsprintfA),
 * a string of any length passes, the exponent has three digits, and %s in the
 * wide functions is a wide string. */

typedef struct { char *p; size_t n, cap; } text;
static void put(text *t, const char *s, size_t n) {
    if (t->n + n + 1 > t->cap) {
        t->cap = (t->n + n + 1) * 2 + 64;
        t->p = (char *)realloc(t->p, t->cap);
    }
    memcpy(t->p + t->n, s, n);
    t->n += n;
    t->p[t->n] = 0;
}
static void pad(text *t, char c, int n) { while (n-- > 0) put(t, &c, 1); }

/* e+05 to e+005 */
static void long_exponent(char *s) {
    char *e = strpbrk(s, "eE");
    if (!e || (e[1] != '+' && e[1] != '-')) return;
    size_t d = strlen(e + 2);
    if (d == 2) memmove(e + 3, e + 2, 3), e[2] = '0';
}

static text format(const char *f, uint32_t args, int wide) {
    text t = { 0 };
    put(&t, "", 0);
    while (*f) {
        const char *pc = strchr(f, '%');
        if (!pc) { put(&t, f, strlen(f)); break; }
        put(&t, f, (size_t)(pc - f));
        f = pc + 1;
        int left = 0, zero = 0, alt = 0, width = 0, prec = -1, size = 0;
        char plus = 0;
        for (;; f++) {
            if (*f == '-') left = 1;
            else if (*f == '+') plus = '+';
            else if (*f == ' ') { if (!plus) plus = ' '; }
            else if (*f == '#') alt = 1;
            else if (*f == '0') zero = 1;
            else break;
        }
        if (*f == '*') { width = (int32_t)MEM32(args), args += 4, f++; if (width < 0) left = 1, width = -width; }
        else while (isdigit((uint8_t)*f)) width = width * 10 + (*f++ - '0');
        if (*f == '.') {
            f++, prec = 0;
            if (*f == '*') prec = (int32_t)MEM32(args), args += 4, f++;
            else while (isdigit((uint8_t)*f)) prec = prec * 10 + (*f++ - '0');
        }
        for (;; f++) {
            if (*f == 'h') size = 'h';
            else if (*f == 'l' || *f == 'w') size = 'l';
            else if (*f == 'L') size = 'L';
            else if (!strncmp(f, "I64", 3)) size = 'q', f += 2;
            else if (!strncmp(f, "I32", 3)) f += 2;
            else break;
        }
        char c = *f;
        if (!c) break;
        f++;
        char num[512], spec[24];
        const char *s = num;
        int n = 0;
        switch (c) {
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': case 'p': {
            uint64_t v = MEM32(args);
            args += 4;
            if (size == 'q') v |= (uint64_t)MEM32(args) << 32, args += 4;
            int sgn = c == 'd' || c == 'i';
            if (c == 'p') c = 'X', prec = 8;
            if (size == 'h') v = sgn ? (uint64_t)(int64_t)(int16_t)v : (uint16_t)v;
            else if (size != 'q') v = sgn ? (uint64_t)(int64_t)(int32_t)v : (uint32_t)v;
            int neg = sgn && (int64_t)v < 0;
            if (neg) v = 0 - v;
            snprintf(spec, sizeof spec, "%%ll%c", sgn ? 'u' : c);
            char dig[80];
            int nd = v || prec ? snprintf(dig, sizeof dig, spec, (unsigned long long)v) : 0;
            char pre[4] = { 0 };
            if (neg) pre[0] = '-';
            else if (sgn && plus) pre[0] = plus;
            else if (alt && v && (c == 'x' || c == 'X')) pre[0] = '0', pre[1] = c;
            else if (alt && c == 'o' && prec <= nd) prec = nd + 1;
            int zeros = prec > nd ? prec - nd : 0;
            if (zeros > 400) zeros = 400;
            if (prec < 0 && zero && !left && width > nd + (int)strlen(pre)) zeros = width - nd - (int)strlen(pre);
            if (zeros > 400) zeros = 400;
            n = (int)strlen(pre);
            memcpy(num, pre, (size_t)n);
            memset(num + n, '0', (size_t)zeros);
            memcpy(num + n + zeros, dig, (size_t)nd);
            n += zeros + nd;
            break;
        }
        case 'e': case 'E': case 'f': case 'g': case 'G': {
            uint64_t bits = (uint64_t)MEM32(args) | (uint64_t)MEM32(args + 4) << 32;
            double d;
            memcpy(&d, &bits, 8);
            args += 8;
            if (isnan(d) || isinf(d)) {
                snprintf(num, sizeof num, "%s", isnan(d) ? "-1.#IND00" : d < 0 ? "-1.#INF00" : plus ? "+1.#INF00" : "1.#INF00");
            } else {
                snprintf(spec, sizeof spec, "%%%s%s.*%c", plus == '+' ? "+" : plus ? " " : "", alt ? "#" : "", c);
                snprintf(num, sizeof num - 1, spec, prec < 0 ? 6 : prec > 100 ? 100 : prec, d);
                if (c != 'f') long_exponent(num);
            }
            n = (int)strlen(num);
            if (zero && !left && width > n && width < 400) {
                int sg = num[0] == '-' || num[0] == '+' || num[0] == ' ';
                memmove(num + sg + width - n, num + sg, (size_t)(n - sg + 1));
                memset(num + sg, '0', (size_t)(width - n));
                n = width;
            }
            break;
        }
        case 'c': case 'C':
            num[0] = (char)MEM32(args), args += 4, n = 1;
            break;
        case 's': case 'S': {
            uint32_t v = MEM32(args);
            args += 4;
            int w = size == 'l' || (size != 'h' && (c == 's') == (wide != 0));
            if (!v) { s = "(null)"; n = 6; }
            else if (w) {                            /* UTF-16: the low half of each character */
                uint32_t len = wlen(v);
                if (prec >= 0 && len > (uint32_t)prec) len = (uint32_t)prec;
                char *b = (char *)malloc(len + 1);
                for (uint32_t i = 0; i < len; i++) b[i] = (char)MEM16(v + 2 * i);
                if (!left) pad(&t, zero ? '0' : ' ', width - (int)len);
                put(&t, b, len);
                if (left) pad(&t, ' ', width - (int)len);
                free(b);
                continue;
            } else {
                s = (const char *)hle_ptr(v);
                n = prec >= 0 ? (int)strnlen(s, (size_t)prec) : (int)strlen(s);
            }
            if (prec >= 0 && n > prec) n = prec;
            break;
        }
        case 'n':
            if (size == 'h') MEM16(MEM32(args)) = (uint16_t)t.n; else MEM32(MEM32(args)) = (uint32_t)t.n;
            args += 4;
            continue;
        default:                                     /* %% and anything unknown: the character */
            put(&t, &c, 1);
            continue;
        }
        if (!left) pad(&t, zero && (c == 's' || c == 'c') ? '0' : ' ', width - n);
        put(&t, s, (size_t)n);
        if (left) pad(&t, ' ', width - n);
    }
    return t;
}

static void c_sprintf(void) {
    text t = format(ASTR(1), g_esp + 12, 0);
    memcpy(APTR(0), t.p, t.n + 1);
    free(t.p);
    RET(t.n, 0);
}
static void c_vsprintf(void) {
    text t = format(ASTR(1), A32(2), 0);
    memcpy(APTR(0), t.p, t.n + 1);
    free(t.p);
    RET(t.n, 0);
}
static void c_snprintf(void) {                       /* no end mark when it does not fit */
    text t = format(ASTR(2), g_esp + 16, 0);
    uint32_t cap = A32(1);
    memcpy(APTR(0), t.p, t.n < cap ? t.n + 1 : cap);
    free(t.p);
    RET(t.n > cap ? 0xFFFFFFFFu : (uint32_t)t.n, 0);
}
static void c_swprintf(void) {
    uint32_t d = A32(0), n = wlen(A32(1));
    char *f = (char *)malloc(n + 1);
    for (uint32_t i = 0; i <= n; i++) f[i] = (char)MEM16(A32(1) + 2 * i);
    text t = format(f, g_esp + 12, 1);
    for (size_t i = 0; i <= t.n; i++) MEM16(d + 2 * (uint32_t)i) = (uint8_t)t.p[i];
    free(f), free(t.p);
    RET(t.n, 0);
}

/* ------------------------------------------------------------------- files */

typedef struct {
    int      used;
    FILE    *h;                                      /* the host's stream, if a FILE is open on it */
    uint32_t handle;                                 /* a Win32 handle behind it (_open_osfhandle), or 0 */
    uint32_t file;                                   /* the guest's FILE */
    int      text, wrote;
} openfile;
#define MAX_FD 512
static openfile g_fd[MAX_FD];

static int fd_new(void) {
    for (int i = 3; i < MAX_FD; i++) if (!g_fd[i].used) { memset(&g_fd[i], 0, sizeof g_fd[i]); g_fd[i].used = 1; return i; }
    set_errno(EMFILE);
    return -1;
}
static void file_open(int fd, uint32_t f, FILE *h, int text, uint32_t flag) {
    g_fd[fd].h = h, g_fd[fd].file = f, g_fd[fd].text = text;
    memset(hle_ptr(f), 0, FILE_SIZE);
    F_FLAG(f) = flag, F_FILE(f) = (uint32_t)fd;
}
static void files_init(void) {
    FILE *std[3] = { stdin, stdout, stderr };
    for (int i = 0; i < 3; i++) g_fd[i].used = 1, file_open(i, d_iob + FILE_SIZE * (uint32_t)i, std[i], 0, i ? IOWRT : IOREAD);
}
static openfile *of(uint32_t f) {
    if (f) {
        uint32_t fd = F_FILE(f);
        if (fd < MAX_FD && g_fd[fd].used && g_fd[fd].file == f) return &g_fd[fd];
    }
    set_errno(EBADF);
    return NULL;
}
/* After an operation: what the guest's feof and ferror macros read. */
static void note(openfile *o) {
    if (feof(o->h)) F_FLAG(o->file) |= IOEOF;
    if (ferror(o->h)) F_FLAG(o->file) |= IOERR;
}

/* C requires a seek between reading and writing one stream; a game that
 * forgets gets away with it more often on Windows than here. */
static void turn(openfile *o, int writing) {
    if (o->wrote != writing && (F_FLAG(o->file) & IORW)) fseek(o->h, 0, SEEK_CUR);
    o->wrote = writing;
}

static int get1(openfile *o) {
    int c = getc(o->h);
    if (!o->text) return c;
    if (c == '\r') {
        int d = getc(o->h);
        if (d == '\n') return d;
        if (d != EOF) ungetc(d, o->h);
        return c;
    }
    if (c == 0x1A) { F_FLAG(o->file) |= IOEOF; ungetc(c, o->h); return EOF; }
    return c;
}
static void put1(openfile *o, int c) {
    if (o->text && c == '\n') putc('\r', o->h);
    putc(c, o->h);
}

static uint32_t open_stream(const char *path, const char *mode) {
    char host[1024], m[8];
    int plus = strchr(mode, '+') != NULL, text = strchr(mode, 'b') == NULL, write = mode[0] != 'r' || plus;
    if (write) hle_host_path_for_write(path, host, sizeof host, mode[0] != 'w');
    else hle_host_path(path, host, sizeof host);
    struct stat st;
    if (stat(host, &st) == 0 && S_ISDIR(st.st_mode)) { set_errno(EACCES); return 0; }
    snprintf(m, sizeof m, "%cb%s", mode[0], plus ? "+" : "");
    FILE *h = fopen(host, m);
    if (hle_filetrace()) fprintf(stderr, "[file] fopen \"%s\" %s -> %s %s\n", path, mode, host, h ? "ok" : strerror(errno));
    if (!h) { set_errno(errno); return 0; }
    if (write) hle_path_changed();
    int fd = fd_new();
    if (fd < 0) { fclose(h); return 0; }
    uint32_t f = zalloc(FILE_SIZE);
    file_open(fd, f, h, text, plus ? IORW : write ? IOWRT : IOREAD);
    return f;
}
static void c_fopen(void) { RET(open_stream(ASTR(0), ASTR(1)), 0); }

/* A FILE on an open handle: how MFC's CStdioFile opens one (CreateFileA,
 * _open_osfhandle, _fdopen). fclose closes the handle with it. */
static void c_open_osfhandle(void) {                 /* (handle, flags) */
    int fd = fd_new();
    if (fd < 0) RET(0xFFFFFFFFu, 0);
    g_fd[fd].handle = A32(0);
    g_fd[fd].text = (A32(1) & 0x4000u) != 0;         /* _O_TEXT */
    RET(fd, 0);
}
static void c_get_osfhandle(void) {
    uint32_t fd = A32(0);
    if (fd >= MAX_FD || !g_fd[fd].used || !g_fd[fd].handle) { set_errno(EBADF); RET(0xFFFFFFFFu, 0); }
    RET(g_fd[fd].handle, 0);
}
static void c_fdopen(void) {                         /* (fd, mode) */
    uint32_t fd = A32(0);
    const char *mode = ASTR(1);
    int hfd = fd < MAX_FD && g_fd[fd].used && g_fd[fd].handle ? hle_file_fd(g_fd[fd].handle) : -1;
    if (hfd < 0) { set_errno(EBADF); RET(0, 0); }
    char m[8];
    int plus = strchr(mode, '+') != NULL;
    snprintf(m, sizeof m, "%cb%s", mode[0], plus ? "+" : "");
    int own = dup(hfd);
    FILE *h = own >= 0 ? fdopen(own, m) : NULL;
    if (!h) { set_errno(errno); if (own >= 0) close(own); RET(0, 0); }
    uint32_t f = zalloc(FILE_SIZE);
    int text = strchr(mode, 'b') ? 0 : strchr(mode, 't') ? 1 : g_fd[fd].text;
    file_open((int)fd, f, h, text, plus ? IORW : mode[0] == 'r' ? IOREAD : IOWRT);
    RET(f, 0);
}
static void c_fclose(void) {
    uint32_t f = A32(0);
    openfile *o = of(f);
    if (!o) RET(0xFFFFFFFFu, 0);
    int r = 0;
    if (o - g_fd >= 3) {
        r = fclose(o->h);
        if (o->handle) hle_handle_close(o->handle);
        o->used = 0;
        hle_heap_free(hle_ptr(f));
    }
    RET(r ? 0xFFFFFFFFu : 0, 0);
}
static void c_fflush(void) {
    openfile *o = A32(0) ? of(A32(0)) : NULL;
    if (A32(0) && !o) RET(0xFFFFFFFFu, 0);
    RET(fflush(o ? o->h : NULL) ? 0xFFFFFFFFu : 0, 0);
}
void crt_flush_all(void) { fflush(NULL); }

static void c_fread(void) {                          /* (buf, size, count, f) */
    uint32_t size = A32(1), want = size * A32(2), got = 0;
    openfile *o = of(A32(3));
    if (!o || !want) RET(0, 0);
    uint8_t *b = (uint8_t *)APTR(0);
    turn(o, 0);
    if (!o->text) {
        FILE *h = o->h;
        /* A big read is a wait for the disk: the other threads go on. */
        if (want >= 0x10000u) hle_block_begin();
        got = (uint32_t)fread(b, 1, want, h);
        if (want >= 0x10000u) hle_block_end();
    } else {
        int c;
        while (got < want && (c = get1(o)) != EOF) b[got++] = (uint8_t)c;
    }
    note(o);
    RET(got / size, 0);
}
static void c_fwrite(void) {
    uint32_t size = A32(1), want = size * A32(2);
    openfile *o = of(A32(3));
    if (!o || !want) RET(0, 0);
    const uint8_t *b = (const uint8_t *)APTR(0);
    uint32_t done = want;
    turn(o, 1);
    if (!o->text) done = (uint32_t)fwrite(b, 1, want, o->h);
    else for (uint32_t i = 0; i < want; i++) put1(o, b[i]);
    note(o);
    RET(done / size, 0);
}
static void c_fgetc(void) {
    openfile *o = of(A32(0));
    if (!o) RET(0xFFFFFFFFu, 0);
    turn(o, 0);
    int c = get1(o);
    note(o);
    RET(c, 0);
}
static void c_fputc(void) {
    openfile *o = of(A32(1));
    if (!o) RET(0xFFFFFFFFu, 0);
    turn(o, 1);
    put1(o, (int)(A32(0) & 0xFF));
    note(o);
    RET(A32(0) & 0xFF, 0);
}
static void c_fgets(void) {                          /* (buf, n, f) */
    char *b = ASTR(0);
    int n = (int32_t)A32(1), k = 0, c = 0;
    openfile *o = of(A32(2));
    if (!o || n <= 0) RET(0, 0);
    turn(o, 0);
    while (k + 1 < n && (c = get1(o)) != EOF) {
        b[k++] = (char)c;
        if (c == '\n') break;
    }
    note(o);
    if (!k && c == EOF) RET(0, 0);
    b[k] = 0;
    RET(A32(0), 0);
}
static void puts_to(openfile *o, const char *s, size_t n) {
    turn(o, 1);
    for (size_t i = 0; i < n; i++) put1(o, (uint8_t)s[i]);
    note(o);
}
static void c_fputs(void) {
    openfile *o = of(A32(1));
    if (!o) RET(0xFFFFFFFFu, 0);
    puts_to(o, ASTR(0), strlen(ASTR(0)));
    RET(0, 0);
}
static void c_fprintf(void) {
    openfile *o = of(A32(0));
    text t = format(ASTR(1), g_esp + 12, 0);
    if (o) puts_to(o, t.p, t.n);
    free(t.p);
    RET(o ? (uint32_t)t.n : 0xFFFFFFFFu, 0);
}
static void c_printf(void) {
    text t = format(ASTR(0), g_esp + 8, 0);
    fwrite(t.p, 1, t.n, stdout);
    free(t.p);
    RET(t.n, 0);
}
static void c_fseek(void) {                          /* (f, offset, origin) */
    openfile *o = of(A32(0));
    if (!o || A32(2) > 2) { set_errno(EINVAL); RET(0xFFFFFFFFu, 0); }
    F_FLAG(o->file) &= ~IOEOF;
    o->wrote = 0;
    int r = fseek(o->h, (long)(int32_t)A32(1), A32(2) == 0 ? SEEK_SET : A32(2) == 1 ? SEEK_CUR : SEEK_END);
    if (r) set_errno(errno);
    RET(r ? 0xFFFFFFFFu : 0, 0);
}
static void c_ftell(void) {
    openfile *o = of(A32(0));
    RET(o ? (uint32_t)ftell(o->h) : 0xFFFFFFFFu, 0);
}
static void c_fgetpos(void) {                        /* (f, fpos_t*), 64 bits */
    openfile *o = of(A32(0));
    if (!o) RET(0xFFFFFFFFu, 0);
    MEM64(A32(1)) = (uint64_t)ftell(o->h);
    RET(0, 0);
}
static void c_rewind(void) {
    openfile *o = of(A32(0));
    if (o) rewind(o->h), F_FLAG(o->file) &= ~(IOEOF | IOERR), o->wrote = 0;
    RETV(0);
}
static void c_clearerr(void) {
    openfile *o = of(A32(0));
    if (o) clearerr(o->h), F_FLAG(o->file) &= ~(IOEOF | IOERR);
    RETV(0);
}
static void c_perror(void) {
    fprintf(stderr, "%s: %s\n", ASTR(0) ? ASTR(0) : "", strerror((int)MEM32(errno_va())));
    RETV(0);
}
static void c_remove(void) {
    char host[1024];
    int ok = hle_host_path(ASTR(0), host, sizeof host) && unlink(host) == 0;
    if (!ok) set_errno(errno ? errno : ENOENT); else hle_path_changed();
    RET(ok ? 0 : 0xFFFFFFFFu, 0);
}
/* struct _stat with 32-bit times: dev(4) ino(2) mode(2) nlink(2) uid(2)
 * gid(2) -(2) rdev(4) size(4) atime(4) mtime(4) ctime(4). */
static void c_stat(void) {
    char host[1024];
    struct stat st;
    uint32_t o = A32(1);
    if (!hle_host_path(ASTR(0), host, sizeof host) || stat(host, &st) != 0) { set_errno(ENOENT); RET(0xFFFFFFFFu, 0); }
    memset(hle_ptr(o), 0, 36);
    MEM16(o + 6) = (uint16_t)(S_ISDIR(st.st_mode) ? 0x41FF : 0x8000 | 0x124 | (st.st_mode & S_IWUSR ? 0x92 : 0));
    MEM16(o + 8) = 1;
    MEM32(o + 20) = (uint32_t)st.st_size;
    MEM32(o + 24) = (uint32_t)st.st_atime, MEM32(o + 28) = (uint32_t)st.st_mtime, MEM32(o + 32) = (uint32_t)st.st_mtime;
    RET(0, 0);
}

/* ------------------------------------------------------------------- scanf */

static int peek1(openfile *o) { int c = get1(o); if (c != EOF) ungetc(c, o->h); return c; }

static void c_fscanf(void) {                         /* (f, format, ...) */
    openfile *o = of(A32(0));
    const char *f = ASTR(1);
    uint32_t args = g_esp + 12;
    int count = 0;
    if (!o) RET(0xFFFFFFFFu, 0);
    turn(o, 0);
    for (; *f; f++) {
        if (isspace((uint8_t)*f)) { while (isspace(peek1(o))) get1(o); continue; }
        if (*f != '%') { if (peek1(o) != (uint8_t)*f) break; get1(o); continue; }
        int skip = 0, width = 0, size = 0;
        if (*++f == '*') skip = 1, f++;
        while (isdigit((uint8_t)*f)) width = width * 10 + (*f++ - '0');
        for (; *f == 'h' || *f == 'l' || *f == 'L'; f++) size = *f;
        char c = *f;
        if (c == '%') { if (peek1(o) != '%') break; get1(o); continue; }
        if (c == 'n') { if (!skip) MEM32(MEM32(args)) = (uint32_t)ftell(o->h), args += 4; continue; }
        if (c != 'c' && c != '[') while (isspace(peek1(o))) get1(o);
        if (peek1(o) == EOF) { if (!count) count = -1; break; }
        uint32_t dst = skip ? 0 : MEM32(args);
        if (!skip) args += 4;
        if (c == 'c') {
            int n = width ? width : 1, k = 0, ch;
            for (; k < n && (ch = get1(o)) != EOF; k++) if (dst) MEM8(dst + (uint32_t)k) = (uint8_t)ch;
            if (k < n) break;
        } else if (c == 's' || c == '[') {
            uint8_t set[256] = { 0 };
            int inv = 0, n = 0;
            if (c == '[') {
                if (*++f == '^') inv = 1, f++;
                for (int first = 1; *f && (first || *f != ']'); first = 0, f++) {
                    if (f[1] == '-' && f[2] && f[2] != ']') { for (int x = (uint8_t)*f; x <= (uint8_t)f[2]; x++) set[x] = 1; f += 2; }
                    else set[(uint8_t)*f] = 1;
                }
                if (!*f) break;
            }
            for (int ch; (!width || n < width) && (ch = peek1(o)) != EOF; n++) {
                if (c == 's' ? isspace(ch) : set[ch] == inv) break;
                get1(o);
                if (dst) MEM8(dst + (uint32_t)n) = (uint8_t)ch;
            }
            if (!n) break;
            if (dst) MEM8(dst + (uint32_t)n) = 0;
        } else {                                     /* a number: its characters, then the string functions */
            char b[128];
            int n = 0, max = width && width < 127 ? width : 127;
            int fl = strchr("efgEG", c) != NULL, hex = c == 'x' || c == 'X' || c == 'p' || c == 'i';
            for (int ch, dot = 0, ex = 0; n < max && (ch = peek1(o)) != EOF; ) {
                int prev = n ? b[n - 1] | 32 : 0;
                int ok = isdigit(ch) || ((ch == '-' || ch == '+') && (!n || (fl && prev == 'e')))
                    || (fl && ch == '.' && !dot && !ex) || (fl && (ch | 32) == 'e' && n && !ex)
                    || (hex && (isxdigit(ch) || ((ch | 32) == 'x' && prev == '0')));
                if (!ok) break;
                if (ch == '.') dot = 1;
                if (fl && (ch | 32) == 'e') ex = 1;
                b[n++] = (char)get1(o);
            }
            b[n] = 0;
            if (!n || (n == 1 && !isxdigit((uint8_t)b[0]))) break;
            if (dst) {
                if (fl) { double d = to_double(b, NULL); if (size == 'l') MEMD(dst) = d; else MEMF(dst) = (float)d; }
                else {
                    uint32_t v = to_long(b, NULL, c == 'i' ? 0 : c == 'o' ? 8 : c == 'x' || c == 'X' || c == 'p' ? 16 : 10, 1);
                    if (size == 'h') MEM16(dst) = (uint16_t)v; else MEM32(dst) = v;
                }
            }
        }
        if (!skip) count++;
    }
    note(o);
    RET(count, 0);
}

/* -------------------------------------------------------------- path names */

static void c_splitpath(void) {                      /* (path, drive, dir, name, ext) */
    const char *p = ASTR(0);
    char *drive = ASTR(1), *dir = ASTR(2), *name = ASTR(3), *ext = ASTR(4);
    if (drive) drive[0] = 0;
    if (p[0] && p[1] == ':') { if (drive) drive[0] = p[0], drive[1] = ':', drive[2] = 0; p += 2; }
    const char *slash = NULL, *dot = NULL, *e = p;
    for (; *e; e++) { if (*e == '\\' || *e == '/') slash = e + 1, dot = NULL; else if (*e == '.') dot = e; }
    if (!slash) slash = p;
    if (!dot) dot = e;
#define PART(d, from, to) if (d) { size_t n = (size_t)((to) - (from)); if (n > 255) n = 255; memcpy(d, from, n); d[n] = 0; }
    PART(dir, p, slash)
    PART(name, slash, dot)
    PART(ext, dot, e)
#undef PART
    RETV(0);
}
static void c_makepath(void) {                       /* (out, drive, dir, name, ext) */
    char b[1024];
    const char *drive = ASTR(1), *dir = ASTR(2), *name = ASTR(3), *ext = ASTR(4);
    size_t n = 0;
    b[0] = 0;
    if (drive && *drive) n += (size_t)snprintf(b + n, sizeof b - n, "%c:", *drive);
    if (dir && *dir) {
        n += (size_t)snprintf(b + n, sizeof b - n, "%s", dir);
        if (b[n - 1] != '\\' && b[n - 1] != '/') b[n++] = '\\', b[n] = 0;
    }
    if (name && *name) n += (size_t)snprintf(b + n, sizeof b - n, "%s", name);
    if (ext && *ext) n += (size_t)snprintf(b + n, sizeof b - n, "%s%s", *ext == '.' ? "" : ".", ext);
    if (n > 259) n = 259;
    memcpy(APTR(0), b, n);
    ASTR(0)[n] = 0;
    RETV(0);
}
/* A full path as Windows spells it: drive, backslashes, no . or .. */
static void full_path(const char *rel, char *out, size_t cap) {
    char cwd[1024], in[2048], *part[128];
    int n = 0;
    if (getcwd(cwd, sizeof cwd)) hle_guest_path(cwd, in, sizeof in); else strcpy(in, "C:\\");
    if (rel[0] && rel[1] == ':') snprintf(in, sizeof in, "%s", rel);
    else if (rel[0] == '\\' || rel[0] == '/') snprintf(in + 2, sizeof in - 2, "%s", rel);
    else { size_t k = strlen(in); snprintf(in + k, sizeof in - k, "\\%s", rel); }
    char drive = in[0];
    for (char *p = in + 2; *p; ) {
        while (*p == '\\' || *p == '/') *p++ = 0;
        if (!*p) break;
        char *s = p;
        while (*p && *p != '\\' && *p != '/') p++;
        char end = *p;
        *p = 0;
        if (!strcmp(s, "..")) { if (n) n--; }
        else if (strcmp(s, ".") && n < 128) part[n++] = s;
        if (end) p++;
    }
    size_t k = (size_t)snprintf(out, cap, "%c:%s", drive, n ? "" : "\\");
    for (int i = 0; i < n && k < cap; i++) k += (size_t)snprintf(out + k, cap - k, "\\%s", part[i]);
}
static void c_fullpath(void) {                       /* (out or NULL, path, size) */
    char b[1024];
    full_path(ASTR(1), b, sizeof b);
    if (!A32(0)) RET(hle_guest_strdup(b), 0);
    if (strlen(b) >= A32(2)) { set_errno(ERANGE); RET(0, 0); }
    strcpy(ASTR(0), b);
    RET(A32(0), 0);
}

/* -------------------------------------------------------------------- time */

static __thread uint32_t t_tm;
static uint32_t put_tm(const struct tm *t, uint32_t at) {
    const int v[9] = { t->tm_sec, t->tm_min, t->tm_hour, t->tm_mday, t->tm_mon, t->tm_year, t->tm_wday, t->tm_yday, t->tm_isdst };
    for (uint32_t i = 0; i < 9; i++) MEM32(at + 4 * i) = (uint32_t)v[i];
    return at;
}
static struct tm get_tm(uint32_t at) {
    struct tm t = { 0 };
    t.tm_sec = (int)MEM32(at), t.tm_min = (int)MEM32(at + 4), t.tm_hour = (int)MEM32(at + 8), t.tm_mday = (int)MEM32(at + 12);
    t.tm_mon = (int)MEM32(at + 16), t.tm_year = (int)MEM32(at + 20), t.tm_wday = (int)MEM32(at + 24);
    t.tm_yday = (int)MEM32(at + 28), t.tm_isdst = (int)MEM32(at + 32);
    return t;
}
static void c_time(void) {
    uint32_t t = (uint32_t)time(NULL);
    if (A32(0)) MEM32(A32(0)) = t;
    RET(t, 0);
}
static void broken_down(int utc) {
    time_t t = (time_t)(int32_t)MEM32(A32(0));
    struct tm r;
    if (t < 0) RET(0, 0);
    if (utc) gmtime_r(&t, &r); else localtime_r(&t, &r);
    if (!t_tm) t_tm = zalloc(36);
    RET(put_tm(&r, t_tm), 0);
}
static void c_localtime(void) { broken_down(0); }
static void c_gmtime(void)    { broken_down(1); }
static void c_mktime(void) {
    struct tm t = get_tm(A32(0));
    time_t r = mktime(&t);
    if (r != (time_t)-1) put_tm(&t, A32(0));
    RET((uint32_t)r, 0);
}
static void c_strftime(void) {                       /* (out, size, format, tm) */
    struct tm t = get_tm(A32(3));
    char f[512], b[2048];
    size_t n = 0;
    for (const char *s = ASTR(2); *s && n < sizeof f - 24; s++) {
        if (*s != '%') { f[n++] = *s; continue; }
        if (*++s == '#') s++;
        if (!*s) break;
        /* the "C" locale's date and time, which are not the host's */
        const char one[3] = { '%', *s, 0 };
        const char *as = *s == 'c' ? "%m/%d/%y %H:%M:%S" : *s == 'x' ? "%m/%d/%y" : *s == 'X' ? "%H:%M:%S" : one;
        n += strlcpy(f + n, as, sizeof f - n);
    }
    f[n] = 0;
    b[0] = 0;
    size_t len = n ? strftime(b, sizeof b, f, &t) : 0;
    if (len >= A32(1)) { if (A32(1)) *ASTR(0) = 0; RET(0, 0); }
    memcpy(APTR(0), b, len + 1);
    RET(len, 0);
}

/* ----------------------------------------------------------------- sorting
 * The order equal elements end up in shows (a game that sorts what it draws
 * by depth), so this is the runtime's own scheme, as its documentation and
 * behaviour give it: quicksort on the middle element, the smaller part
 * first, and a selection of the largest for eight elements or fewer. */

static __thread uint32_t q_cmp, q_w;             /* a compare function may hand the machine over */
static int cmp_at(uint32_t a, uint32_t b) {
    uint32_t args[2] = { a, b };
    return (int32_t)hle_call_guest(q_cmp, 2, args);
}
static void swap_at(uint32_t a, uint32_t b) {
    if (a == b) return;
    uint8_t *x = (uint8_t *)hle_ptr(a), *y = (uint8_t *)hle_ptr(b);
    for (uint32_t i = 0; i < q_w; i++) { uint8_t t = x[i]; x[i] = y[i], y[i] = t; }
}
static void c_qsort(void) {                          /* (base, count, width, compare) */
    uint32_t base = A32(0), num = A32(1), los[30], his[30];
    uint32_t keep_cmp = q_cmp, keep_w = q_w;         /* a compare function may sort */
    int sp = 0;
    q_w = A32(2), q_cmp = A32(3);
    if (num < 2 || !q_w) goto done;
    uint32_t lo = base, hi = base + q_w * (num - 1);
    for (;;) {
        uint32_t size = (hi - lo) / q_w + 1;
        if (size <= 8) {
            for (uint32_t h = hi; h > lo; h -= q_w) {
                uint32_t max = lo;
                for (uint32_t p = lo + q_w; p <= h; p += q_w) if (cmp_at(p, max) > 0) max = p;
                swap_at(max, h);
            }
        } else {
            swap_at(lo + size / 2 * q_w, lo);
            uint32_t l = lo, h = hi + q_w;
            for (;;) {
                do l += q_w; while (l <= hi && cmp_at(l, lo) <= 0);
                do h -= q_w; while (h > lo && cmp_at(h, lo) >= 0);
                if (h < l) break;
                swap_at(l, h);
            }
            swap_at(lo, h);
            if (h - 1 - lo >= hi - l) {
                if (lo + q_w < h) los[sp] = lo, his[sp++] = h - q_w;
                if (l < hi) { lo = l; continue; }
            } else {
                if (l < hi) los[sp] = l, his[sp++] = hi;
                if (lo + q_w < h) { hi = h - q_w; continue; }
            }
        }
        if (--sp < 0) break;
        lo = los[sp], hi = his[sp];
    }
done:
    q_cmp = keep_cmp, q_w = keep_w;
    RETV(0);
}

/* ---------------------------------------------------------- start and end */

static void c_initterm(void) {                       /* (first, end): the constructors */
    for (uint32_t p = A32(0), e = A32(1); p < e; p += 4)
        if (MEM32(p)) hle_call_guest(MEM32(p), 0, NULL);
    RETV(0);
}
static uint32_t g_onexit[256];
static int g_nonexit;
static void c_onexit(void) {
    if (g_nonexit >= 256) RET(0, 0);
    g_onexit[g_nonexit++] = A32(0);
    RET(A32(0), 0);
}
/* A DLL's own list, a block it allocated: [*begin, *end) with room after. */
static void c_dllonexit(void) {                      /* (function, &begin, &end) */
    uint32_t pb = A32(1), pe = A32(2), b = MEM32(pb), used = MEM32(pe) - b;
    if (used + 4 > hle_heap_size(hle_ptr(b))) {
        uint32_t nb = hle_va(hle_heap_realloc(hle_ptr(b), used + 1024, 0));
        if (!nb) RET(0, 0);
        MEM32(pb) = nb, MEM32(pe) = nb + used;
    }
    MEM32(MEM32(pe)) = A32(0);
    MEM32(pe) += 4;
    RET(A32(0), 0);
}
static void leave(int code, int run_atexit) {
    static int leaving;
    if (run_atexit && !leaving) {
        leaving = 1;
        while (g_nonexit) hle_call_guest(g_onexit[--g_nonexit], 0, NULL);
    }
    crt_flush_all();
    hle_exit(code);
}
static void c_exit(void)      { leave((int)A32(0), 1); }
static void c__exit(void)     { leave((int)A32(0), 0); }
static void c_abort(void)     { hle_fatal("abort() called from guest 0x%08X", g_cur_func); }
static void c_purecall(void)  { hle_fatal("pure virtual function called from guest 0x%08X", g_cur_func); }
static void c_terminate(void) { hle_fatal("terminate() called from guest 0x%08X", g_cur_func); }
static void c_getmainargs(void) {                    /* (&argc, &argv, &env, wildcards, startup info) */
    MEM32(A32(0)) = MEM32(d_argc), MEM32(A32(1)) = MEM32(d_argv), MEM32(A32(2)) = d_envp;
    RET(0, 0);
}
static void c_p_fmode(void)   { RET(d_fmode, 0); }
static void c_p_commode(void) { RET(d_commode, 0); }
static void c_p_argc(void)    { RET(d_argc, 0); }
static void c_p_argv(void)    { RET(d_argv, 0); }
static void c_set_app_type(void) { RETV(0); }
static void c_XcptFilter(void)   { RET(0, 0); }      /* EXCEPTION_CONTINUE_SEARCH */

/* ----------------------------------------------------------------- threads
 * On the toolkit's CreateThread, which runs a stdcall start routine with one
 * argument; hle_call_guest puts the registers back afterwards, so a cdecl one
 * (_beginthread's) can be started the same way. */

static uint32_t start_thread(uint32_t start, uint32_t arg, uint32_t flags, uint32_t tid_at) {
    uint32_t args[6] = { 0, 0, start, arg, flags, tid_at };
    return hle_call_guest(hle_resolve("CreateThread"), 6, args);
}
static void end_thread(uint32_t code) { hle_call_guest(hle_resolve("ExitThread"), 1, &code); }
static void c_beginthread(void) {                    /* (start, stack, arg) */
    uint32_t h = start_thread(A32(0), A32(2), 0, 0);
    RET(h ? h : 0xFFFFFFFFu, 0);
}
static void c_beginthreadex(void) { RET(start_thread(A32(2), A32(3), A32(4), A32(5)), 0); }   /* (security, stack, start, arg, flags, &tid) */
static void c_endthread(void)   { end_thread(0); }
static void c_endthreadex(void) { end_thread(A32(0)); }

const win32hle_shim crt_shims[] = {
    { "malloc", c_malloc }, { "calloc", c_calloc }, { "realloc", c_realloc }, { "free", c_free },
    { "??2@YAPAXI@Z", c_malloc }, { "??3@YAXPAX@Z", c_free },
    { "_msize", c_msize }, { "_expand", c_expand },
    { "memcpy", c_memcpy }, { "memmove", c_memcpy }, { "memset", c_memset }, { "memcmp", c_memcmp },
    { "strlen", c_strlen }, { "strchr", c_strchr }, { "strrchr", c_strrchr }, { "strstr", c_strstr },
    { "strcmp", c_strcmp }, { "strncmp", c_strncmp }, { "_stricmp", c_stricmp }, { "strncpy", c_strncpy },
    { "_strdup", c_strdup }, { "strtok", c_strtok },
    { "_mbschr", c_strchr }, { "_mbsrchr", c_strrchr }, { "_mbsstr", c_strstr }, { "_mbscmp", c_strcmp },
    { "_mbsnbcmp", c_strncmp }, { "_mbsnbicmp", c_strnicmp }, { "_mbscspn", c_strcspn }, { "_mbsspn", c_strspn },
    { "_mbspbrk", c_strpbrk }, { "_mbslwr", c_strlwr }, { "_mbsupr", c_strupr }, { "_mbsrev", c_strrev },
    { "_mbsinc", c_mbsinc }, { "_mbsdec", c_mbsdec }, { "_mbclen", c_mbclen },
    { "_ismbcdigit", c_ismbcdigit }, { "_ismbcspace", c_ismbcspace }, { "_setmbcp", c_setmbcp },
    { "wcslen", c_wcslen }, { "wcscpy", c_wcscpy }, { "wcsncpy", c_wcsncpy },
    { "atoi", c_atoi }, { "atol", c_atoi }, { "atof", c_atof }, { "strtol", c_strtol }, { "strtoul", c_strtoul }, { "strtod", c_strtod },
    { "_itoa", c_itoa }, { "_ltoa", c_itoa }, { "_ultoa", c_ultoa }, { "abs", c_abs }, { "labs", c_abs },
    { "rand", c_rand }, { "srand", c_srand },
    { "floor", c_floor }, { "ceil", c_ceil }, { "fabs", c_fabs }, { "modf", c_modf },
    { "_ftol", c_ftol }, { "_CIacos", c_CIacos }, { "_controlfp", c_controlfp }, { "__setusermatherr", c_setusermatherr },
    { "sprintf", c_sprintf }, { "vsprintf", c_vsprintf }, { "_snprintf", c_snprintf }, { "swprintf", c_swprintf },
    { "printf", c_printf }, { "fprintf", c_fprintf }, { "fscanf", c_fscanf },
    { "fopen", c_fopen }, { "_fdopen", c_fdopen }, { "fclose", c_fclose }, { "fflush", c_fflush },
    { "fread", c_fread }, { "fwrite", c_fwrite }, { "fgetc", c_fgetc }, { "fputc", c_fputc }, { "fgets", c_fgets }, { "fputs", c_fputs },
    { "fseek", c_fseek }, { "ftell", c_ftell }, { "fgetpos", c_fgetpos }, { "rewind", c_rewind }, { "clearerr", c_clearerr },
    { "_open_osfhandle", c_open_osfhandle }, { "_get_osfhandle", c_get_osfhandle },
    { "perror", c_perror }, { "remove", c_remove }, { "_stat", c_stat }, { "_errno", c_errno }, { "__doserrno", c_doserrno },
    { "_splitpath", c_splitpath }, { "_makepath", c_makepath }, { "_fullpath", c_fullpath },
    { "time", c_time }, { "localtime", c_localtime }, { "gmtime", c_gmtime }, { "mktime", c_mktime }, { "strftime", c_strftime },
    { "qsort", c_qsort },
    { "_initterm", c_initterm }, { "_onexit", c_onexit }, { "__dllonexit", c_dllonexit },
    { "exit", c_exit }, { "_exit", c__exit }, { "abort", c_abort }, { "_purecall", c_purecall }, { "?terminate@@YAXXZ", c_terminate },
    { "__getmainargs", c_getmainargs }, { "__p__fmode", c_p_fmode }, { "__p__commode", c_p_commode },
    { "__p___argc", c_p_argc }, { "__p___argv", c_p_argv }, { "__set_app_type", c_set_app_type }, { "_XcptFilter", c_XcptFilter },
    { "_beginthread", c_beginthread }, { "_beginthreadex", c_beginthreadex }, { "_endthread", c_endthread }, { "_endthreadex", c_endthreadex },
    { 0, 0 }
};
