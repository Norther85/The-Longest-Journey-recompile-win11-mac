/*
 * The Longest Journey - static recompilation host.
 * From the Dungeon Siege host, with pcrecomp's modules32.c for the DLLs.
 *
 * A 32-bit host on pcrecomp's runtime/native32 (the native bridge, callbacks
 * and machine lock; see its header). Five guest modules, all lifted: game.exe
 * and the engine DLLs it is split into (GOG build 142, MSVC 6). They import
 * C++ classes from each other by decorated name, functions and a few static
 * members, and those imports go to the lifted modules. Everything else is
 * native: MFC42, MSVCP60, MSVCIRT, binkw32 and smackw32 from the game folder,
 * MSVCRT, DirectDraw, DirectSound and the rest from Windows.
 *
 *   build\tlj.exe                 dry run: map, bind, check every import
 *   build\tlj.exe --attach        the same, then the engine DLLs' DllMain
 *                                 (their static constructors); game.exe is
 *                                 not entered
 *   build\tlj.exe --run           play, in a window (F11, F12, F9, F10)
 *   build\tlj.exe --run --headless --shot 10 a.bmp   the same on a desktop
 *                                 nobody sees, with a picture after 10 s
 *
 * Linked at /BASE:0x60000000 (CMakeLists.txt), so the guest's addresses are
 * free. Development only for now: it runs from tlj-recomp\, not installed.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbghelp.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define COBJMACROS
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <endpointvolume.h>

#include "native32.h"
#include "present/present.h"
#include "present/present_int.h"     /* present_d3d_shot */
#include "recomp_trace.h"

/* ---- the language ---------------------------------------------------------
 * The Polish release has its own build of the engine DLLs (2000-11-24, tools/
 * rebase.py), so it is a program of its own, tlj-pl.exe: this host over the
 * other lift. Both read the ini, and F10 switches between them (launcher()). */
#ifdef TLJ_PL
#define LANG "pl"
#define GAME_DIR "game-pl"
#define IMAGE_DIR "work\\pl\\rebased"
#define TEST_DIR "work\\game-test-pl"
#define MIXER_PLACE 0x34u            /* its DSBUFFERDESC is DirectX 7's, 16 bytes longer */
#else
#define LANG "en"
#define GAME_DIR "game"
#define IMAGE_DIR "work\\rebased"
#define TEST_DIR "work\\game-test"      /* tools/test_game.py */
#define MIXER_PLACE 0x24u
#endif

/* ---- the guest modules: same names and bases as tools/rebase.py --------- */
#define EXE_NAME "game.exe"
#define EXE_BASE 0x00400000u
static native32_module_t g_modules[] = {
    { EXE_NAME,        EXE_BASE },
    { "DX_Module.dll", 0x10000000u },
    { "w_module.dll",  0x10400000u },
    { "s_module.dll",  0x10500000u },
    { "l_module.dll",  0x10600000u },
};
#define NMODULES ((int)(sizeof g_modules / sizeof g_modules[0]))

static char g_game_dir[MAX_PATH], g_host_dir[MAX_PATH], g_image_dir[MAX_PATH];
static char g_guest_cmdline[4096];
static DWORD g_watchdog_s;
enum { DRY_RUN, ATTACH, RUN };
static int g_mode = DRY_RUN;
static int g_headless, g_classic;
static HDESK g_desk;                 /* where the game's own windows are (see "the window") */
static volatile LONG g_presents;
static volatile DWORD g_last_present;   /* GetTickCount of the last picture */

#define ARG(n) MEM32(g_esp + 4 + 4 * (n))

static IMAGE_NT_HEADERS32* nt_of(uint32_t base) {
    uint8_t* b = (uint8_t*)(uintptr_t)base;
    return (IMAGE_NT_HEADERS32*)(b + ((IMAGE_DOS_HEADER*)b)->e_lfanew);
}

static const char* module_of(uint32_t va) {
    for (int i = 0; i < NMODULES; i++)
        if (va >= g_modules[i].base && native32_in_guest(g_modules[i].base) &&
            va < g_modules[i].base + nt_of(g_modules[i].base)->OptionalHeader.SizeOfImage)
            return g_modules[i].name;
    return "";
}

/* ---- shims (stdcall, arguments from g_esp) ------------------------------ */

/* A message box is logged as well as shown: the game's errors are what a test
 * run needs to see. */
typedef struct { HWND w; const char *text, *title; UINT flags; int answer; } box_t;
static DWORD WINAPI box_thread(LPVOID p) {
    box_t* b = (box_t*)p;
    b->answer = MessageBoxA(NULL, b->text, b->title, b->flags | MB_SETFOREGROUND | MB_TOPMOST);
    return 0;
}
/* The game's thread lives on a hidden desktop: a box it made itself would wait
 * for an answer where nobody sees it. A new thread is on the process's own. */
static int message_box(box_t* b, int in_guest) {
    fprintf(stderr, "[messagebox] %s: %s\n", b->title ? b->title : "", b->text ? b->text : "");
    if (g_classic) return MessageBoxA(b->w, b->text, b->title, b->flags);
    if (g_headless) {                    /* a test run never puts a box on the user's screen: yes, or OK */
        UINT k = b->flags & MB_TYPEMASK;
        return k == MB_YESNO || k == MB_YESNOCANCEL ? IDYES : IDOK;
    }
    HANDLE t = CreateThread(NULL, 0, box_thread, b, 0, NULL);
    if (in_guest) native32_wait(t, INFINITE); else WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
    return b->answer;
}
static void shim_MessageBoxA(void) {
    box_t b = { (HWND)(uintptr_t)ARG(0), (char*)(uintptr_t)ARG(1), (char*)(uintptr_t)ARG(2), ARG(3), 0 };
    g_eax = message_box(&b, 1);
    g_esp += 4 + 4 * 4;
}

/* The game's own debug channel: echoed to stderr. */
static void shim_OutputDebugStringA(void) {
    const char* m = (const char*)(uintptr_t)ARG(0);
    if (m) fprintf(stderr, "[dbg] %s%s", m, (*m && m[strlen(m) - 1] == '\n') ? "" : "\n");
    g_esp += 4 + 1 * 4;
}

/* The game holds the pointer inside 0,0-640,480 of the screen and moves it
 * there. Its screen is a picture in our window: the player's pointer is not
 * its to hold. */
static void shim_ClipCursor(void) {
    g_eax = g_classic ? ClipCursor((RECT*)(uintptr_t)ARG(0)) : TRUE;
    g_esp += 4 + 1 * 4;
}
static void shim_SetCursorPos(void) {
    g_eax = g_classic ? SetCursorPos(ARG(0), ARG(1)) : TRUE;
    g_esp += 4 + 2 * 4;
}

/* DirectSound silences a buffer while the window given to it is not in front,
 * unless it was made with DSBCAPS_GLOBALFOCUS. The game's window never is: the
 * presenter's is. So every buffer but the primary gets that flag. */
#include <mmsystem.h>
#include <dsound.h>
typedef HRESULT (WINAPI *ds_buffer_t)(IDirectSound*, LPCDSBUFFERDESC, IDirectSoundBuffer**, IUnknown*);
static ds_buffer_t g_ds_buffer;
static int g_sound_log;
static int patch_slot(void** slot, void* to, void** was) {
    DWORD old;
    if (*was || !VirtualProtect(slot, 4, PAGE_READWRITE, &old)) return *was != NULL;
    *was = *slot;
    *slot = to;
    VirtualProtect(slot, 4, old, &old);
    return 1;
}
/* --record PREFIX: what the game writes to each of its sound buffers, as raw
 * samples in PREFIX<n>.pcm, taken at Unlock. */
