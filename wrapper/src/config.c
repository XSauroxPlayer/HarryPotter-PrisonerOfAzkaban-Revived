/* The engine's settings: System\hppoa.ini (made from Default.ini) and System\User.ini (from DefUser.ini).

   Core's appInit names them <user folder>\<package>.ini and <user folder>\User.ini; main.c makes the user folder
   System. This runs before hppoa.exe's WinMain, so the engine reads what is written here:
   full screen at the size display.c chose (the monitor's shape, ui_height lines), 32-bit colour, the renderer's
   quality options; [display] mode=window (and the tests): a window of that size. And the language ([game] language
   of HP3Revived.ini: it or en; auto = Windows' language): [Engine.Engine] Language Ita or int picks the texts
   (*.Ita / *.int) and the voices (Sounds\alldialog.ita_uax / alldialog.uax), in the game's ini and in Default.ini.
   appInit copies Default.ini over hppoa.ini when Default.ini is the larger file (a new version of the game), so the
   first start copies it here first. The command line's INI= and USERINI= (tests) name other files, as for the
   engine. */
#include "port.h"
#include "log.h"
#include <stdio.h>
#include <shlwapi.h>

static WCHAR g_game_ini[MAX_PATH], g_user_ini[MAX_PATH];

/* The engine's own parsing of "INI=name": the value runs to the next space. */
static BOOL cmd_value(const WCHAR *cmd, const WCHAR *key, WCHAR *out, int size)
{
    int n = lstrlenW(key);
    for (const WCHAR *p = cmd; *p; p++) {
        if ((p == cmd || p[-1] == ' ' || p[-1] == '-' || p[-1] == '"') && !_wcsnicmp(p, key, n)) {
            p += n;
            int i = 0;
            while (*p && *p != ' ' && *p != '"' && i < size - 1) out[i++] = *p++;
            out[i] = 0;
            return i > 0;
        }
    }
    return FALSE;
}

static void ini_path(const WCHAR *name, WCHAR *out)
{
    if (name[1] == ':' || name[0] == '\\') lstrcpynW(out, name, MAX_PATH);
    else swprintf(out, MAX_PATH, L"%hs\\%s", g_system, name);
}

static void set(const WCHAR *ini, const WCHAR *section, const WCHAR *key, const WCHAR *value)
{
    WCHAR now[256];
    GetPrivateProfileStringW(section, key, L"\x01", now, ARRAYSIZE(now), ini);
    if (!lstrcmpiW(now, value)) return;
    WritePrivateProfileStringW(section, key, value, ini);
    log_line("config: [%ls] %ls=%ls (was %ls)", section, key, value, now[0] == 1 ? L"unset" : now);
}

static void set_int(const WCHAR *ini, const WCHAR *section, const WCHAR *key, int value)
{
    WCHAR v[16];
    swprintf(v, 16, L"%d", value);
    set(ini, section, key, v);
}

static void copy_default(const WCHAR *def_name, const WCHAR *ini)
{
    if (GetFileAttributesW(ini) != INVALID_FILE_ATTRIBUTES) return;
    WCHAR def[MAX_PATH];
    swprintf(def, MAX_PATH, L"%hs\\%s", g_system, def_name);
    if (!CopyFileW(def, ini, TRUE)) log_line("config: cannot copy %ls (%lu)", def, GetLastError());
    else log_line("config: %ls made from %ls", ini, def_name);
}

/* Windows' language when the game has it (Italian), else English. */
static const WCHAR *language(void)
{
    char v[16];
    GetPrivateProfileStringA("game", "language", "auto", v, sizeof v, g_ini);
    if (!lstrcmpiA(v, "it")) return L"Ita";
    if (!lstrcmpiA(v, "en")) return L"int";
    return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_ITALIAN ? L"Ita" : L"int";
}

void config_init(void)
{
    const WCHAR *cmd = GetCommandLineW();
    WCHAR name[MAX_PATH];
    ini_path(cmd_value(cmd, L"INI=", name, MAX_PATH) ? name : L"hppoa.ini", g_game_ini);
    ini_path(cmd_value(cmd, L"USERINI=", name, MAX_PATH) ? name : L"User.ini", g_user_ini);
    copy_default(L"Default.ini", g_game_ini);
    copy_default(L"DefUser.ini", g_user_ini);
    const WCHAR *ini = g_game_ini;

    /* the screen */
    BOOL window = g_display.mode == MODE_WINDOW;
    set(ini, L"WinDrv.WindowsClient", L"StartupFullscreen", window ? L"False" : L"True");
    set_int(ini, L"WinDrv.WindowsClient", L"FullscreenViewportX", g_display.game_width);
    set_int(ini, L"WinDrv.WindowsClient", L"FullscreenViewportY", g_display.game_height);
    set_int(ini, L"WinDrv.WindowsClient", L"WindowedViewportX", g_display.game_width);
    set_int(ini, L"WinDrv.WindowsClient", L"WindowedViewportY", g_display.game_height);
    set(ini, L"WinDrv.WindowsClient", L"FullscreenColorBits", L"32");
    set(ini, L"D3DDrv.D3DRenderDevice", L"Use16bit", L"False");
    set(ini, L"D3DDrv.D3DRenderDevice", L"Use16bitTextures", L"False");
    set(ini, L"D3DDrv.D3DRenderDevice", L"UseTrilinear", L"True");
    /* the port presents the frames (vsync and [display] max_fps there) */
    set(ini, L"D3DDrv.D3DRenderDevice", L"UseVSync", g_display.vsync ? L"True" : L"False");
    set(ini, L"D3DDrv.D3DRenderDevice", L"DesiredRefreshRate", L"0");
    /* Core's appInit copies Default.ini's language over the game's ini at every start */
    WCHAR def[MAX_PATH];
    swprintf(def, MAX_PATH, L"%hs\\Default.ini", g_system);
    set(def, L"Engine.Engine", L"Language", language());
    set(ini, L"Engine.Engine", L"Language", language());
}
