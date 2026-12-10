/* Harry Potter and the Prisoner of Azkaban Revived: the port's d3d8.dll.

   System\hppoa.exe (Unreal Engine 2, KnowWonder 2004) and System\D3DDrv.dll import d3d8.dll, so Windows loads this
   DLL from the System folder before the game's code runs. It
   - is the game's Direct3D 8, made with Direct3D 9 (d3d8to9.c), in a borderless full screen at the monitor's size
     (display.c);
   - is WinDrv's DirectInput 8 (dinput8.c): Windows' own records the game in the registry;
   - keeps every file the game writes in the game folder: the engine's user folder (appUserDir: its ini files, log,
     saves) would be Documents\<the game's title>; here it is System, as in the other Unreal games;
   - writes the engine's settings before it reads them (config.c): resolution, renderer options, the language;
   - keeps any registry key the game writes in registry.ini (registry.c);
   - patches the engine for wide screens (engine.c), finds the logo movie for any screen width (my_BinkOpen) and
     puts the game's brightness on its picture, not on the desktop (my_SetDeviceGammaRamp);
   - with HP3_TEST_BACKGROUND / HP3_TEST_MUTE / HP3_INPUT runs the game for tests on a PC someone is using (test.c).
   Nothing is written outside the game folder. */
#include "port.h"
#include <shlwapi.h>
#include "log.h"
#include <psapi.h>
#include <shlobj.h>
#include <mmsystem.h>
#include <stdlib.h>
#include <stdio.h>
#include <intrin.h>

char g_game[MAX_PATH];
char g_system[MAX_PATH];
char g_ini[MAX_PATH];

int ini_int(const char *section, const char *key, int def)
{
    return GetPrivateProfileIntA(section, key, def, g_ini);
}

BOOL env_on(const char *name)
{
    char v[8];
    return GetEnvironmentVariableA(name, v, sizeof v) && v[0] && v[0] != '0';
}

BOOL hook_iat(HMODULE mod, const char *dll, const char *fn, void *repl, void **orig)
{
    BYTE *base = (BYTE *)mod;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return FALSE;
    BOOL done = FALSE;
    for (IMAGE_IMPORT_DESCRIPTOR *d = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir.VirtualAddress); d->Name; d++) {
        if (lstrcmpiA((char *)base + d->Name, dll) || !d->OriginalFirstThunk) continue;
        IMAGE_THUNK_DATA *names = (IMAGE_THUNK_DATA *)(base + d->OriginalFirstThunk);
        IMAGE_THUNK_DATA *addrs = (IMAGE_THUNK_DATA *)(base + d->FirstThunk);
        for (; names->u1.AddressOfData; names++, addrs++) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            IMAGE_IMPORT_BY_NAME *ibn = (IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData);
            if (lstrcmpA((char *)ibn->Name, fn)) continue;
            DWORD old;
            VirtualProtect(&addrs->u1.Function, sizeof(void *), PAGE_READWRITE, &old);
            if (orig && !done) *orig = (void *)addrs->u1.Function;
            addrs->u1.Function = (ULONG_PTR)repl;
            VirtualProtect(&addrs->u1.Function, sizeof(void *), old, &old);
            done = TRUE;
        }
    }
    return done;
}

/* ---- d3d8.dll ---- */

static HMODULE g_sys_d3d8;

static FARPROC sys_d3d8(const char *name)
{
    if (!g_sys_d3d8) {
        char path[MAX_PATH];
        GetSystemDirectoryA(path, MAX_PATH);
        lstrcatA(path, "\\d3d8.dll");
        g_sys_d3d8 = LoadLibraryA(path);
        if (!g_sys_d3d8) log_line("cannot load %s", path);
    }
    return g_sys_d3d8 ? GetProcAddress(g_sys_d3d8, name) : NULL;
}