static char g_record[MAX_PATH];
typedef HRESULT (WINAPI* ds_unlock_t)(IDirectSoundBuffer*, void*, DWORD, void*, DWORD);
static ds_unlock_t g_ds_unlock;
static HRESULT WINAPI ds_Unlock(IDirectSoundBuffer* b, void* p1, DWORD n1, void* p2, DWORD n2) {
    static struct { IDirectSoundBuffer* b; FILE* f; } rec[32];
    static volatile LONG lock;
    while (InterlockedExchange(&lock, 1)) Sleep(0);
    int i = 0;
    while (i < 31 && rec[i].b && rec[i].b != b) i++;
    if (!rec[i].b) {
        char file[MAX_PATH + 16];
        WAVEFORMATEX wf = { 0 };
        rec[i].b = b;
        IDirectSoundBuffer_GetFormat(b, &wf, sizeof wf, NULL);
        _snprintf(file, sizeof file - 1, "%s%d.pcm", g_record, i);
        file[sizeof file - 1] = 0;
        rec[i].f = fopen(file, "wb");
        fprintf(stderr, "[sound] %s: %lu Hz, %u channels, %u bits\n", file, wf.nSamplesPerSec, wf.nChannels, wf.wBitsPerSample);
    }
    static int odd;                      /* 16-bit stereo written off a 4-byte step plays as noise */
    if ((((uintptr_t)p1 | n1 | n2) & 3) && odd++ < 20) {
        DWORD play = 0, write = 0;
        IDirectSoundBuffer_GetCurrentPosition(b, &play, &write);
        fprintf(stderr, "[sound] buffer %d: unaligned write of %lu+%lu bytes at %p, cursors %lu %lu\n", i, n1, n2, p1, play, write);
    }
    if (rec[i].f) {
        if (p1 && n1) fwrite(p1, 1, n1, rec[i].f);
        if (p2 && n2) fwrite(p2, 1, n2, rec[i].f);
        fflush(rec[i].f);
    }
    InterlockedExchange(&lock, 0);
    return g_ds_unlock(b, p1, n1, p2, n2);
}
static HRESULT WINAPI ds_CreateSoundBuffer(IDirectSound* ds, LPCDSBUFFERDESC d, IDirectSoundBuffer** out, IUnknown* outer) {
    DSBUFFERDESC c;
    memset(&c, 0, sizeof c);
    memcpy(&c, d, d->dwSize < sizeof c ? d->dwSize : sizeof c);
    if (!g_classic && !(c.dwFlags & DSBCAPS_PRIMARYBUFFER)) c.dwFlags = (c.dwFlags & ~DSBCAPS_STICKYFOCUS) | DSBCAPS_GLOBALFOCUS;
    HRESULT hr = g_ds_buffer(ds, &c, out, outer);
    if (SUCCEEDED(hr) && !(c.dwFlags & DSBCAPS_PRIMARYBUFFER)) {
        void** vt = *(void***)*out;
        /* A bug of the game's own. The mixer's place in its buffer (+0x24, +0x34 in the Polish build, of the
         * object at [0x105211F4]) is set to 0 by one way of starting the sound
         * (0x10513669, Polish 0x10513659) and by nothing in the other (0x10513770,
         * Polish 0x10513760), the one used here:
         * operator new's leftovers stay in it. Unless they are a multiple of 4,
         * every 16-bit stereo sample is written across two, and the whole game plays
         * as full-volume noise. The object's buffer pointer is its +8, so this is
         * that object and no other. */
        uint32_t mixer = *(uint32_t*)(uintptr_t)0x105211F4u;
        if (mixer && (uint32_t)(uintptr_t)out == mixer + 8) {
            uint32_t* at = (uint32_t*)(uintptr_t)(mixer + MIXER_PLACE);
            if (g_sound_log) fprintf(stderr, "[sound] mixer started at %08X, now 0\n", *at);
            *at = 0;
        }
        if (g_record[0]) patch_slot(&vt[19], (void*)ds_Unlock, (void**)&g_ds_unlock);
    }
    if (g_sound_log)
        fprintf(stderr, "[sound] buffer of %lu bytes, flags %lX -> %lX: %08lX\n", d->dwBufferBytes, d->dwFlags, c.dwFlags, hr);
    return hr;
}
static void shim_DirectSoundCreate(void) {
    static HRESULT (WINAPI *create)(const GUID*, IDirectSound**, IUnknown*);
    IDirectSound** out = (IDirectSound**)(uintptr_t)ARG(1);
    if (!create) create = (void*)GetProcAddress(LoadLibraryA("dsound.dll"), "DirectSoundCreate");
    g_eax = create ? (uint32_t)create((const GUID*)(uintptr_t)ARG(0), out, (IUnknown*)(uintptr_t)ARG(2)) : (uint32_t)DSERR_NODRIVER;
    if (!g_eax) patch_slot(&(*(void***)*out)[3], (void*)ds_CreateSoundBuffer, (void**)&g_ds_buffer);
    g_esp += 4 + 3 * 4;
}

static void shim_WaitForSingleObject(void);
static void shim_Sleep(void);
static const native32_shim_t g_shims[] = {
    { "DSOUND.dll#1", shim_DirectSoundCreate },
    { "ClipCursor", shim_ClipCursor },
    { "SetCursorPos", shim_SetCursorPos },
    { "MessageBoxA", shim_MessageBoxA },
    { "WaitForSingleObject", shim_WaitForSingleObject },
    { "Sleep", shim_Sleep },
    { "OutputDebugStringA", shim_OutputDebugStringA },
};

recomp_func_t recomp_lookup_manual(uint32_t va) { (void)va; return NULL; }

/* The game stops a voice, then asks it "still playing?" in a bare loop until it
 * is silent (0x0041C6A0, through vtable slot 0x3C: w_module's thunk 0x10403297,
 * which is S_Module's VoiceWrapper_t::IsPlaying). One guest thread runs at a
 * time here, so the loop took the machine from the threads that were to stop it.
 * The same voice asked about again at once now waits a millisecond, with the
 * machine given up. Only then: a scene asks about each of its sounds twice in
 * every frame, and a millisecond for each of those cost it most of its frames,
 * and kept the loaders below from ever resting. (The Mac's host found this.) */
void sub_10403297(void);
static HANDLE g_never;
static volatile DWORD g_waited_at;       /* when the game last waited for its other threads */
static LONGLONG clock_us(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return t.QuadPart / f.QuadPart * 1000000 + t.QuadPart % f.QuadPart * 1000000 / f.QuadPart;
}
static void still_playing(void) {
    static uint32_t voice;
    static LONGLONG asked;
    static int again;
    uint32_t v = g_ecx;
    sub_10403297();
    if (!g_eax) return;
    again = v == voice && clock_us() - asked < 200 ? again + 1 : 0;
    if (again >= 4) { g_waited_at = GetTickCount(); native32_wait(g_never, 1); }
    voice = v, asked = clock_us();
}
/* The game's idle work (OnIdle, 0x0040D3A0, in the vtable as the thunk
 * 0x00401A82) draws a picture when half a step of the game's time has passed, and
 * until then only looks at the clock, 30,000 times a second. MFC42 calls it for as
 * long as no message waits, so with the mouse still the message hook below never
 * ran and a finished picture was shown only when the last was 50 ms old: 19 of the
 * 60 a second the game drew. Now each is shown here, once it is complete, and a
 * look that drew nothing is followed by a rest with the machine given up. */
void sub_00401A82(void);
static void idle(void) {
    LONGLONG from = clock_us();
    sub_00401A82();
    if (g_classic) return;
    uint32_t more = g_eax;
    LONGLONG took = clock_us() - from;
    native32_dd_flush();
    if (took < 200) native32_wait(g_never, 1);
    g_eax = more;
}
/* The game sleeps in two places only, both waiting for a file from the loaders
 * (w_module 0x1041451E, a saved game or a location's archive; l_module
 * 0x10603A42): they hurry then. Resting at every look, they take seconds over a
 * saved game. */
static void shim_Sleep(void) {
    g_waited_at = GetTickCount();
    native32_wait(g_never, ARG(0));
    g_esp += 4 + 1 * 4;
}

/* Two loader threads (w_module 0x104131CB, l_module 0x10603FBB) ask "stop?"
 * with WaitForSingleObject(h, 0) and look for something to load, in a loop that
 * never rests. The game gives them a low priority, so on its own they only had
 * time nobody wanted. Here one guest thread runs at a time and the machine lock
 * knows no priorities: they took turns from the thread that draws, and a scene
 * fell from 20 frames a second to 6 whenever April walked. So a low-priority
 * thread's look waits up to a millisecond with the machine given up, except
 * while the game waits for something, when the loaders are what it waits for. */
void mach_enter(void);
void mach_leave(void);
static void shim_WaitForSingleObject(void) {
    HANDLE h = (HANDLE)(uintptr_t)ARG(0);
    DWORD ms = ARG(1), rc, err;
    if (!ms && GetThreadPriority(GetCurrentThread()) < THREAD_PRIORITY_NORMAL && GetTickCount() - g_waited_at > 100)
        rc = native32_wait(h, 1), err = GetLastError();
    else {                               /* as native_bridge does it */
        mach_leave();
        rc = WaitForSingleObject(h, ms);
        err = GetLastError();
        mach_enter();
    }
    g_eax = rc;
    g_esp += 4 + 2 * 4;
    SetLastError(err);
}

/* ---- diagnostics --------------------------------------------------------- */

void recomp_not_lifted(uint32_t va) {
    fprintf(stderr, "\n[not-lifted] sub_%08X (%s), called from 0x%08X\n", va, module_of(va), g_cur_func);
    recomp_dump_trace("not-lifted");
    native32_dump_icalls(8);
    fflush(stderr);
    TerminateProcess(GetCurrentProcess(), 2);
}

static LONG crash_report(EXCEPTION_POINTERS* ep) {
    static volatile LONG once;
    EXCEPTION_RECORD* r = ep->ExceptionRecord;
    if (InterlockedExchange(&once, 1)) TerminateProcess(GetCurrentProcess(), 3);   /* a fault while reporting */
    fprintf(stderr, "\n=== fault 0x%08lX at 0x%p, thread %lu ===\n", r->ExceptionCode, r->ExceptionAddress,
            GetCurrentThreadId());
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2) {
        ULONG_PTR op = r->ExceptionInformation[0];
        uint32_t at = (uint32_t)r->ExceptionInformation[1];
        fprintf(stderr, "  %s of 0x%08X %s\n", op == 0 ? "read" : op == 1 ? "write" : "execute", at, module_of(at));
    }
    fprintf(stderr, "  in lifted sub_%08X (%s), last native call %s\n", g_cur_func, module_of(g_cur_func),
            g_cur_import ? g_cur_import : "none");
    fprintf(stderr, "  eax=%08X ecx=%08X edx=%08X ebx=%08X esp=%08X ebp=%08X esi=%08X edi=%08X\n",
            g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi);
    native32_dump_icalls(12);
    if (r->ExceptionCode != EXCEPTION_STACK_OVERFLOW) {
        HANDLE proc = GetCurrentProcess();
        CONTEXT ctx = *ep->ContextRecord;
        STACKFRAME64 sf;
        memset(&sf, 0, sizeof sf);
        sf.AddrPC.Offset = ctx.Eip, sf.AddrPC.Mode = AddrModeFlat;
        sf.AddrFrame.Offset = ctx.Ebp, sf.AddrFrame.Mode = AddrModeFlat;
        sf.AddrStack.Offset = ctx.Esp, sf.AddrStack.Mode = AddrModeFlat;
        SymSetOptions(SymGetOptions() | SYMOPT_LOAD_LINES);
        SymInitialize(proc, NULL, TRUE);
        fprintf(stderr, "  native stack:\n");
        for (int i = 0; i < 16; i++) {
            if (!StackWalk64(IMAGE_FILE_MACHINE_I386, proc, GetCurrentThread(), &sf, &ctx, NULL,
                             SymFunctionTableAccess64, SymGetModuleBase64, NULL) || !sf.AddrPC.Offset)
                break;
            union { SYMBOL_INFO si; char room[sizeof(SYMBOL_INFO) + 200]; } s;
            DWORD64 off = 0;
            memset(&s, 0, sizeof s);
            s.si.SizeOfStruct = sizeof(SYMBOL_INFO);
            s.si.MaxNameLen = 200;
            int named = SymFromAddr(proc, sf.AddrPC.Offset, &off, &s.si);
            fprintf(stderr, "    %08X  %s+0x%X\n", (uint32_t)sf.AddrPC.Offset, named ? s.si.Name : "?", (unsigned)off);
        }
    }
    recomp_trace_flush();
    fflush(stderr);
    TerminateProcess(GetCurrentProcess(), 3);
    return EXCEPTION_CONTINUE_SEARCH;
}

