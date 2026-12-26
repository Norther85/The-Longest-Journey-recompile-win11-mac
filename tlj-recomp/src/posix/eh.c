/*
 * eh.c: the guest's C++ exceptions, for a 64-bit host.
 *
 * A port of the toolkit's native32/eh32.c, whose head comment explains the
 * scheme: the guest's frames describe themselves (a chain of records from
 * fs:[0], each with a FuncInfo that lists try blocks and destructors), so a
 * throw is dispatched entirely from guest data, and the lifted body that
 * catches is reached by longjmp through the landing pad the lifter gave it.
 * MFC throws in normal play: saving into an empty slot deletes the old
 * picture first, CFile::Remove throws when there is none, and the game
 * catches that.
 *
 * What differs here:
 *
 *   - Guest addresses go through MEM32 and hle_ptr. "Can this be read" is
 *     "is it inside one of the images": handlers and tables are constants.
 *   - Both ends of a throw may be MFC42's. Its frames are built by the
 *     imported _EH_prolog, and some of its handler stubs end in a short jump.
 *   - A throw can cross a callback (a window procedure, a thread's start, a
 *     compare function), which holds a claim on the machine and scratch
 *     memory. Each landing pad remembers both, and coming back to it drops
 *     what was taken since.
 *
 * TLJ_TRACE_EH=1 prints every throw and where it is caught.
 */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "posix.h"

#define EH_MAGIC_VC6   0x19930520u
#define EH_MAGIC_VC8   0x19930522u

/* The landing pads of this thread's live lifted bodies, newest first, and
 * beside each what the host held when it was entered. */
static __thread recomp_ehframe_t *t_frames;
typedef struct { int depth; uint32_t scratch, obj, info; } held;
static __thread held *t_held;
static __thread int t_n, t_cap;
/* The exception a running catch block holds, for a bare `throw;`. */
static __thread uint32_t t_obj, t_info;

static int trace;

void recomp_eh_push(recomp_ehframe_t *f) {
    if (t_n == t_cap) t_held = (held *)realloc(t_held, sizeof *t_held * (size_t)(t_cap = t_cap ? 2 * t_cap : 256));
    held h = { hle_mach_depth(), hle_scratch_mark(), t_obj, t_info };
    t_held[t_n++] = h;
    f->prev = t_frames, t_frames = f;
}
void recomp_eh_pop(recomp_ehframe_t *f) {
    int n = t_n;
    for (recomp_ehframe_t *p = t_frames; p; p = p->prev, n--)
        if (p == f) { t_frames = f->prev, t_n = n - 1; return; }
}
recomp_ehframe_t *recomp_eh_owner(uint32_t esp) {
    for (recomp_ehframe_t *f = t_frames; f; f = f->prev) if (f->entry_esp > esp) return f;
    return NULL;
}
void recomp_eh_resume(recomp_ehframe_t *f, uint32_t resume) {
    while (t_frames && t_frames != f) t_frames = t_frames->prev, t_n--;
    if (!t_frames) hle_fatal("landing pad of sub_%08X is gone", f->func);
    held *h = &t_held[t_n - 1];
    hle_mach_unwind(h->depth);
    hle_scratch_release(h->scratch);
    t_obj = h->obj, t_info = h->info;
    f->resume = resume;
    g_cur_func = f->func;
    longjmp(f->jb, 1);
}
static recomp_ehframe_t *frame_at(uint32_t ebp) {
    for (recomp_ehframe_t *f = t_frames; f; f = f->prev) if (f->entry_esp == ebp + f->off) return f;
    return NULL;
}

/* The FuncInfo a C++ frame's handler stub names, or 0: `mov eax, FuncInfo`
 * and a jump to __CxxFrameHandler, near, short or through an import. The stub
 * is what the record points at, so only its own first byte counts: a __try
 * frame's handler is a bare jump that a C++ stub may well follow. */
