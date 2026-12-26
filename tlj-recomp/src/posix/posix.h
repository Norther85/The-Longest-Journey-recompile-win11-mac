/*
 * posix.h: what the files of the Mac host share.
 *
 * The Windows host (src/runtime/host.c) runs the lifted modules in a 32-bit
 * process and lets Windows answer their imports. Here there is no Windows and
 * no 32-bit process: the guest's 4 GB is one block of a 64-bit process
 * (RECOMP_MEM_BASE), MFC42 is lifted like the game's own modules, and every
 * other import is answered in C, by the toolkit (pcrecomp/runtime/win32hle)
 * and by the files here:
 *
 *   host.c      the program: command line, start order, the game's own fixes
 *   modules.c   the six images, their exports, imports and DllMains
 *   crt.c       MSVCRT.DLL
 *   cxxrt.c     what the modules use of MSVCP60.DLL and MSVCIRT.DLL, RTTI
 *   eh.c        C++ exceptions (a port of native32/eh32.c)
 *   winmore.c   USER32, GDI32, KERNEL32 calls MFC makes and the toolkit lacks
 *   smack.c     SMACKW32.DLL on ffmpeg
 *   macmenu.m   the host's menu in the Mac's menu bar
 */
#ifndef TLJ_POSIX_H
#define TLJ_POSIX_H

#include <stdint.h>
#include "win32hle.h"

/* ---- modules.c ---- */
enum { MOD_GAME, MOD_DX, MOD_W, MOD_S, MOD_L, MOD_MFC, MOD_COUNT };
int         mod_map_all(const char *rebased_dir, const char *guest_dir);  /* 0 on success */
int         mod_bind_all(int verbose);             /* how many imports nothing answers */
void        mod_attach_all(void);                  /* every DllMain, imports first */
uint32_t    mod_base(int which);
uint32_t    mod_entry(int which);
uint32_t    mod_export(int which, const char *name);
int         mod_readable(uint32_t va, uint32_t n); /* inside one of the images */
const char *mod_name_at(uint32_t va);              /* which image, for messages */
extern const win32hle_shim mod_shims[];

/* A toolkit shim by name, for a shim of ours that adds to what it does. */
recomp_func_t toolkit_shim(const win32hle_shim *table, const char *name);

/* ---- crt.c ---- */
extern const win32hle_shim crt_shims[];
void     crt_init(const char *command_line);       /* the data exports, in guest memory */
uint32_t crt_data(const char *name);               /* a data export's address, or 0 */
uint32_t crt_malloc(uint32_t n);
void     crt_flush_all(void);

/* ---- cxxrt.c ---- */
extern const win32hle_shim cxxrt_shims[];
void     cxxrt_init(void);
uint32_t cxxrt_data(const char *name);

/* ---- eh.c ---- */
extern const win32hle_shim eh_shims[];
void     eh_init(void);

/* ---- winmore.c ---- */
extern const win32hle_shim winmore_shims[];

/* ---- smack.c ---- */
extern const win32hle_shim smack_shims[];

/* ---- macmenu.m and host.c ---- */
void mac_menu(const hle_menu_item_t *(*items)(int *n), void (*chosen)(int id), int settings);
void mac_away(int on);                             /* macOS runs a loop of its own on this thread: it begins, it ends */

/* ---- a double among a cdecl function's arguments, and one returned ---- */
static inline double arg_f64(int i) {
    uint64_t b = (uint64_t)A32(i) | (uint64_t)A32(i + 1) << 32;
    double d;
    memcpy(&d, &b, 8);
    return d;
}
#define RET_F64(v) do { double rv_ = (v); fp_push_ring(rv_, 0); g_esp += 4; return; } while (0)

#endif