static LONG CALLBACK crash(EXCEPTION_POINTERS* ep) {
    EXCEPTION_RECORD* r = ep->ExceptionRecord;
    if ((r->ExceptionCode & 0xF0000000u) != 0xC0000000u) return EXCEPTION_CONTINUE_SEARCH;
    /* A fault inside a native DLL that is not an execute fault is first-chance:
     * left to the DLL's own __try; one nobody handles reaches crash_unhandled. */
    if (!(r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2 &&
          r->ExceptionInformation[0] == 8)) {
        HMODULE m = NULL;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (LPCSTR)r->ExceptionAddress, &m) && m && m != GetModuleHandleA(NULL))
            return EXCEPTION_CONTINUE_SEARCH;
    }
    return crash_report(ep);
}
static LONG WINAPI crash_unhandled(EXCEPTION_POINTERS* ep) { return crash_report(ep); }

static DWORD WINAPI watchdog(LPVOID unused) {
    (void)unused;
    Sleep(g_watchdog_s * 1000);
    fprintf(stderr, "\n[watchdog] %lu s: in sub_%08X (%s), last native call %s\n", g_watchdog_s, g_cur_func,
            module_of(g_cur_func), g_cur_import ? g_cur_import : "none");
    native32_dump_icalls(24);
    recomp_dump_trace("watchdog");
    fflush(stderr);
    TerminateProcess(GetCurrentProcess(), 4);
    return 0;
}

/* ---- the dry run's check -------------------------------------------------
 * Every import slot looked at again after binding, not the binder's count
 * taken for it: a slot must hold a shim, a lifted function the dispatch knows,
 * a guest module's data (the engine exports static members), or an address in
 * a loaded native DLL. Returns the number of bad slots. */