static uint32_t funcinfo(uint32_t h) {
    if (!mod_readable(h, 11) || MEM8(h) != 0xB8) return 0;
    uint32_t op = MEM8(h + 5), fi = MEM32(h + 1);
    if (op != 0xE9 && op != 0xEB && !(op == 0xFF && MEM8(h + 6) == 0x25)) return 0;
    return mod_readable(fi, 20) && MEM32(fi) >= EH_MAGIC_VC6 && MEM32(fi) <= EH_MAGIC_VC8 ? fi : 0;
}

/* Run a destructor or catch block: guest code with ebp = its function's, on
 * the current stack, below the throw. Returns eax; the rest is put back. */
static uint32_t call_funclet(uint32_t va, uint32_t ebp_of) {
    recomp_func_t fn = recomp_lookup(va);
    if (!fn) fn = recomp_lookup_import(va);
    if (!fn) hle_fatal("exception funclet 0x%08X (%s) is not lifted", va, mod_name_at(va));
    uint32_t esp = g_esp, ebp = g_ebp, ebx = g_ebx, esi = g_esi, edi = g_edi, cur = g_cur_func;
    g_ebp = ebp_of;
    g_esp -= 4;
    MEM32(g_esp) = 0;
    fn();
    uint32_t eax = g_eax;
    g_esp = esp, g_ebp = ebp, g_ebx = ebx, g_esi = esi, g_edi = edi, g_cur_func = cur;
    return eax;
}

/* Destroy a frame's locals from its current state down to `to`. */
static void unwind_to(uint32_t rec, uint32_t fi, int to) {
    int s = (int)MEM32(rec + 8), max = (int)MEM32(fi + 4);
    uint32_t map = MEM32(fi + 8);
    while (s != to && s >= 0 && s < max) {
        uint32_t action = MEM32(map + 8 * (uint32_t)s + 4);
        s = (int)MEM32(map + 8 * (uint32_t)s);
        MEM32(rec + 8) = (uint32_t)s;
        if (action) call_funclet(action, rec + 12);
    }
}

/* The CatchableType of a throw that a catch of `type` takes, or 0. By name:
 * the thrower and the catcher can be different modules. */
static uint32_t catchable(uint32_t info, uint32_t type) {
    uint32_t arr = MEM32(info + 12), n = MEM32(arr);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t ct = MEM32(arr + 4 + 4 * i), td = MEM32(ct + 4);
        if (td == type || !strcmp((const char *)hle_ptr(td + 8), (const char *)hle_ptr(type + 8))) return ct;
    }
    return 0;
}

/* Store the thrown object into the catch's variable. */
static void bind_object(uint32_t handler, uint32_t ct, uint32_t obj, uint32_t ebp) {
    uint32_t adj = MEM32(handler), disp = MEM32(handler + 8);
    if (!MEM32(handler + 4) || !disp || !ct) return;           /* catch (...), or no variable */
    uint32_t dst = ebp + disp, src = obj + MEM32(ct + 8), size = MEM32(ct + 20), copy = MEM32(ct + 24);
    if (adj & 8) MEM32(dst) = src;                             /* by reference */
    else if ((MEM32(ct) & 1) || !copy) memmove(hle_ptr(dst), hle_ptr(src), size);
    else {                                                     /* copy constructor: thiscall, one argument */
        uint32_t ecx = g_ecx, esp = g_esp;
        g_ecx = dst;
        g_esp -= 4;
        MEM32(g_esp) = src;
        call_funclet(copy, g_ebp);
        g_ecx = ecx, g_esp = esp;
    }
}

static const char *type_of(uint32_t info) {
    uint32_t arr = info ? MEM32(info + 12) : 0;
    return arr && MEM32(arr) ? (const char *)hle_ptr(MEM32(MEM32(arr + 4) + 4) + 8) : "?";
}

/* Find the catch, unwind to it, run it, go on in its function. Returns only
 * if nothing in the guest catches the throw. */