/* hppoa.exe's video card check (FUN_10909060) and D3DDrv's CreateDirect3D */
void *WINAPI Direct3DCreate8(UINT sdk)
{
    char renderer[16];
    GetPrivateProfileStringA("display", "renderer", "d3d9", renderer, sizeof renderer, g_ini);
    if (lstrcmpiA(renderer, "system")) {
        void *d3d = d3d8_create();
        log_debug("Direct3DCreate8(%u) = %p (Direct3D 9)", sdk, d3d);
        return d3d;
    }
    void *(WINAPI *f)(UINT) = (void *)sys_d3d8("Direct3DCreate8");     /* [display] renderer=system: Windows' own */
    void *d3d = f ? f(sdk) : NULL;
    log_line("Direct3DCreate8(%u) = %p (system)", sdk, d3d);
    return d3d;
}

/* The other exports of d3d8.dll (D3DDrv's statically linked D3DX8 calls none of them). */
void DebugSetMute(DWORD mute) { }
HRESULT WINAPI ValidateVertexShader(const DWORD *code, const DWORD *decl, const void *caps, BOOL errors, char **text)
{
    if (text) *text = NULL;
    return S_OK;
}
HRESULT WINAPI ValidatePixelShader(const DWORD *code, const void *caps, BOOL errors, char **text)
{
    if (text) *text = NULL;
    return S_OK;
}

/* ---- files ---- */

/* Core's appUserDir asks shfolder.dll for CSIDL_PERSONAL and adds the game's title: Documents\Harry Potter e il
   Prigioniero di Azkaban\ with the ini files (hppoa.ini, User.ini), the log and the saves. Without an answer it uses
   appBaseDir, the System folder. */
static HRESULT WINAPI my_SHGetFolderPathW(HWND hwnd, int csidl, HANDLE token, DWORD flags, LPWSTR path)
{
    log_line("files: SHGetFolderPathW(%#x) refused: the engine's user folder is System", csidl);
    if (path) path[0] = 0;
    return E_FAIL;
}

/* ---- the cursor ---- */

static BOOL WINAPI my_GetCursorPos(POINT *p)
{
    if (!GetCursorPos(p)) return FALSE;
    display_cursor(p);
    return TRUE;
}

static BOOL WINAPI my_SetCursorPos(int x, int y)
{
    POINT p = { x, y };
    display_to_screen(&p);
    if (g_test_background) return TRUE;
    return SetCursorPos(p.x, p.y);
}

static BOOL WINAPI my_ClipCursor(const RECT *r)
{
    if (g_test_background) return TRUE;
    if (!r) return ClipCursor(NULL);
    /* WinDrv clips to its client rectangle in the game's coordinates: the window's real one instead */
    HWND w = display_window();
    RECT c;
    if (w && GetClientRect(w, &c)) {
        MapWindowPoints(w, NULL, (POINT *)&c, 2);
        return ClipCursor(&c);
    }
    return ClipCursor(r);
}

static BOOL WINAPI my_DestroyWindow(HWND w)
{
    display_closing(w);
    return DestroyWindow(w);
}

/* ---- modules of the game folder ---- */

static HMODULE g_hooked[128];
static int g_nhooked;
static CRITICAL_SECTION g_mod_lock;

static BOOL in_game_folder(HMODULE mod)
{
    char path[MAX_PATH];
    if (!GetModuleFileNameA(mod, path, MAX_PATH)) return FALSE;
    int n = lstrlenA(g_game);
    return !_strnicmp(path, g_game, n) && path[n] == '\\';
}

static void hook_new_modules(void);

static HMODULE WINAPI my_LoadLibraryA(LPCSTR name)
{
    HMODULE m = LoadLibraryA(name);
    if (m) hook_new_modules();
    else log_debug("LoadLibraryA(%s) failed: %lu", name, GetLastError());
    return m;
}

static HMODULE WINAPI my_LoadLibraryW(LPCWSTR name)
{
    HMODULE m = LoadLibraryW(name);
    if (m) hook_new_modules();
    return m;
}

static HMODULE WINAPI my_LoadLibraryExA(LPCSTR name, HANDLE file, DWORD flags)
{
    HMODULE m = LoadLibraryExA(name, file, flags);
    if (m && !(flags & (LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE))) hook_new_modules();
    return m;
}

