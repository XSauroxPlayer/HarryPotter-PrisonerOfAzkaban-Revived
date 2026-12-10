/* Test runs on a PC someone is using (tools/run_test.ps1).

   HP3_TEST_BACKGROUND=1: the game's windows are never activated and stay behind the other windows, in a window
   ([display] mode=window); the person at the PC keeps the foreground, the keyboard and the mouse. The game is not
   told: activation messages saying it lost the focus are swallowed, and GetFocus / GetForegroundWindow answer its
   window (WinDrv reads the keys only while its window has the focus).
   HP3_TEST_MUTE=1: no sound, inside the process (Windows' volume mixer would remember a muted program in the
   registry): every buffer the process sends to Windows (IAudioRenderClient, which every API renders through) is
   marked silent.
   HP3_INPUT: events separated by spaces, run by a thread of ours from the moment the game's window exists:
     <seconds>:key:<name>[:<ms held>]   <seconds>:down:<name>   <seconds>:up:<name>   <seconds>:type:<text>
     <seconds>:mouse:<dx>,<dy>   (a movement, as from the mouse: DirectInput)
     <seconds>:click[:left|right|middle]   <seconds>:wheel:<delta>   (DirectInput: the captured mouse)
     <seconds>:move:<x>,<y>   <seconds>:at:<x>,<y>[,right]   (the cursor at x, y of the game's picture, then a click:
     WM_MOUSEMOVE and GetCursorPos give WinDrv the cursor's place, DirectInput the click)
     <seconds>:focus:off   <seconds>:focus:on   (as Alt+Tab away and back: the window's messages)
   names: esc enter space tab back up down left right shift ctrl alt f1..f12, a letter or a digit. Keys reach the
   engine as window messages (posted) and as the key states it polls (GetKeyState, GetAsyncKeyState). */
#include "port.h"
#include "log.h"
#include <objbase.h>
#include <mmsystem.h>
#include <stdio.h>
#include <stdlib.h>

BOOL g_test_background;
static BOOL g_mute;
static char g_input[8192];
static HWND g_game_wnd;
static volatile BYTE g_keys[256];
static volatile LONG g_focus_off;
static POINT g_cursor = { -1, -1 };     /* the test's cursor in the game's pixels; -1 = none */

/* ---- the windows ---- */

static WNDPROC g_procs[16];
static HWND g_wnds[16];
static int g_nwnds;