static void dispatch(uint32_t obj, uint32_t info) {
    uint32_t top = MEM32(g_fs_base);
    for (uint32_t rec = top; rec && rec != 0xFFFFFFFFu; rec = MEM32(rec)) {
        uint32_t fi = funcinfo(MEM32(rec + 4));
        if (!fi) continue;                                     /* a __try frame: skipped, not asked */
        int state = (int)MEM32(rec + 8);
        uint32_t ntry = MEM32(fi + 12), tries = MEM32(fi + 16);
        for (uint32_t t = 0; t < ntry; t++) {
            uint32_t tb = tries + 20 * t, ncatch = MEM32(tb + 12);
            int lo = (int)MEM32(tb), hi = (int)MEM32(tb + 4);
            if (state < lo || state > hi) continue;
            for (uint32_t c = 0; c < ncatch; c++) {
                uint32_t h = MEM32(tb + 16) + 16 * c, type = MEM32(h + 4), ct = type ? catchable(info, type) : 0;
                if (type && !ct) continue;
                uint32_t ebp = rec + 12;
                if (trace)
                    fprintf(stderr, "[eh] %s caught at 0x%08X (%s), frame 0x%08X\n",
                            type_of(info), MEM32(h + 12), mod_name_at(MEM32(h + 12)), ebp);
                for (uint32_t r = top; r != rec; r = MEM32(r)) {
                    uint32_t f = funcinfo(MEM32(r + 4));
                    if (f) unwind_to(r, f, -1);
                }
                unwind_to(rec, fi, lo);
                MEM32(g_fs_base) = rec;
                MEM32(rec + 8) = (uint32_t)(hi + 1);
                bind_object(h, ct, obj, ebp);
                t_obj = obj, t_info = info;
                uint32_t resume = call_funclet(MEM32(h + 12), ebp);
                recomp_ehframe_t *f = frame_at(ebp);
                if (!f) hle_fatal("frame 0x%08X caught %s, but no lifted body owns it (continues at 0x%08X)", ebp, type_of(info), resume);
                g_ebp = ebp;
                g_esp = MEM32(ebp - 0x10);                     /* as the prologue left it */
                g_eax = resume;
                recomp_eh_resume(f, resume);
            }
        }
    }
}

/* _CxxThrowException(object, ThrowInfo), stdcall; no ThrowInfo: `throw;` */
static void x_throw(void) {
    uint32_t obj = A32(0), info = A32(1), from = g_cur_func;
    if (trace) fprintf(stderr, "[eh] %s %s from sub_%08X (%s)\n", info ? "throw" : "rethrow", type_of(info ? info : t_info), from, mod_name_at(from));
    if (!info) obj = t_obj, info = t_info;
    if (!info) hle_fatal("rethrow with no exception active, from guest 0x%08X", from);
    dispatch(obj, info);
    hle_fatal("C++ exception %s from guest 0x%08X (%s): nothing catches it", type_of(info), from, mod_name_at(from));
}

/* _EH_prolog: the frame of every MFC42 function with a try block or a local
 * to destroy. Called with eax = the handler stub and the return address
 * where the caller's ebp belongs; builds {next, handler, state} below it,
 * points ebp at the saved ebp and returns with the record on the stack. */
static void x_eh_prolog(void) {
    uint32_t e = g_esp;
    MEM32(e - 4) = 0xFFFFFFFFu;
    MEM32(e - 8) = g_eax;
    MEM32(e - 12) = MEM32(g_fs_base);
    MEM32(g_fs_base) = e - 12;
    MEM32(e) = g_ebp;
    g_ebp = e;
    g_esp = e - 12;
}

/* The operating system calls these with a frame's record; here dispatch reads
 * the record itself. */
static void x_frame_handler(void) { hle_fatal("a frame handler was called from guest 0x%08X", g_cur_func); }

void eh_init(void) { trace = getenv("TLJ_TRACE_EH") != NULL; }

const win32hle_shim eh_shims[] = {
    { "_CxxThrowException", x_throw },
    { "_EH_prolog", x_eh_prolog },
    { "__CxxFrameHandler", x_frame_handler },
    { "_except_handler3", x_frame_handler },
    { 0, 0 }
};