static int check_imports(uint32_t base) {
    uint8_t* b = (uint8_t*)(uintptr_t)base;
    IMAGE_IMPORT_DESCRIPTOR* d = (IMAGE_IMPORT_DESCRIPTOR*)
        (b + nt_of(base)->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
    int lifted = 0, data = 0, shim = 0, native = 0, bad = 0;
    for (; d->Name; d++) {
        const char* dll = (const char*)(b + d->Name);
        int guest_dll = native32_module_by_name(dll) != NULL;
        uint32_t* ilt = (uint32_t*)(b + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
        uint32_t* iat = (uint32_t*)(b + d->FirstThunk);
        for (; *ilt; ilt++, iat++) {
            const char* why = NULL;
            MEMORY_BASIC_INFORMATION mi;
            if (!*iat) why = "empty";
            else if (native32_shim_name_by_va(*iat)) shim++;
            else if (*module_of(*iat)) {
                uint32_t g = *iat, m = native32_module_by_name(module_of(g))->base;
                IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt_of(m));
                int code = 0;
                for (int i = 0; i < nt_of(m)->FileHeader.NumberOfSections; i++, s++)
                    if (g - m >= s->VirtualAddress && g - m < s->VirtualAddress + s->Misc.VirtualSize)
                        code = (s->Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
                if (!code) data++;
                else if (recomp_lookup(g)) lifted++;
                else why = "guest code that is not lifted";
            } else if (guest_dll) why = "an engine import that left the engine";
            else if (VirtualQuery((void*)(uintptr_t)*iat, &mi, sizeof mi) && mi.State == MEM_COMMIT &&
                     (mi.Type == MEM_IMAGE || native32_name(*iat))) native++;
            else why = "not in any loaded module";
            if (why) {
                bad++;
                if (*ilt & 0x80000000u) fprintf(stderr, "[check] %s: %s#%u -> %08X: %s\n", module_of(base), dll, *ilt & 0xFFFF, *iat, why);
                else fprintf(stderr, "[check] %s: %s!%s -> %08X: %s\n", module_of(base), dll, (char*)(b + *ilt + 2), *iat, why);
            }
        }
    }
    printf("  %-14s %4d imports: %3d lifted, %d engine data, %3d native, %2d shimmed, %d bad\n", module_of(base),
           lifted + data + native + shim + bad, lifted, data, native, shim, bad);
    return bad;
}

/* The native DLLs the imports brought in, and from where: a wrong copy of
 * MFC42 or Bink is found here and not in a crash later. */
static void list_native(void) {
    static const char* dlls[] = { "mfc42.dll", "msvcrt.dll", "msvcp60.dll", "msvcirt.dll", "binkw32.dll",
                                  "smackw32.dll", "ddraw.dll", "dsound.dll" };
    for (int i = 0; i < (int)(sizeof dlls / sizeof *dlls); i++) {
        char p[MAX_PATH] = "NOT LOADED";
        HMODULE m = GetModuleHandleA(dlls[i]);
        if (m) GetModuleFileNameA(m, p, sizeof p);
        printf("  native %-13s %p  %s\n", dlls[i], (void*)m, p);
    }
}

/* ---- the game's registry --------------------------------------------------
 * GOG's installer writes HKCU\Software\Paper Sun\Roots (goggame-*.script);
 * ours is only unpacked. game.exe and l_module.dll read their folders there,
 * and fall back to c:\defaultroot\ without it. The same seven values are
 * served from a file (native32_registry), rewritten at each start because they
 * are only this folder's path: the user's real registry is not touched. */
static void private_registry(void) {
    static const char* names[] = { "Root", "Sound", "Fmv", "Levels", "Program", "Global", "Static" };
    char file[MAX_PATH], dir[2 * MAX_PATH] = "";
    int n = 0;
    for (const char* c = g_game_dir; *c; c++) {          /* a .reg file doubles its backslashes */
        if (*c == '\\') dir[n++] = '\\';
        dir[n++] = *c;
    }
    _snprintf(file, sizeof file - 1, "%s\\tlj-" LANG ".reg", g_host_dir);
    file[sizeof file - 1] = 0;
    FILE* f = fopen(file, "w");
    if (!f) { fprintf(stderr, "cannot write %s\n", file); return; }
    fprintf(f, "REGEDIT4\n\n[HKEY_CURRENT_USER\\Software\\Paper Sun\\Roots]\n");
    for (int i = 0; i < 7; i++)
        fprintf(f, "\"%s\"=\"%s\\\\%s%s\"\n", names[i], dir, i >= 5 ? names[i] : "", i >= 5 ? "\\\\" : "");
    fclose(f);
    printf("  private registry: %d subtree\n", native32_registry(file));
}

/* ---- MFC42's own view of the modules ---------------------------------------
 * MFC42 runs natively and asks Windows about the program it serves, but
 * Windows' loader never saw our modules. CWinApp::SetCurrentHandles
 * (0x6C23B1A2 in the game's copy) asks for the file name of 0x00400000, gets
 * none, looks for its '.' and writes through NULL. So MFC42's import slots for
 * these two are pointed here, in this process's memory only. The guest's own
 * calls are answered by modules32.c. */
static DWORD WINAPI mfc_GetModuleFileNameA(HMODULE h, LPSTR out, DWORD size) {
    native32_module_t* m = native32_module_by_base(h ? (uint32_t)(uintptr_t)h : EXE_BASE);
    if (!m) return GetModuleFileNameA(h, out, size);
    char path[MAX_PATH * 2];
    int n = _snprintf(path, sizeof path - 1, "%s\\%s", g_game_dir, m->name);
    if (!size) return 0;
    strncpy_s(out, size, path, _TRUNCATE);
    return (DWORD)n < size ? (DWORD)n : size;
}
static HMODULE WINAPI mfc_GetModuleHandleA(LPCSTR name) {
    native32_module_t* m = name ? native32_module_by_name(name) : NULL;
    if (!name) return (HMODULE)(uintptr_t)EXE_BASE;
    return m ? (HMODULE)(uintptr_t)m->base : GetModuleHandleA(name);
}
static int patch_import(HMODULE mod, const char* name, void* to) {
    uint8_t* b = (uint8_t*)mod;
    IMAGE_IMPORT_DESCRIPTOR* d = (IMAGE_IMPORT_DESCRIPTOR*)
        (b + nt_of((uint32_t)(uintptr_t)mod)->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
    for (; d->Name; d++) {
        uint32_t *ilt = (uint32_t*)(b + d->OriginalFirstThunk), *iat = (uint32_t*)(b + d->FirstThunk);
        if (!d->OriginalFirstThunk) continue;
        for (; *ilt; ilt++, iat++) {
            DWORD old;
            if (*ilt & 0x80000000u || strcmp((char*)(b + *ilt + 2), name)) continue;
            if (!VirtualProtect(iat, 4, PAGE_READWRITE, &old)) return 0;
            *iat = (uint32_t)(uintptr_t)to;
            VirtualProtect(iat, 4, old, &old);
            return 1;
        }
    }
    return 0;
}
static int WINAPI mfc_MessageBoxA(HWND w, LPCSTR text, LPCSTR title, UINT flags) {
    box_t b = { w, text, title, flags, 0 };
    return message_box(&b, 0);
}
static int patch_mfc(void) {
    HMODULE m = GetModuleHandleA("mfc42.dll");
    return m && patch_import(m, "GetModuleFileNameA", mfc_GetModuleFileNameA) &&
           patch_import(m, "GetModuleHandleA", mfc_GetModuleHandleA) &&
           patch_import(m, "MessageBoxA", mfc_MessageBoxA);
}

/* ---- --profile S N: every thread's place, sampled for N s from second S ----
 * Per thread, the address it is at and, for native code, the lifted function
 * last entered: a thread that waits shows up as a wait, not as work. */
#include <tlhelp32.h>
static DWORD g_prof_at, g_prof_n;
static int g_prof_slow;                 /* --slow: only while a picture is over 80 ms late */
typedef struct { DWORD tid; uint32_t eip; uint32_t n; } prof_t;
static int prof_cmp(const void* a, const void* b) {
    const prof_t *x = a, *y = b;
    return x->n < y->n ? 1 : x->n > y->n ? -1 : 0;
}
static DWORD WINAPI profile(LPVOID unused) {
    (void)unused;
    enum { MAXP = 20000 };
    prof_t* p = (prof_t*)calloc(MAXP, sizeof *p);
    int np = 0, nf = 0;
    unsigned ticks = 0;
    static struct { uint32_t f; const char* imp; unsigned n; } fn[2000];
    HANDLE proc = GetCurrentProcess();
    SymInitialize(proc, NULL, TRUE);
    Sleep(g_prof_at * 1000);
    DWORD t0 = GetTickCount();
    while (GetTickCount() - t0 < g_prof_n * 1000) {
        if (g_prof_slow && GetTickCount() - g_last_present < 80) { Sleep(1); continue; }
        HANDLE sn = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        THREADENTRY32 te = { sizeof te };
        for (BOOL ok = Thread32First(sn, &te); ok; ok = Thread32Next(sn, &te)) {
            if (te.th32OwnerProcessID != GetCurrentProcessId() || te.th32ThreadID == GetCurrentThreadId()) continue;
            HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, te.th32ThreadID);
            CONTEXT c = { CONTEXT_CONTROL };
            if (!t) continue;
            uint32_t eip = 0;
            if (SuspendThread(t) != (DWORD)-1) { if (GetThreadContext(t, &c)) eip = c.Eip; ResumeThread(t); }
            CloseHandle(t);
            int i = 0;
            while (i < np && (p[i].eip != eip || p[i].tid != te.th32ThreadID)) i++;
            if (i == np && np < MAXP) p[np].eip = eip, p[np++].tid = te.th32ThreadID;
            if (i < MAXP) p[i].n++;
        }
        CloseHandle(sn);
        ticks++;
        for (int k = 0; k < 10; k++) {           /* which lifted function has the machine */
            uint32_t f = g_cur_func;
            const char* im = g_cur_import;
            int i = 0;
            while (i < nf && (fn[i].f != f || fn[i].imp != im)) i++;
            if (i == nf && nf < 2000) fn[nf].f = f, fn[nf++].imp = im;
            if (i < 2000) fn[i].n++;
            Sleep(1);
        }
    }
    /* Merged by function, then the top ones. */
    for (int i = 0; i < np; i++) {
        union { SYMBOL_INFO si; char room[sizeof(SYMBOL_INFO) + 200]; } y;
        DWORD64 off = 0;
        memset(&y, 0, sizeof y);
        y.si.SizeOfStruct = sizeof(SYMBOL_INFO), y.si.MaxNameLen = 200;
        if (SymFromAddr(proc, p[i].eip, &off, &y.si)) p[i].eip = (uint32_t)y.si.Address;
        for (int k = 0; k < i; k++)
            if (p[k].tid == p[i].tid && p[k].eip == p[i].eip) { p[k].n += p[i].n; p[i].n = 0; break; }
    }
    qsort(p, np, sizeof *p, prof_cmp);
    printf("[profile] %u samples from %lu s, %ld frames so far; %% of the samples of one thread\n", ticks, g_prof_at, g_presents);
    int shown = 0;
    for (int i = 0; i < np && shown < 40 && p[i].n * 200 > ticks; i++) {
        if (p[i].n == ticks) continue;           /* a thread that never moved: idle */
        shown++;
        union { SYMBOL_INFO si; char room[sizeof(SYMBOL_INFO) + 200]; } y;
        char mod[MAX_PATH] = "";
        HMODULE m = NULL;
        DWORD64 off = 0;
        memset(&y, 0, sizeof y);
        y.si.SizeOfStruct = sizeof(SYMBOL_INFO), y.si.MaxNameLen = 200;
        GetModuleHandleExA(6, (LPCSTR)(uintptr_t)p[i].eip, &m);
        if (m) GetModuleFileNameA(m, mod, sizeof mod);
        printf("   thread %5lu %5.1f%%  %s!%s\n", p[i].tid, 100.0 * p[i].n / ticks, strrchr(mod, '\\') ? strrchr(mod, '\\') + 1 : "?",
               SymFromAddr(proc, p[i].eip, &off, &y.si) ? y.si.Name : "?");
    }
    for (int k = 0; k < 25; k++) {
        int b = 0;
        for (int i = 1; i < nf; i++) if (fn[i].n > fn[b].n) b = i;
        if (fn[b].n * 100 < ticks * 10) break;
        printf("   lifted %5.1f%%  sub_%08X (%s), last native call %s\n", 10.0 * fn[b].n / ticks, fn[b].f, module_of(fn[b].f),
               fn[b].imp ? fn[b].imp : "none");
        fn[b].n = 0;
    }
    free(p);
    return 0;
}

/* ---- a test run's events ---------------------------------------------------
 * --shot S FILE, --click S X Y (in the 640x480 picture), --key S SCANCODE, at S
 * seconds after the game is entered. Input goes the way the presenter's does. */
typedef struct { DWORD s; char what; int a, b; char file[MAX_PATH]; } event_t;
static event_t g_ev[64];
static int g_nev;

typedef struct { HWND w[32]; int n; } windows_t;
static BOOL CALLBACK add_window(HWND w, LPARAM p) {
    windows_t* l = (windows_t*)p;
    DWORD pid;
    RECT r;                          /* Windows adds empty overlay windows of its own */
    GetWindowThreadProcessId(w, &pid);
    if (pid == GetCurrentProcessId() && IsWindowVisible(w) && GetWindowRect(w, &r) && !IsRectEmpty(&r) && l->n < 32) l->w[l->n++] = w;
    return TRUE;
}
/* The visible top-level windows of this process, topmost first. */
static windows_t windows(void) {
    windows_t l = { { 0 }, 0 };
    EnumDesktopWindows(g_desk ? g_desk : GetThreadDesktop(GetCurrentThreadId()), add_window, (LPARAM)&l);
    return l;
}
/* InternalGetWindowText and GetClassName send nothing: safe while the game hangs. */
static void describe(HWND w, const char* pad) {
    WCHAR t[200] = L"";
    char c[64] = "", a[400] = "";
    RECT r;
    InternalGetWindowText(w, t, 200);
    WideCharToMultiByte(CP_UTF8, 0, t, -1, a, sizeof a, NULL, NULL);
    GetClassNameA(w, c, sizeof c);
    GetWindowRect(w, &r);
    printf("%s%p id %d class \"%s\" text \"%s\" %ldx%ld at %ld,%ld%s\n", pad, (void*)w, GetDlgCtrlID(w), c, a,
           r.right - r.left, r.bottom - r.top, r.left, r.top, IsWindowEnabled(w) ? "" : " disabled");
}
static BOOL CALLBACK describe_child(HWND w, LPARAM p) { (void)p; if (IsWindowVisible(w)) describe(w, "      "); return TRUE; }

static void save_bmp(const char* file, int w, int h, const void* bits, DWORD stride) {
    BITMAPINFOHEADER bi = { sizeof bi, w, -h, 1, 32, BI_RGB };
    BITMAPFILEHEADER fh = { 0x4D42, sizeof fh + sizeof bi + stride * h, 0, 0, sizeof fh + sizeof bi };
    FILE* f = fopen(file, "wb");
    if (!f) { printf("[shot] cannot write %s\n", file); return; }
    fwrite(&fh, sizeof fh, 1, f);
    fwrite(&bi, sizeof bi, 1, f);
    fwrite(bits, stride, h, f);
    fclose(f);
}
/* ---- the window ------------------------------------------------------------
 * The game wants 640x480 exclusive full screen, and makes a frame, child
 * windows of the same size over it (FMVWnd, MainMenuWnd) and dialogs at screen
 * coordinates. Scaled in place they would cover the picture and take the mouse
 * at the wrong points. So the game's thread runs on a private desktop, where
 * its windows are at 0,0 as it expects and nobody sees them;
 * native32_dd_windowed gives it an off-screen surface for a screen; and
 * pcrecomp's presenter shows that in a window of ours, on the main thread
 * (F11 fullscreen, F12 scaling, F9 color, F10 settings). Its keys and mouse are
 * posted to the game's window under the point. --classic leaves the game its own
 * windows and DirectDraw. */
static CRITICAL_SECTION g_frame_cs;
static uint32_t* g_frame;
static int g_frame_w, g_frame_h;
static unsigned g_frame_seq;
static DWORD g_game_tid;

static uint32_t to8(uint32_t v, uint32_t mask) {
    if (!mask) return 0;
    while (!(mask & 1)) mask >>= 1, v >>= 1;
    return (v & mask) * 255 / mask;
}
static int take_present(void* surface, int version, const void* src_rect) {
    typedef HRESULT (WINAPI *lock_t)(void*, RECT*, void*, DWORD, HANDLE);
    typedef HRESULT (WINAPI *unlock_t)(void*, void*);
    (void)src_rect;
    void** vt = *(void***)surface;
    if (!vt) return 0;
    uint8_t d[0x7C] = { 0 };
    *(DWORD*)d = version >= 4 ? 0x7C : 0x6C;
    /* No DDLOCK_WAIT: the game may hold its own lock on this very thread. */
    if (((lock_t)vt[25])(surface, NULL, d, 0x10 /* READONLY */ | 0x800 /* NOSYSLOCK */, NULL) < 0) return 0;
    int h = *(int*)(d + 0x08), w = *(int*)(d + 0x0C), pitch = *(int*)(d + 0x10);
    const uint8_t* px = *(const uint8_t**)(d + 0x24);
    uint32_t bits = *(uint32_t*)(d + 0x54), rm = *(uint32_t*)(d + 0x58), gm = *(uint32_t*)(d + 0x5C), bm = *(uint32_t*)(d + 0x60);
    EnterCriticalSection(&g_frame_cs);
    if (w != g_frame_w || h != g_frame_h) {
        free(g_frame);
        g_frame = (uint32_t*)calloc((size_t)w * h, 4);
        g_frame_w = w, g_frame_h = h;
        fprintf(stderr, "[present] %dx%d %u bpp\n", w, h, bits);
    }
    for (int y = 0; g_frame && y < h; y++) {
        uint32_t* o = g_frame + (size_t)y * w;
        if (bits == 32) memcpy(o, px + (size_t)y * pitch, (size_t)w * 4);
        else if (bits == 16) {
            const uint16_t* q = (const uint16_t*)(px + (size_t)y * pitch);
            for (int x = 0; x < w; x++) o[x] = to8(q[x] & rm, rm) << 16 | to8(q[x] & gm, gm) << 8 | to8(q[x] & bm, bm);
        }
    }
    ((unlock_t)vt[32])(surface, NULL);
    g_frame_seq++;
    LeaveCriticalSection(&g_frame_cs);
    InterlockedIncrement(&g_presents);
    DWORD last = g_last_present, now = GetTickCount();   /* a wait the player sees */
    if (last && now - last > 500) fprintf(stderr, "[present] no new picture for %lu ms\n", now - last);
    g_last_present = now;
    return 1;
}
/* A frame drawn less than 15 ms after the last one waits for the message loop
 * (native32_dd_flush). The loop is MFC42's, which is native: a hook on the
 * game's thread sees every message it takes. */
static BYTE g_keys[256];
static LRESULT CALLBACK on_message(int code, WPARAM w, LPARAM l) {
    if (code >= 0) {
        const MSG* m = (const MSG*)l;
        native32_dd_flush();
        /* A posted key does not change the thread's key state, and
         * TranslateMessage reads Shift there: set it, or names have no capitals. */
        if (!g_classic && m->message >= WM_KEYFIRST && m->message <= WM_KEYLAST) SetKeyboardState(g_keys);
    }
    return CallNextHookEx(NULL, code, w, l);
}

/* Windows of another desktop can only be posted to from a thread on it: the
 * presenter's hooks queue the input and this thread hands it over. */
typedef struct { char what; int a, b, c; } input_t;
static input_t g_in[256];
static unsigned g_in_r, g_in_w;
static CRITICAL_SECTION g_in_cs;
static HANDLE g_in_ev;
static void input(char what, int a, int b, int c) {
    EnterCriticalSection(&g_in_cs);
    input_t* last = g_in_w != g_in_r ? &g_in[(g_in_w - 1) % 256] : NULL;
    if (last && what == 'm' && last->what == 'm' && last->c == c) last->a = a, last->b = b;   /* only the last move counts */
    else if (g_in_w - g_in_r < 256) {
        input_t e = { what, a, b, c };
        g_in[g_in_w++ % 256] = e;
    }
    LeaveCriticalSection(&g_in_cs);
    SetEvent(g_in_ev);
}
static HWND game_window(void) {          /* the CDXFrame */
    windows_t l = windows();
    for (int i = 0; i < l.n; i++) {
        char c[64] = "";
        GetClassNameA(l.w[i], c, sizeof c);
        if (!strncmp(c, "Afx:", 4)) return l.w[i];
    }
    return NULL;
}
static void send_mouse(int x, int y, int buttons) {
    static const UINT down[3] = { WM_LBUTTONDOWN, WM_RBUTTONDOWN, WM_MBUTTONDOWN };
    static const WPARAM mk[3] = { MK_LBUTTON, MK_RBUTTON, MK_MBUTTON };
    static int held;
    static struct { DWORD t; int x, y; } last[3];
    GUITHREADINFO gi = { sizeof gi };
    POINT p = { x, y };                  /* the picture is the game's screen */
    HWND w = GetGUIThreadInfo(g_game_tid, &gi) ? gi.hwndCapture : NULL;
    if (w) MapWindowPoints(NULL, w, &p, 1);
    else {
        windows_t l = windows();
        for (int i = 0; i < l.n && !w; i++) {
            RECT r;
            if (IsWindowEnabled(l.w[i]) && GetWindowRect(l.w[i], &r) && PtInRect(&r, p)) w = l.w[i];
        }
        if (!w) return;
        MapWindowPoints(NULL, w, &p, 1);
        for (HWND c; (c = ChildWindowFromPointEx(w, p, CWP_SKIPINVISIBLE | CWP_SKIPDISABLED)) != NULL && c != w; w = c)
            MapWindowPoints(w, c, &p, 1);
    }
    WPARAM keys = (buttons & 1 ? mk[0] : 0) | (buttons & 2 ? mk[1] : 0) | (buttons & 4 ? mk[2] : 0) |
                  (g_keys[VK_SHIFT] & 0x80 ? MK_SHIFT : 0) | (g_keys[VK_CONTROL] & 0x80 ? MK_CONTROL : 0);
    LPARAM xy = MAKELPARAM(p.x, p.y);
    if (buttons == held) PostMessageA(w, WM_MOUSEMOVE, keys, xy);
    for (int i = 0; i < 3; i++) {
        int bit = 1 << i;
        if (!((buttons ^ held) & bit)) continue;
        UINT m = down[i];
        if (buttons & bit) {             /* a double click is Windows' to make, for classes that ask for one */
            DWORD t = GetTickCount();
            if (t - last[i].t <= GetDoubleClickTime() && abs(x - last[i].x) < 4 && abs(y - last[i].y) < 4 &&
                (GetClassLongA(w, GCL_STYLE) & CS_DBLCLKS))
                m += 2, t = 0;
            last[i].t = t, last[i].x = x, last[i].y = y;
        } else m += 1;
        PostMessageA(w, m, keys, xy);
    }
    held = buttons;
}
static void send_key(int sc, int down) {
    UINT vk = MapVirtualKeyA((sc & 0xFF) | (sc & 0xFF00 ? 0xE000 : 0), 3 /* MAPVK_VSC_TO_VK_EX */);
    if (vk == 0 || vk > 255) return;
    UINT plain = vk == VK_LSHIFT || vk == VK_RSHIFT ? VK_SHIFT : vk == VK_LCONTROL || vk == VK_RCONTROL ? VK_CONTROL
               : vk == VK_LMENU || vk == VK_RMENU ? VK_MENU : vk;
    int was = (g_keys[vk] & 0x80) != 0;
    if (down && !was && plain == VK_CAPITAL) g_keys[vk] ^= 1;
    g_keys[vk] = (g_keys[vk] & 1) | (down ? 0x80 : 0);
    g_keys[plain] = (g_keys[plain] & 1) | (down ? 0x80 : 0);
    GUITHREADINFO gi = { sizeof gi };
    HWND w = GetGUIThreadInfo(g_game_tid, &gi) ? (gi.hwndFocus ? gi.hwndFocus : gi.hwndActive) : NULL;
    if (!w) w = game_window();
    LPARAM l = 1 | (LPARAM)(sc & 0xFF) << 16 | (sc & 0xFF00 ? 1 << 24 : 0) | (was ? 1 << 30 : 0) | (down ? 0 : (LPARAM)0x80000000);
    if (w) PostMessageA(w, down ? WM_KEYDOWN : WM_KEYUP, plain, l);
}
static DWORD WINAPI input_thread(LPVOID unused) {
    (void)unused;
    if (!SetThreadDesktop(g_desk)) fprintf(stderr, "[input] no desktop (%lu)\n", GetLastError());
    int launched = 0, pressed = 0;
    for (;;) {
        WaitForSingleObject(g_in_ev, launched ? INFINITE : 50);
        /* The game's launcher (dialog with the player's name, 1003, and the
         * video driver, 1004) offers what our window does not need: Play!. */
        if (!launched) {
            windows_t l = windows();
            for (int i = 0; i < l.n; i++)
                if (GetDlgItem(l.w[i], 1003) && GetDlgItem(l.w[i], 1004)) {
                    if (!PostMessageA(l.w[i], WM_COMMAND, IDOK, (LPARAM)GetDlgItem(l.w[i], IDOK)) && !pressed)
                        fprintf(stderr, "[input] the launcher cannot be pressed (%lu)\n", GetLastError());
                    pressed = 1;
                    Sleep(100);          /* again until it goes: one posted while it is being made is lost */
                }
            launched = pressed && game_window() != NULL;
        }
        for (;;) {
            EnterCriticalSection(&g_in_cs);
            int have = g_in_r != g_in_w;
            input_t e = { 0 };
            if (have) e = g_in[g_in_r++ % 256];
            LeaveCriticalSection(&g_in_cs);
            if (!have) break;
            if (e.what == 'm') send_mouse(e.a, e.b, e.c);
            else if (e.what == 'k') send_key(e.a, e.b);
            else if (e.what == 'q') PostMessageA(game_window(), WM_CLOSE, 0, 0);
        }
    }
}

/* The presenter's hooks, on the main thread. */
static int title_frame(present_frame* f) {
    static uint32_t* buf;
    static int w = 640, h = 480;
    static unsigned seq;
    if (!buf) buf = (uint32_t*)calloc(640 * 480, 4);       /* black until the game draws */
    EnterCriticalSection(&g_frame_cs);
    if (g_frame && seq != g_frame_seq) {
        if (w != g_frame_w || h != g_frame_h) {
            free(buf);
            w = g_frame_w, h = g_frame_h;
            buf = (uint32_t*)malloc((size_t)w * h * 4);
        }
        if (buf) memcpy(buf, g_frame, (size_t)w * h * 4);
        seq = g_frame_seq;
    }
    LeaveCriticalSection(&g_frame_cs);
    present_frame out = { buf, w, h, 32, w * 4, NULL, 0, 0 };
    *f = out;
    return buf != NULL;
}
static void title_key(int sc, int down) { input('k', sc, down, 0); }
static void title_mouse(int x, int y, int buttons) { input('m', x, y, buttons); }

/* This program's sound, as Windows mixes it: mute, and the level now (0..1; -1
 * unknown), which tells a test run whether anything is heard. */
static float session_sound(int set_mute, int on) {
    static const GUID enum_c = { 0xBCDE0395, 0xE52F, 0x467C, { 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E } };
    static const GUID enum_i = { 0xA95664D2, 0x9614, 0x4F35, { 0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6 } };
    static const GUID mgr_i = { 0xBFA971F1, 0x4D5E, 0x40BB, { 0x93, 0x5E, 0x96, 0x70, 0x39, 0xBF, 0xBE, 0xE4 } };
    static const GUID meter_i = { 0xC02216F6, 0x8C67, 0x4B5B, { 0x9D, 0x00, 0xD0, 0x08, 0xE7, 0x3E, 0x00, 0x64 } };
    IMMDeviceEnumerator* en = NULL;
    IMMDevice* dev = NULL;
    IAudioSessionManager* mgr = NULL;
    float peak = -1;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (SUCCEEDED(CoCreateInstance(&enum_c, NULL, CLSCTX_ALL, &enum_i, (void**)&en)) &&
        SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eRender, eConsole, &dev)) &&
        SUCCEEDED(IMMDevice_Activate(dev, &mgr_i, CLSCTX_ALL, NULL, (void**)&mgr))) {
        ISimpleAudioVolume* v = NULL;
        IAudioSessionControl* c = NULL;
        IAudioMeterInformation* m = NULL;
        if (set_mute && SUCCEEDED(IAudioSessionManager_GetSimpleAudioVolume(mgr, NULL, 0, &v))) {
            BOOL was = -1, now = -1;
            ISimpleAudioVolume_GetMute(v, &was);
            ISimpleAudioVolume_SetMute(v, on, NULL);
            ISimpleAudioVolume_GetMute(v, &now);
            if (g_sound_log) printf("[sound] muted in Windows: was %d, now %d\n", was, now);
            ISimpleAudioVolume_Release(v);
        }
        if (SUCCEEDED(IAudioSessionManager_GetAudioSessionControl(mgr, NULL, 0, &c))) {
            if (SUCCEEDED(IAudioSessionControl_QueryInterface(c, &meter_i, (void**)&m))) {
                IAudioMeterInformation_GetPeakValue(m, &peak);
                IAudioMeterInformation_Release(m);
            }
            IAudioSessionControl_Release(c);
        }
    }
    if (mgr) IAudioSessionManager_Release(mgr);
    if (dev) IMMDevice_Release(dev);
    if (en) IMMDeviceEnumerator_Release(en);
    return peak;
}
static volatile LONG g_toggle;           /* --f11: on the window's own thread */
static void title_tick(void) { if (InterlockedExchange(&g_toggle, 0)) present_set_fullscreen(!g_present.fullscreen); }
static void title_mute(int on) { session_sound(1, on); }