static HMODULE WINAPI my_LoadLibraryExW(LPCWSTR name, HANDLE file, DWORD flags)
{
    HMODULE m = LoadLibraryExW(name, file, flags);
    if (m && !(flags & (LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE))) hook_new_modules();
    return m;
}

static FARPROC WINAPI my_GetProcAddress(HMODULE mod, LPCSTR name)
{
    FARPROC f = GetProcAddress(mod, name);
    if (!f || (UINT_PTR)name < 0x10000) return f;
    void *ours = registry_proc(name);
    if (!ours && !lstrcmpA(name, "SHGetFolderPathW")) ours = my_SHGetFolderPathW;
    if (!ours && !lstrcmpA(name, "Direct3DCreate8")) ours = Direct3DCreate8;
    if (!ours && !lstrcmpA(name, "DirectInput8Create")) ours = port_DirectInput8Create;
    if (!ours && !lstrcmpA(name, "LoadLibraryA")) ours = my_LoadLibraryA;
    if (!ours && !lstrcmpA(name, "LoadLibraryW")) ours = my_LoadLibraryW;
    log_trace("GetProcAddress %s%s", name, ours ? " (ours)" : "");
    return ours ? (FARPROC)ours : f;
}

/* who ends the game, for the log */
static void WINAPI my_ExitProcess(UINT code)
{
    log_line("ExitProcess(%u) called from %p", code, _ReturnAddress());
    log_close();
    ExitProcess(code);
}

/* The engine's movies (Bink). The logos come in one file for each screen width the game offered (..\Movies\
   wb_1024.bik is 1024x768): at another width the engine finds none and skips the logo. The largest that fits the
   game's screen instead. */
#define BINKFROMMEMORY 0x4000000
static void *(__stdcall *real_BinkOpen)(const char *name, DWORD flags);