static LRESULT CALLBACK background_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    WNDPROC prev = NULL;
    for (int i = 0; i < g_nwnds; i++) if (g_wnds[i] == hwnd) prev = g_procs[i];
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (!g_focus_off && ((msg == WM_ACTIVATE && LOWORD(wp) == WA_INACTIVE) || (msg == WM_ACTIVATEAPP && !wp) ||
                         msg == WM_KILLFOCUS || (msg == WM_NCACTIVATE && !wp)))
        return msg == WM_NCACTIVATE;
    return prev ? CallWindowProcW(prev, hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

static HWND WINAPI my_CreateWindowExW(DWORD ex, LPCWSTR cls, LPCWSTR name, DWORD style, int x, int y, int w, int h,
                                      HWND parent, HMENU menu, HINSTANCE inst, LPVOID param)
{
    BOOL top = !(style & WS_CHILD);
    if (top) ex = (ex | WS_EX_NOACTIVATE) & ~WS_EX_TOPMOST;
    HWND hwnd = CreateWindowExW(ex, cls, name, style, x, y, w, h, parent, menu, inst, param);
    if (hwnd && top && g_nwnds < ARRAYSIZE(g_wnds)) {
        g_wnds[g_nwnds] = hwnd;
        g_procs[g_nwnds++] = (WNDPROC)SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)background_proc);
        SetWindowPos(hwnd, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
    log_line("test: window %p %ls \"%ls\" style %08lx ex %08lx %d,%d %dx%d parent %p", hwnd,
             HIWORD(cls) ? cls : L"#", name ? name : L"", style, ex, x, y, w, h, parent);
    return hwnd;
}

static BOOL WINAPI my_ShowWindow(HWND hwnd, int cmd)
{
    if (cmd != SW_HIDE && cmd != SW_MINIMIZE && cmd != SW_SHOWMINNOACTIVE && cmd != SW_SHOWNA &&
        cmd != SW_SHOWNOACTIVATE)
        cmd = cmd == SW_SHOW ? SW_SHOWNA : SW_SHOWNOACTIVATE;
    return ShowWindow(hwnd, cmd);
}

/* The game's dialogs would come up in front of the person using the PC (the engine's error window is one): a modal
   one is the end of the run (logged, the process ends); a modeless one stays behind the other windows, never
   activated. Message boxes: my_MessageBoxW below. */
static void end_on_box(const char *kind, const char *text)
{
    log_line("test: the game shows %s: %s; the run ends here", kind, text);
    TerminateProcess(GetCurrentProcess(), 0xE0);
}

static INT_PTR WINAPI my_DialogBoxParamW(HINSTANCE inst, LPCWSTR tmpl, HWND parent, DLGPROC proc, LPARAM lp)
{
    char t[64];
    wsprintfA(t, "template %p", tmpl);
    end_on_box("a dialog", t);
    return IDCANCEL;
}

static INT_PTR WINAPI my_DialogBoxParamA(HINSTANCE inst, LPCSTR tmpl, HWND parent, DLGPROC proc, LPARAM lp)
{
    return my_DialogBoxParamW(inst, (LPCWSTR)tmpl, parent, proc, lp);
}

static HWND behind(HWND d, const char *how)
{
    if (!d) return d;
    SetWindowLongW(d, GWL_EXSTYLE, (GetWindowLongW(d, GWL_EXSTYLE) | WS_EX_NOACTIVATE) & ~WS_EX_TOPMOST);
    SetWindowPos(d, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    char t[256] = "";
    GetWindowTextA(d, t, sizeof t);
    log_line("test: the game made a dialog (%s) \"%s\": kept behind", how, t);
    return d;
}

static HWND WINAPI my_CreateDialogParamW(HINSTANCE inst, LPCWSTR tmpl, HWND parent, DLGPROC proc, LPARAM lp)
{
    return behind(CreateDialogParamW(inst, tmpl, parent, proc, lp), "W");
}

static HWND WINAPI my_CreateDialogParamA(HINSTANCE inst, LPCSTR tmpl, HWND parent, DLGPROC proc, LPARAM lp)
{
    return behind(CreateDialogParamA(inst, tmpl, parent, proc, lp), "A");
}

static HWND WINAPI my_CreateDialogIndirectParamA(HINSTANCE inst, LPCDLGTEMPLATEA tmpl, HWND parent, DLGPROC proc, LPARAM lp)
{
    return behind(CreateDialogIndirectParamA(inst, tmpl, parent, proc, lp), "indirect");
}

static BOOL WINAPI my_SetWindowPos(HWND hwnd, HWND after, int x, int y, int w, int h, UINT flags)
{
    return SetWindowPos(hwnd, after, x, y, w, h, flags | SWP_NOACTIVATE | SWP_NOZORDER);
}

static BOOL WINAPI my_SetForegroundWindow(HWND hwnd) { return TRUE; }
static BOOL WINAPI my_BringWindowToTop(HWND hwnd) { return TRUE; }
static HWND WINAPI my_SetActiveWindow(HWND hwnd) { return hwnd; }
static HWND WINAPI my_SetFocus(HWND hwnd) { return g_game_wnd; }
static HWND WINAPI my_GetFocus(void) { return g_focus_off ? NULL : g_game_wnd ? g_game_wnd : GetFocus(); }
static HWND WINAPI my_GetForegroundWindow(void) { return g_focus_off ? GetDesktopWindow() : g_game_wnd ? g_game_wnd : GetForegroundWindow(); }
static HWND WINAPI my_GetActiveWindow(void) { return g_focus_off ? NULL : g_game_wnd ? g_game_wnd : GetActiveWindow(); }
static HWND WINAPI my_SetCapture(HWND hwnd) { return NULL; }
static SHORT WINAPI my_GetKeyState(int vk) { return vk >= 0 && vk < 256 && g_keys[vk] ? (SHORT)0x8000 : 0; }
static SHORT WINAPI my_GetAsyncKeyState(int vk) { return my_GetKeyState(vk); }
static BOOL WINAPI my_GetKeyboardState(PBYTE keys)
{
    for (int i = 0; i < 256; i++) keys[i] = g_keys[i] ? 0x80 : 0;
    return TRUE;
}

/* the game's message boxes would take the foreground: logged and answered */
static int WINAPI my_MessageBoxW(HWND hwnd, LPCWSTR text, LPCWSTR caption, UINT type)
{
    log_line("test: message box \"%ls\": \"%ls\" (answered OK/No)", caption ? caption : L"", text ? text : L"");
    return (type & 0xf) == MB_YESNO || (type & 0xf) == MB_YESNOCANCEL ? IDNO : IDOK;
}
static int WINAPI my_MessageBoxA(HWND hwnd, LPCSTR text, LPCSTR caption, UINT type)
{
    log_line("test: message box \"%s\": \"%s\" (answered OK/No)", caption ? caption : "", text ? text : "");
    return (type & 0xf) == MB_YESNO || (type & 0xf) == MB_YESNOCANCEL ? IDNO : IDOK;
}

/* The cursor as the game reads it: the test's, else far away from the game. */
BOOL test_cursor(POINT *p)
{
    if (!g_test_background) return FALSE;
    if (g_cursor.x < 0 || !g_game_wnd) {
        p->x = p->y = -10000;
        return TRUE;
    }
    POINT o = { 0, 0 };
    ClientToScreen(g_game_wnd, &o);
    p->x = o.x + g_cursor.x;
    p->y = o.y + g_cursor.y;
    return TRUE;
}

/* ---- the input thread ---- */

static void post_mouse_move(void)
{
    PostMessageW(g_game_wnd, WM_MOUSEMOVE, 0, MAKELPARAM(g_cursor.x, g_cursor.y));
}

static int key_code(const char *name)
{
    static const struct { const char *name; int vk; } keys[] = {
        { "left", VK_LEFT }, { "right", VK_RIGHT }, { "up", VK_UP }, { "down", VK_DOWN }, { "shift", VK_SHIFT },
        { "space", VK_SPACE }, { "enter", VK_RETURN }, { "esc", VK_ESCAPE }, { "tab", VK_TAB }, { "ctrl", VK_CONTROL },
        { "alt", VK_MENU }, { "back", VK_BACK },
    };
    for (int i = 0; i < ARRAYSIZE(keys); i++)
        if (!lstrcmpiA(name, keys[i].name)) return keys[i].vk;
    if ((name[0] == 'f' || name[0] == 'F') && atoi(name + 1) >= 1 && atoi(name + 1) <= 12) return VK_F1 + atoi(name + 1) - 1;
    if (name[0] && !name[1]) return (BYTE)(ULONG_PTR)CharUpperA((LPSTR)(ULONG_PTR)(BYTE)name[0]);
    return 0;
}

static void post_key(int vk, BOOL down)
{
    UINT sc = MapVirtualKeyA(vk, MAPVK_VK_TO_VSC);
    BOOL ext = vk == VK_LEFT || vk == VK_RIGHT || vk == VK_UP || vk == VK_DOWN;
    g_keys[vk] = (BYTE)down;
    LPARAM lp = 1 | (sc << 16) | (ext ? 1 << 24 : 0) | (!down ? 3u << 30 : 0);
    UINT msg = vk == VK_MENU ? (down ? WM_SYSKEYDOWN : WM_SYSKEYUP) : (down ? WM_KEYDOWN : WM_KEYUP);
    PostMessageW(g_game_wnd, msg, vk, lp);
    if (down && ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z') || vk == VK_SPACE || vk == VK_RETURN ||
                 vk == VK_BACK || vk == VK_ESCAPE))
        PostMessageW(g_game_wnd, WM_CHAR, vk >= 'A' && vk <= 'Z' ? vk + 32 : vk, lp);
}

static void press(int vk, int ms)
{
    post_key(vk, TRUE);
    Sleep(ms);
    post_key(vk, FALSE);
}

static DWORD WINAPI input_thread(void *arg)
{
    DWORD start = GetTickCount();
    char *ctx = NULL;
    for (char *ev = strtok_s(g_input, " ", &ctx); ev; ev = strtok_s(NULL, " ", &ctx)) {
        char kind[16] = "", what[64] = "";
        double at = 0;
        int ms = 120;
        if (sscanf(ev, "%lf:%15[a-z]:%63[^ ]", &at, kind, what) < 2) {
            log_line("test: bad input event '%s'", ev);
            continue;
        }
        DWORD due = start + (DWORD)(at * 1000);
        while ((LONG)(GetTickCount() - due) < 0) Sleep(10);
        if (!lstrcmpA(kind, "move") || !lstrcmpA(kind, "at")) {
            char button[16] = "";
            sscanf(what, "%ld,%ld,%15s", &g_cursor.x, &g_cursor.y, button);
            post_mouse_move();
            if (kind[0] == 'a') {
                BOOL right = !lstrcmpA(button, "right");
                Sleep(150);                                 /* WinDrv reads game clicks only from DirectInput */
                input_mouse_button(right, TRUE);
                Sleep(100);
                input_mouse_button(right, FALSE);
            }
            log_line("test: %s %ld,%ld %s", kind, g_cursor.x, g_cursor.y, button);
        } else if (!lstrcmpA(kind, "mouse")) {
            int dx = 0, dy = 0;
            sscanf(what, "%d,%d", &dx, &dy);
            /* in steps, as a hand moves it */
            for (int i = 0; i < 10; i++) {
                input_mouse_move(dx * (i + 1) / 10 - dx * i / 10, dy * (i + 1) / 10 - dy * i / 10);
                Sleep(16);
            }
            log_line("test: mouse %d,%d", dx, dy);
        } else if (!lstrcmpA(kind, "click")) {
            int b = !lstrcmpA(what, "right") ? 1 : !lstrcmpA(what, "middle") ? 2 : 0;
            static const int vks[3] = { VK_LBUTTON, VK_RBUTTON, VK_MBUTTON };
            g_keys[vks[b]] = 1;
            input_mouse_button(b, TRUE);
            Sleep(100);
            g_keys[vks[b]] = 0;
            input_mouse_button(b, FALSE);
            log_line("test: click %s", b == 1 ? "right" : b == 2 ? "middle" : "left");
        } else if (!lstrcmpA(kind, "wheel")) {
            input_mouse_wheel(atoi(what));
            log_line("test: wheel %s", what);
        } else if (!lstrcmpA(kind, "focus")) {
            HWND hwnd = g_game_wnd;
            if (!lstrcmpA(what, "off")) {
                g_focus_off = 1;
                PostMessageW(hwnd, WM_NCACTIVATE, FALSE, 0);
                PostMessageW(hwnd, WM_ACTIVATE, WA_INACTIVE, 0);
                PostMessageW(hwnd, WM_ACTIVATEAPP, FALSE, 0);
                PostMessageW(hwnd, WM_KILLFOCUS, 0, 0);
            } else {
                g_focus_off = 0;
                if (IsIconic(hwnd)) ShowWindowAsync(hwnd, SW_SHOWNOACTIVATE);   /* the click on the taskbar */
                PostMessageW(hwnd, WM_ACTIVATEAPP, TRUE, 0);
                PostMessageW(hwnd, WM_NCACTIVATE, TRUE, 0);
                PostMessageW(hwnd, WM_ACTIVATE, WA_ACTIVE, 0);
                PostMessageW(hwnd, WM_SETFOCUS, 0, 0);
            }
            log_line("test: focus %s", what);
        } else if (!lstrcmpA(kind, "key") || !lstrcmpA(kind, "down") || !lstrcmpA(kind, "up")) {
            char name[16] = "";
            sscanf(what, "%15[^:]:%d", name, &ms);
            int vk = key_code(name);
            if (!vk) {
                log_line("test: unknown key '%s'", name);
                continue;
            }
            if (kind[0] == 'k') press(vk, ms);
            else post_key(vk, kind[0] == 'd');
            log_line("test: %s %s", kind, what);
        } else if (!lstrcmpA(kind, "type")) {
            for (char *c = what; *c; c++) {
                char one[2] = { *c, 0 };
                int vk = key_code(one);
                if (vk) press(vk, 60);
                Sleep(60);
            }
            log_line("test: typed %s", what);
        } else log_line("test: unknown event '%s'", ev);
    }
    return 0;
}

void test_window(HWND w)
{
    if (g_game_wnd) return;
    g_game_wnd = w;
    if (g_input[0]) CloseHandle(CreateThread(NULL, 0, input_thread, NULL, 0, NULL));
}

/* ---- the sound ---- */

#define AUDCLNT_BUFFERFLAGS_SILENT 2   /* audioclient.h */
#define VCALL(obj, slot, type) ((type)(*(void ***)(obj))[slot])
enum { RENDER_GET_BUFFER = 3, RENDER_RELEASE_BUFFER = 4 };    /* IAudioRenderClient */

static const GUID CLSID_DeviceEnumerator = { 0xbcde0395, 0xe52f, 0x467c, { 0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e } };
static const GUID IID_DeviceEnumerator = { 0xa95664d2, 0x9614, 0x4f35, { 0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17, 0xe6 } };
static const GUID IID_AudioClient = { 0x1cb9ad4c, 0xdbfa, 0x4c32, { 0xb1, 0x78, 0xc2, 0xf5, 0x68, 0xa7, 0x03, 0xb2 } };
static const GUID IID_RenderClient = { 0xf294acfc, 0x3146, 0x4483, { 0xa7, 0xbf, 0xad, 0xdc, 0xa7, 0xc2, 0x60, 0xe2 } };

static HRESULT (WINAPI *real_GetBuffer)(void *client, UINT32 frames, BYTE **data);
static HRESULT (WINAPI *real_ReleaseBuffer)(void *client, UINT32 frames, DWORD flags);
static BYTE *g_audio_data;              /* the last buffer given out (one audio thread) */
static LONG g_audio_buffers, g_audio_audible;

static HRESULT WINAPI my_GetBuffer(void *client, UINT32 frames, BYTE **data)
{
    HRESULT hr = real_GetBuffer(client, frames, data);
    g_audio_data = SUCCEEDED(hr) && data ? *data : NULL;
    return hr;
}

/* Silenced, after a look at whether there was sound in it (at least 2 bytes a frame). */
static HRESULT WINAPI my_ReleaseBuffer(void *client, UINT32 frames, DWORD flags)
{
    if (g_audio_data && frames && !(flags & AUDCLNT_BUFFERFLAGS_SILENT)) {
        BOOL audible = FALSE;
        for (UINT32 i = 0; i < frames * 2 && !audible; i++) audible = g_audio_data[i] != 0;
        LONG n = ++g_audio_buffers, a = g_audio_audible += audible;
        static BOOL heard;
        if (audible && !heard) {
            heard = TRUE;
            log_line("test: the game's first sound");
        }
        if (n % 2000 == 0) {
            log_line("test: sound in %ld of the last 2000 buffers", a);
            g_audio_audible = 0;
        }
    }
    g_audio_data = NULL;
    return real_ReleaseBuffer(client, frames, flags | AUDCLNT_BUFFERFLAGS_SILENT);
}

/* A render client of our own shows audioses.dll's vtable, which every render client of the process shares. Run on a
   thread of its own: COM is not for DllMain. */
static DWORD WINAPI silence_output(void *arg)
{
    IUnknown *en = NULL, *dev = NULL, *ac = NULL, *rc = NULL;
    WAVEFORMATEX *fmt = NULL;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    HRESULT hr = CoCreateInstance(&CLSID_DeviceEnumerator, NULL, CLSCTX_ALL, &IID_DeviceEnumerator, (void **)&en);
    if (SUCCEEDED(hr))   /* IMMDeviceEnumerator::GetDefaultAudioEndpoint(eRender, eConsole) */
        hr = VCALL(en, 4, HRESULT (WINAPI *)(void *, int, int, void **))(en, 0, 0, (void **)&dev);
    if (SUCCEEDED(hr))   /* IMMDevice::Activate */
        hr = VCALL(dev, 3, HRESULT (WINAPI *)(void *, const GUID *, DWORD, void *, void **))(dev, &IID_AudioClient,
                                                                                         CLSCTX_ALL, NULL, (void **)&ac);
    if (SUCCEEDED(hr))   /* IAudioClient::GetMixFormat */
        hr = VCALL(ac, 8, HRESULT (WINAPI *)(void *, WAVEFORMATEX **))(ac, &fmt);
    if (SUCCEEDED(hr))   /* IAudioClient::Initialize (shared, 1 s) */
        hr = VCALL(ac, 3, HRESULT (WINAPI *)(void *, int, DWORD, LONGLONG, LONGLONG, const WAVEFORMATEX *,
                                              const GUID *))(ac, 0, 0, 10000000, 0, fmt, NULL);
    if (SUCCEEDED(hr))   /* IAudioClient::GetService */
        hr = VCALL(ac, 14, HRESULT (WINAPI *)(void *, const GUID *, void **))(ac, &IID_RenderClient, (void **)&rc);
    if (SUCCEEDED(hr)) {
        void **vtbl = *(void ***)rc;
        DWORD old;
        if (vtbl[RENDER_RELEASE_BUFFER] != my_ReleaseBuffer &&
            VirtualProtect(&vtbl[RENDER_GET_BUFFER], 2 * sizeof *vtbl, PAGE_READWRITE, &old)) {
            real_GetBuffer = vtbl[RENDER_GET_BUFFER];
            real_ReleaseBuffer = vtbl[RENDER_RELEASE_BUFFER];
            vtbl[RENDER_GET_BUFFER] = my_GetBuffer;
            vtbl[RENDER_RELEASE_BUFFER] = my_ReleaseBuffer;
            VirtualProtect(&vtbl[RENDER_GET_BUFFER], 2 * sizeof *vtbl, old, &old);
        }
    }
    if (fmt) CoTaskMemFree(fmt);
    if (rc) rc->lpVtbl->Release(rc);
    if (ac) ac->lpVtbl->Release(ac);
    if (dev) dev->lpVtbl->Release(dev);
    if (en) en->lpVtbl->Release(en);
    log_line("test: the process's sound output is silenced (%08lx)", hr);
    CoUninitialize();
    return 0;
}

void test_hook(HMODULE mod)
{
    if (!g_test_background) return;
    hook_iat(mod, "USER32.dll", "CreateWindowExW", my_CreateWindowExW, NULL);
    hook_iat(mod, "USER32.dll", "ShowWindow", my_ShowWindow, NULL);
    hook_iat(mod, "USER32.dll", "SetWindowPos", my_SetWindowPos, NULL);
    hook_iat(mod, "USER32.dll", "DialogBoxParamW", my_DialogBoxParamW, NULL);
    hook_iat(mod, "USER32.dll", "DialogBoxParamA", my_DialogBoxParamA, NULL);
    hook_iat(mod, "USER32.dll", "CreateDialogParamW", my_CreateDialogParamW, NULL);
    hook_iat(mod, "USER32.dll", "CreateDialogParamA", my_CreateDialogParamA, NULL);
    hook_iat(mod, "USER32.dll", "CreateDialogIndirectParamA", my_CreateDialogIndirectParamA, NULL);
    hook_iat(mod, "USER32.dll", "SetForegroundWindow", my_SetForegroundWindow, NULL);
    hook_iat(mod, "USER32.dll", "BringWindowToTop", my_BringWindowToTop, NULL);
    hook_iat(mod, "USER32.dll", "SetActiveWindow", my_SetActiveWindow, NULL);
    hook_iat(mod, "USER32.dll", "SetFocus", my_SetFocus, NULL);
    hook_iat(mod, "USER32.dll", "GetFocus", my_GetFocus, NULL);
    hook_iat(mod, "USER32.dll", "GetForegroundWindow", my_GetForegroundWindow, NULL);
    hook_iat(mod, "USER32.dll", "GetActiveWindow", my_GetActiveWindow, NULL);
    hook_iat(mod, "USER32.dll", "SetCapture", my_SetCapture, NULL);
    hook_iat(mod, "USER32.dll", "GetKeyState", my_GetKeyState, NULL);
    hook_iat(mod, "USER32.dll", "GetAsyncKeyState", my_GetAsyncKeyState, NULL);
    hook_iat(mod, "USER32.dll", "GetKeyboardState", my_GetKeyboardState, NULL);
    hook_iat(mod, "USER32.dll", "MessageBoxW", my_MessageBoxW, NULL);
    hook_iat(mod, "USER32.dll", "MessageBoxA", my_MessageBoxA, NULL);
}

void test_init(void)
{
    g_test_background = env_on("HP3_TEST_BACKGROUND");
    g_mute = env_on("HP3_TEST_MUTE");
    GetEnvironmentVariableA("HP3_INPUT", g_input, sizeof g_input);
    if (g_test_background || g_mute) log_line("test: background %d, mute %d", g_test_background, g_mute);
    if (g_mute) CloseHandle(CreateThread(NULL, 0, silence_output, NULL, 0, NULL));
}