/* --sound: the loudest moment of each second. */
static DWORD WINAPI sound_thread(LPVOID unused) {
    (void)unused;
    for (int s = 1;; s++) {
        float top = -1;
        for (int i = 0; i < 20; i++) { float v = session_sound(0, 0); if (v > top) top = v; Sleep(50); }
        printf("[sound] %d s: %.3f, %ld frames\n", s, top, g_presents);
    }
}

/* F10's language entries. The switch is a restart: main ends with SWITCH_CODE
 * and the launcher starts the other program. */
#define SWITCH_CODE 88
static volatile LONG g_switch;
static int other_there(void) {
    char p[MAX_PATH];
    _snprintf(p, sizeof p - 1, "%s\\tlj%s.exe", g_host_dir, LANG[0] == 'p' ? "" : "-pl");
    p[sizeof p - 1] = 0;
    return GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES;
}
static void title_menu(void* m) {
    int pl = LANG[0] == 'p', other = other_there() ? 0 : MF_GRAYED;
    AppendMenuA((HMENU)m, MF_STRING | (pl ? other : MF_CHECKED), 1, "&English");
    AppendMenuA((HMENU)m, MF_STRING | (pl ? MF_CHECKED : other), 2, "&Polski");
}
static void title_command(int id) {
    int pl = LANG[0] == 'p';
    if (id != (pl ? 1 : 2)) return;
    if (!g_headless && MessageBoxA(GetActiveWindow(),
            pl ? "Switch to English? The game starts again, and anything not saved is lost."
               : "Switch to Polish? The game starts again, and anything not saved is lost.",
            "The Longest Journey", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    g_switch = 1;
    present_close();
}

present_hooks present_title = {
    .name = "The Longest Journey", .ini = "tlj_recomp.ini", .section = "display",
    .shape_w = 4, .shape_h = 3,
    .frame = title_frame, .key = title_key, .mouse = title_mouse, .mute = title_mute, .tick = title_tick,
    .menu = title_menu, .command = title_command,
};

static void shot(int i) {
    windows_t l = windows();
    printf("[shot] %lu s: %d windows, %ld frames presented, in sub_%08X (%s), last native call %s, sound %.3f\n", g_ev[i].s, l.n,
           g_presents, g_cur_func, module_of(g_cur_func), g_cur_import ? g_cur_import : "none", session_sound(0, 0));
    for (int k = 0; k < l.n; k++) {
        describe(l.w[k], "   ");
        EnumChildWindows(l.w[k], describe_child, 0);
    }
    EnterCriticalSection(&g_frame_cs);
    if (g_frame) {
        char file[MAX_PATH + 16];
        _snprintf(file, sizeof file - 1, "%s.frame.bmp", g_ev[i].file);
        file[sizeof file - 1] = 0;
        save_bmp(file, g_frame_w, g_frame_h, g_frame, g_frame_w * 4);
    }
    LeaveCriticalSection(&g_frame_cs);
    if (!g_classic) {                    /* what the presenter puts in its window, at the window's size */
        static char file[MAX_PATH + 16];
        _snprintf(file, sizeof file - 1, "%s.window.bmp", g_ev[i].file);
        present_d3d_shot(file);
    }
}

static DWORD WINAPI events(LPVOID unused) {
    (void)unused;
    if (g_desk) SetThreadDesktop(g_desk);
    DWORD t0 = GetTickCount();
    for (int i = 0; i < g_nev; i++) {
        event_t* e = &g_ev[i];
        DWORD at = e->s * 1000, now = GetTickCount() - t0;
        if (at > now) Sleep(at - now);
        if (e->what == 's') { shot(i); continue; }
        if (e->what == 'f') { g_toggle = 1; continue; }
        if (e->what == 'l') { printf("[event] %lu s: switch the language\n", e->s); title_command(LANG[0] == 'p' ? 1 : 2); continue; }
        if (e->what == 'x') { printf("[event] %lu s: close\n", e->s); present_close(); continue; }
        if (e->what == 'w') {            /* the mouse of a player looking around, 125 moves a second */
            for (DWORD t = GetTickCount(); GetTickCount() - t < (DWORD)e->a * 1000; Sleep(8)) {
                double p = (GetTickCount() - t) / 1000.0;
                input('m', 320 + (int)(300 * sin(p * 1.9)), 240 + (int)(220 * sin(p * 2.7)), 0);
            }
        } else if (e->what == 'c') {
            input('m', e->a, e->b, 0);
            Sleep(300);
            input('m', e->a, e->b, 1);
            Sleep(80);
            input('m', e->a, e->b, 0);
        } else {
            input('k', e->a, 1, 0);
            Sleep(80);
            input('k', e->a, 0, 0);
        }
        printf("[event] %lu s: %c %d %d\n", e->s, e->what, e->a, e->b);
    }
    return 0;
}

/* ---- start --------------------------------------------------------------- */

/* SizeOfImage from the file, 0 if it is no PE. */
static uint32_t image_size(const char* path) {
    IMAGE_DOS_HEADER dos;
    IMAGE_NT_HEADERS32 nt;
    FILE* f = fopen(path, "rb");
    int ok = f && fread(&dos, sizeof dos, 1, f) == 1 && dos.e_magic == IMAGE_DOS_SIGNATURE &&
             !fseek(f, dos.e_lfanew, SEEK_SET) && fread(&nt, sizeof nt, 1, f) == 1 && nt.Signature == IMAGE_NT_SIGNATURE;
    if (f) fclose(f);
    return ok ? nt.OptionalHeader.SizeOfImage : 0;
}

/* Started from Explorer or a shortcut: the console is this program's alone. */
static int own_console(void) {
    DWORD ids[2];
    return GetConsoleProcessList(ids, 2) == 1;
}

/* The first process: starts the program of the chosen language and, when it
 * ends with SWITCH_CODE, the other one. (The game cannot start it itself: it is
 * in its parent's job, which ends with it.) tlj.exe starts the language used
 * last, tlj-pl.exe always Polish; --lang wins, for that run. With a console of
 * its own it closes that and logs to tlj.log instead, and a failure is a message
 * box. Returns -1 in the program itself. */
static int launcher(const char* lang) {
    char n[16], v[8] = LANG;
    if (GetEnvironmentVariableA("TLJ_SWITCHES", n, sizeof n)) return -1;
    if (LANG[0] == 'e') present_ini_get("game", "language", "en", v, sizeof v);
    int pl = !strcmp(lang ? lang : v, "pl");
    HANDLE job = CreateJobObjectA(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim = { 0 };
    lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof lim);
    DWORD flags = CREATE_SUSPENDED;
    HANDLE log = INVALID_HANDLE_VALUE;
    char log_file[MAX_PATH];
    if (own_console()) {
        SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
        _snprintf(log_file, sizeof log_file - 1, "%s\\tlj.log", g_host_dir);
        log_file[sizeof log_file - 1] = 0;
        DeleteFileA(log_file);
        log = CreateFileA(log_file, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &sa, OPEN_ALWAYS, 0, NULL);
        if (log != INVALID_HANDLE_VALUE) {
            freopen(log_file, "a", stderr);
            FreeConsole();
            flags |= CREATE_NO_WINDOW;       /* a console nobody sees, for it and what it starts */
        }
    }
    for (int switches = 0;; switches++, pl ^= 1) {
        char exe[MAX_PATH];
        STARTUPINFOA si = { sizeof si };
        PROCESS_INFORMATION pi;
        DWORD code = 1;
        if (log != INVALID_HANDLE_VALUE) {
            si.dwFlags = STARTF_USESTDHANDLES;
            si.hStdOutput = si.hStdError = log;
        }
        _snprintf(exe, sizeof exe - 1, "%s\\tlj%s.exe", g_host_dir, pl ? "-pl" : "");
        exe[sizeof exe - 1] = 0;
        if (GetFileAttributesA(exe) == INVALID_FILE_ATTRIBUTES && !switches && !lang) {
            fprintf(stderr, "%s is not built: starting in " LANG "\n", exe);
            pl = LANG[0] == 'p';
            GetModuleFileNameA(NULL, exe, sizeof exe);
        }
        if (switches) present_ini_set("game", "language", pl ? "pl" : "en");
        _snprintf(n, sizeof n, "%d", switches);
        SetEnvironmentVariableA("TLJ_SWITCHES", n);
        /* The command line has to name the program too: --headless starts what it names. */
        static char cmd[32768];
        const char* rest = GetCommandLineA();
        if (*rest == '"') { rest = strchr(rest + 1, '"'); rest = rest ? rest + 1 : ""; }
        else rest += strcspn(rest, " \t");
        _snprintf(cmd, sizeof cmd - 1, "\"%s\"%s", exe, rest);
        if (!CreateProcessA(exe, cmd, NULL, NULL, TRUE, flags, NULL, NULL, &si, &pi)) {
            fprintf(stderr, "cannot start %s (%lu)\n", exe, GetLastError());
            return 1;
        }
        AssignProcessToJobObject(job, pi.hProcess);
        ResumeThread(pi.hThread);
        WaitForSingleObject(pi.hProcess, INFINITE);
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        if (code == SWITCH_CODE) continue;
        if (code && log != INVALID_HANDLE_VALUE) {
            char text[MAX_PATH + 128];
            _snprintf(text, sizeof text - 1, "The game stopped with an error (code %lu).\n\nThe log is in %s", code, log_file);
            text[sizeof text - 1] = 0;
            MessageBoxA(NULL, text, "The Longest Journey", MB_ICONERROR);
        }
        return (int)code;
    }
}

static void usage(void) {
    printf("usage: tlj [--dry-run | --attach | --run] [--game DIR | --test] [--rebased DIR] [--watchdog S]\n"
           "           [--classic] [--headless] [--shot S FILE.bmp] [--click S X Y] [--key S SCANCODE] [--f11 S] [--close S] [--switch S] [--wander S SECONDS] [--profile S N [--slow]] [--sound] [--record PREFIX]\n"
           "           [--lang en|pl] [--fullscreen | --windowed] [--scale sharp|smooth|crt|nearest|integer] [--look natural|vivid]\n"
           "           [--native-trace] [--callbacks] [-- GAME ARGS...]\n"
           "From tlj-recomp\\, DIR defaults to " GAME_DIR " and " IMAGE_DIR ".\n"
           "Events after --switch S happen in the other language, timed from its start. The default is --dry-run\n"
           "in a terminal, and --run when started from Explorer.\n");
    recomp_trace_help();
}

static DWORD game_main(void) {
    native32_init();
    native32_set_command_line(g_guest_cmdline);
    AddVectoredExceptionHandler(0, crash);
    SetUnhandledExceptionFilter(crash_unhandled);
    printf("The Longest Journey recomp host (" LANG ")\n  %u lifted functions\n  game %s\n  images %s\n",
           recomp_dispatch_count, g_game_dir, g_image_dir);

    SetDllDirectoryA(g_game_dir);   /* mfc42, msvcp60, binkw32... are the game's own copies */
    if (!native32_modules_map(g_image_dir, g_game_dir, g_modules, NMODULES)) return 1;
    for (int i = 0; i < NMODULES; i++)
        printf("  mapped %-14s 0x%08X-0x%08X\n", g_modules[i].name, g_modules[i].base,
               g_modules[i].base + nt_of(g_modules[i].base)->OptionalHeader.SizeOfImage);
    private_registry();              /* before binding: it redirects the Reg* imports */
    if (!g_classic) {
        native32_dd_windowed();
        native32_on_present_take(take_present);
        SetWindowsHookExA(WH_GETMESSAGE, on_message, NULL, GetCurrentThreadId());
    }
    g_never = CreateEventA(NULL, TRUE, FALSE, NULL);
    native32_replace(0x10403297u, still_playing);
    native32_replace(0x00401A82u, idle);
    int missing = native32_modules_bind(g_shims, (int)(sizeof g_shims / sizeof g_shims[0]));
    printf("  binder: %d unresolved\n", missing);
    int bad = 0;
    if (!patch_mfc()) { fprintf(stderr, "MFC42's imports are not as expected\n"); bad++; }
    for (int i = 0; i < NMODULES; i++) bad += check_imports(g_modules[i].base);
    list_native();

    uint32_t entry = EXE_BASE + nt_of(EXE_BASE)->OptionalHeader.AddressOfEntryPoint;
    if (!recomp_lookup(entry)) { fprintf(stderr, "the entry point 0x%08X is not lifted\n", entry); bad++; }
    if (missing || bad) { printf("\nFAILED: %d unresolved, %d bad\n", missing, bad); return 1; }
    if (g_mode == DRY_RUN) {
        printf("\ndry run OK: every import connected; --run would enter 0x%08X\n", entry);
        return 0;
    }
    if (!SetCurrentDirectoryA(g_game_dir)) { fprintf(stderr, "cannot enter %s\n", g_game_dir); return 1; }
    if (g_watchdog_s) CloseHandle(CreateThread(NULL, 0, watchdog, NULL, 0, NULL));
    if (!native32_attach_imports(EXE_BASE)) { fprintf(stderr, "an engine DLL refused to start\n"); return 1; }
    if (g_mode == ATTACH) {
        for (int i = 1; i < NMODULES; i++)
            if (!g_modules[i].attached) { printf("\nFAILED: %s was not attached\n", g_modules[i].name); return 1; }
        printf("\nattach OK: the engine DLLs' DllMain ran\n");
        return 0;
    }
    if (g_prof_n) CloseHandle(CreateThread(NULL, 0, profile, NULL, 0, NULL));
    if (g_sound_log) CloseHandle(CreateThread(NULL, 0, sound_thread, NULL, 0, NULL));
    if (g_nev) CloseHandle(CreateThread(NULL, 0, events, NULL, 0, NULL));
    printf("  entering 0x%08X\n\n", entry);
    native32_call_guest(entry, 0, NULL);
    printf("\nentry returned eax=%08X\n", g_eax);
    return (DWORD)g_eax;
}

static DWORD WINAPI game_thread(LPVOID unused) {
    (void)unused;
    g_game_tid = GetCurrentThreadId();
    if (g_desk && !SetThreadDesktop(g_desk)) { fprintf(stderr, "no private desktop (%lu)\n", GetLastError()); return 1; }
    DWORD code = game_main();
    if (g_desk) present_close();
    return code;
}

int main(int argc, char** argv) {
    const char *game = NULL, *rebased = NULL, *lang = NULL;
    int test = 0, part = 0, now = 0;               /* --switch: which events are this run's */
    int keep = -1;
    { char v[16]; if (GetEnvironmentVariableA("TLJ_SWITCHES", v, sizeof v)) now = atoi(v); }
    setvbuf(stderr, NULL, _IONBF, 0);
    setvbuf(stdout, NULL, _IONBF, 0);
    GetModuleFileNameA(NULL, g_host_dir, MAX_PATH);
    { char* s = strrchr(g_host_dir, '\\'); if (s) *s = 0; }
    char rest[2048] = "";
    if (argc == 1 && (own_console() || GetEnvironmentVariableA("TLJ_SWITCHES", NULL, 0))) g_mode = RUN;   /* a double-click */
    present_load_settings();             /* the ini beside the program; the command line wins */
    for (int i = 1; i < argc; i++) {
        int n = recomp_trace_arg(argc, argv, i);
        if (n) { i += n - 1; continue; }
        if (strcmp(argv[i], "--") && present_arg(argc, argv, &i)) continue;   /* --fullscreen, --scale NAME... */
        if (!strcmp(argv[i], "--")) {
            while (++i < argc) {
                size_t at = strlen(rest);
                _snprintf(rest + at, sizeof rest - 1 - at, strpbrk(argv[i], " \t") ? " \"%s\"" : " %s", argv[i]);
            }
        }
        else if (!strcmp(argv[i], "--dry-run")) g_mode = DRY_RUN;
        else if (!strcmp(argv[i], "--attach")) g_mode = ATTACH;
        else if (!strcmp(argv[i], "--run")) g_mode = RUN;
        else if (!strcmp(argv[i], "--game") && i + 1 < argc) game = argv[++i];
        else if (!strcmp(argv[i], "--test")) test = 1;
        else if (!strcmp(argv[i], "--rebased") && i + 1 < argc) rebased = argv[++i];
        else if (!strcmp(argv[i], "--watchdog") && i + 1 < argc) g_watchdog_s = strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--headless")) g_headless = 1;
        else if (!strcmp(argv[i], "--classic")) g_classic = 1;
        else if (!strcmp(argv[i], "--sound")) g_sound_log = 1;
        else if (!strcmp(argv[i], "--slow")) g_prof_slow = 1;
        else if (!strcmp(argv[i], "--record") && i + 1 < argc) GetFullPathNameA(argv[++i], MAX_PATH, g_record, NULL);
        else if (!strcmp(argv[i], "--profile") && i + 2 < argc) {
            g_prof_at = strtoul(argv[++i], NULL, 0);
            g_prof_n = strtoul(argv[++i], NULL, 0);
        }
        else if (!strcmp(argv[i], "--shot") && i + 2 < argc && g_nev < 64) {
            g_ev[g_nev].what = 's';
            g_ev[g_nev].s = strtoul(argv[++i], NULL, 0);
            GetFullPathNameA(argv[++i], MAX_PATH, g_ev[g_nev++].file, NULL);
        }
        else if (!strcmp(argv[i], "--click") && i + 3 < argc && g_nev < 64) {
            g_ev[g_nev].what = 'c';
            g_ev[g_nev].s = strtoul(argv[++i], NULL, 0);
            g_ev[g_nev].a = atoi(argv[++i]);
            g_ev[g_nev++].b = atoi(argv[++i]);
        }
        else if (!strcmp(argv[i], "--wander") && i + 2 < argc && g_nev < 64) {
            g_ev[g_nev].what = 'w';
            g_ev[g_nev].s = strtoul(argv[++i], NULL, 0);
            g_ev[g_nev++].a = atoi(argv[++i]);
        }
        else if ((!strcmp(argv[i], "--close") || !strcmp(argv[i], "--f11")) && i + 1 < argc && g_nev < 64) {
            g_ev[g_nev].what = argv[i][2] == 'f' ? 'f' : 'x';
            g_ev[g_nev++].s = strtoul(argv[++i], NULL, 0);
        }
        else if (!strcmp(argv[i], "--key") && i + 2 < argc && g_nev < 64) {
            g_ev[g_nev].what = 'k';
            g_ev[g_nev].s = strtoul(argv[++i], NULL, 0);
            g_ev[g_nev++].a = (int)strtoul(argv[++i], NULL, 0);
        }
        else if (!strcmp(argv[i], "--switch") && i + 1 < argc && g_nev < 64) {
            g_ev[g_nev].what = 'l';
            g_ev[g_nev++].s = strtoul(argv[++i], NULL, 0);
            if (part < now) g_nev = 0;           /* what came before was an earlier run's */
            else if (part == now) keep = g_nev;  /* what comes after is a later one's */
            part++;
        }
        else if (!strcmp(argv[i], "--lang") && i + 1 < argc && (!strcmp(argv[i + 1], "en") || !strcmp(argv[i + 1], "pl"))) lang = argv[++i];
        else if (!strcmp(argv[i], "--native-trace")) native32_trace_native = 1;
        else if (!strcmp(argv[i], "--callbacks")) native32_trace_callbacks = 1;
        else { usage(); return strcmp(argv[i], "--help") != 0; }
    }
    if (keep >= 0) g_nev = keep;
    if (g_mode == RUN) {
        int code = launcher(lang);
        if (code != -1) return code;
    }
    if (g_headless && g_classic) {     /* a test run must not change the user's screens */
        fprintf(stderr, "--headless runs in a window only\n");
        return 1;
    }
    if (g_headless) {
        int code = native32_headless();
        if (code != -1) return code;
        if (!GetEnvironmentVariableA("NATIVE32_HEADLESS", NULL, 0)) { fprintf(stderr, "no hidden desktop\n"); return 1; }
    }
    char p[MAX_PATH];
    _snprintf(p, sizeof p - 1, "%s\\..\\%s", g_host_dir, test ? TEST_DIR : GAME_DIR);        /* tlj-recomp\, beside build\ */
    p[sizeof p - 1] = 0;
    GetFullPathNameA(game ? game : p, MAX_PATH, g_game_dir, NULL);
    _snprintf(p, sizeof p - 1, "%s\\..\\" IMAGE_DIR, g_host_dir);
    p[sizeof p - 1] = 0;
    GetFullPathNameA(rebased ? rebased : p, MAX_PATH, g_image_dir, NULL);
    _snprintf(g_guest_cmdline, sizeof g_guest_cmdline - 1, "\"%s\\%s\"%s", g_game_dir, EXE_NAME, rest);

    /* Every module's span reserved before the process's own loader runs. The
     * DLLs too: Windows can put a native DLL linked at 0x10000000 there first
     * (binkw32 and smackw32 are). One range each, starting at the base: the
     * image loader only commits into a reservation that is exactly its own. */
    char exe[MAX_PATH] = "";
    for (int i = 0; i < NMODULES; i++) {
        _snprintf(p, sizeof p - 1, "%s\\%s", g_image_dir, g_modules[i].name);
        p[sizeof p - 1] = 0;
        uint32_t size = image_size(p);
        if (!size) { fprintf(stderr, "%s: missing or no PE; run tools\\rebase.py\n", p); return 1; }
        if (i) native32_hold_range(g_modules[i].base, size);
        else strcpy_s(exe, sizeof exe, p);
    }
    if (!native32_hold_image(exe, EXE_BASE))
        fprintf(stderr, "warning: could not reserve the game's address ranges; running without\n");
    /* The lifted code runs on a thread with a large stack: the host links a
     * small /STACK, so that its first stack fits below 0x00400000. */
    InitializeCriticalSection(&g_frame_cs);
    InitializeCriticalSection(&g_in_cs);
    if (g_mode == RUN && !g_classic) {
        char name[64];
        _snprintf(name, sizeof name, "tlj-%lu", GetCurrentProcessId());
        g_desk = CreateDesktopA(name, NULL, NULL, 0, GENERIC_ALL, NULL);
        if (!g_desk) { fprintf(stderr, "cannot make the game's desktop (%lu)\n", GetLastError()); return 1; }
        g_in_ev = CreateEventA(NULL, FALSE, FALSE, NULL);
        CloseHandle(CreateThread(NULL, 0, input_thread, NULL, 0, NULL));
        printf("window: %s scaling, %s color, %s\n", present_scale_name(g_present.scale),
               g_present.look ? "vivid" : "natural", g_present.fullscreen ? "fullscreen" : "windowed");
    }
        timeBeginPeriod(1);              /* the loaders' and still_playing's 1 ms waits are 1 ms, not 15 */
    HANDLE t = CreateThread(NULL, 64u << 20, game_thread, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (!t) { fprintf(stderr, "cannot start the game thread (%lu)\n", GetLastError()); return 1; }
    DWORD code = 1;
    if (g_desk) {
        /* Windows remembers a program's mute from its last run: say it either way. A
         * test on the hidden desktop is always silent on the user's speakers. */
        if (g_headless) g_present.muted = 1;
        session_sound(1, g_present.muted);
        present_run();                   /* until the window is closed or the game ends */
        input('q', 0, 0, 0);
        if (WaitForSingleObject(t, 2000) != WAIT_OBJECT_0) {     /* it asks "are you sure?", unseen */
            fflush(NULL);
            TerminateProcess(GetCurrentProcess(), g_switch ? SWITCH_CODE : 0);
        }
    }
    WaitForSingleObject(t, INFINITE);
    GetExitCodeThread(t, &code);
    if (g_switch) code = SWITCH_CODE;
    TerminateProcess(GetCurrentProcess(), code);   /* no DLL teardown: it can deadlock (Dungeon Siege, docs/plan.md) */
    return (int)code;
}