static BOOL movie_variant(const char *name, char *out)
{
    const char *us = strrchr(name, '_'), *dot = strrchr(name, '.');
    if (!us || !dot || dot < us || lstrcmpiA(dot, ".bik")) return FALSE;
    for (const char *c = us + 1; c < dot; c++) if (*c < '0' || *c > '9') return FALSE;
    UINT gw, gh, want = atoi(us + 1), best = 0, smallest = 0;
    display_game_size(&gw, &gh);
    char pattern[MAX_PATH];
    if (us - name + 7 >= MAX_PATH) return FALSE;
    snprintf(pattern, sizeof pattern, "%.*s_*.bik", (int)(us - name), name);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    do {
        const char *u = strrchr(fd.cFileName, '_');
        UINT n = u ? atoi(u + 1) : 0;
        if (!n) continue;
        if (n <= want && (!gh || n * 3 / 4 <= gh) && n > best) best = n;
        if (!smallest || n < smallest) smallest = n;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    if (!best) best = smallest;
    if (!best) return FALSE;
    snprintf(out, MAX_PATH, "%.*s_%u.bik", (int)(us - name), name, best);
    return TRUE;
}

static void *__stdcall my_BinkOpen(const char *name, DWORD flags)
{
    void *b = real_BinkOpen(name, flags);
    if (flags & BINKFROMMEMORY) return b;                  /* the movies inside the packages */
    char alt[MAX_PATH];
    if (!b && name && movie_variant(name, alt)) {
        b = real_BinkOpen(alt, flags);
        log_line("movie: %s instead of %s: %s", alt, name, b ? "playing" : "failed too");
    } else log_line("movie: %s %s", name ? name : "(null)", b ? "playing" : "not found");
    return b;
}

/* The game's brightness: on its picture, never on the desktop (d3d8to9.c, gamma_set). */
static BOOL WINAPI my_SetDeviceGammaRamp(HDC dc, LPVOID ramp)
{
    if (ramp) gamma_set(ramp);
    return TRUE;
}

static void hook_module(HMODULE mod)
{
    registry_hook(mod);
    hook_iat(mod, "KERNEL32.dll", "LoadLibraryA", my_LoadLibraryA, NULL);
    hook_iat(mod, "KERNEL32.dll", "LoadLibraryW", my_LoadLibraryW, NULL);
    hook_iat(mod, "KERNEL32.dll", "LoadLibraryExA", my_LoadLibraryExA, NULL);
    hook_iat(mod, "KERNEL32.dll", "LoadLibraryExW", my_LoadLibraryExW, NULL);
    hook_iat(mod, "KERNEL32.dll", "GetProcAddress", my_GetProcAddress, NULL);
    hook_iat(mod, "KERNEL32.dll", "ExitProcess", my_ExitProcess, NULL);
    hook_iat(mod, "DINPUT8.dll", "DirectInput8Create", port_DirectInput8Create, NULL);
    hook_iat(mod, "USER32.dll", "GetCursorPos", my_GetCursorPos, NULL);
    hook_iat(mod, "USER32.dll", "SetCursorPos", my_SetCursorPos, NULL);
    hook_iat(mod, "USER32.dll", "ClipCursor", my_ClipCursor, NULL);
    hook_iat(mod, "USER32.dll", "DestroyWindow", my_DestroyWindow, NULL);
    hook_iat(mod, "GDI32.dll", "SetDeviceGammaRamp", my_SetDeviceGammaRamp, NULL);
    hook_iat(mod, "binkw32.dll", "_BinkOpen@8", my_BinkOpen, real_BinkOpen ? NULL : (void **)&real_BinkOpen);
    test_hook(mod);
}

/* Every module of the game folder not hooked yet (ours aside). */
static void hook_new_modules(void)
{
    HMODULE mods[512], self = NULL;
    DWORD need;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCSTR)hook_new_modules, &self);
    if (!EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &need)) return;
    EnterCriticalSection(&g_mod_lock);
    for (DWORD i = 0; i < need / sizeof *mods && i < ARRAYSIZE(mods); i++) {
        BOOL seen = mods[i] == self;
        for (int j = 0; j < g_nhooked && !seen; j++) seen = g_hooked[j] == mods[i];
        if (seen || !in_game_folder(mods[i]) || g_nhooked == ARRAYSIZE(g_hooked)) continue;
        g_hooked[g_nhooked++] = mods[i];
        char path[MAX_PATH];
        GetModuleFileNameA(mods[i], path, MAX_PATH);
        hook_module(mods[i]);
        engine_patch(mods[i], PathFindFileNameA(path));
        log_debug("hooked %s", path + lstrlenA(g_game) + 1);
    }
    LeaveCriticalSection(&g_mod_lock);
}

/* ---- start-up ---- */

static void init(void)
{
    /* the game folder: the parent of System */
    GetModuleFileNameA(NULL, g_system, MAX_PATH);
    *strrchr(g_system, '\\') = 0;
    lstrcpyA(g_game, g_system);
    char *last = strrchr(g_game, '\\');
    if (last) *last = 0;
    wsprintfA(g_ini, "%s\\HP3Revived.ini", g_game);

    g_log_level = ini_int("port", "log", 1);
    char env[16];
    if (GetEnvironmentVariableA("HP3_LOG_LEVEL", env, sizeof env)) g_log_level = atoi(env);
    if (g_log_level > 0) {
        char path[MAX_PATH];
        wsprintfA(path, "%s\\HP3Revived.log", g_game);
        log_open(path);
    }
    HMODULE exe = GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)((BYTE *)exe + ((IMAGE_DOS_HEADER *)exe)->e_lfanew);
    log_line("Harry Potter and the Prisoner of Azkaban Revived: game %s, exe time stamp %08lx", g_game,
             nt->FileHeader.TimeDateStamp);
    log_line("command line: %ls", GetCommandLineW());

    InitializeCriticalSection(&g_mod_lock);
    /* real pixels: the monitor's own size, and no scaling of the window by Windows */
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    timeBeginPeriod(1);
    registry_init();
    test_init();
    display_init();
    config_init();
    input_init();
    watchdog_init();
    hook_new_modules();
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        init();
    } else if (reason == DLL_PROCESS_DETACH) {
        log_line("exit");
        log_close();
    }
    return TRUE;
}
