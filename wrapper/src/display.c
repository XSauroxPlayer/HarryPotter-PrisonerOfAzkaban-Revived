/* The game's window and screen size.

   [display] mode=borderless (default): the game believes it is full screen at the size it chose (config.c gives it
   the monitor's); its window covers the monitor without a border and each frame is scaled into it, keeping the
   game's shape (d3d8to9.c). No display mode change, Alt+Tab is instant.
   [display] mode=window: a normal window as large as the screen allows. mode=exclusive: the game's own full screen.
   [display] ui_height (768): the engine's fonts are pictures of a fixed size and its menus are laid out in pixels, so
   at 1440 lines text would be tiny. The game is given a resolution that high, as wide as the screen's shape; the
   port draws it at the screen's size (d3d8to9.c scales its viewports), so the 3D still gets every pixel.
   Tests in the background (test.c): a window (HP3_TEST_FULLSCREEN=1: borderless over the monitor), behind the others,
   never activated. */
#include "port.h"
#include "log.h"

DisplaySettings g_display;

static HWND g_wnd;
static WNDPROC g_wndproc;
static BOOL g_windowed;         /* what the game asked: its window, not full screen */
static UINT g_gw, g_gh;         /* the game's back buffer */

float display_scale(UINT gh)
{
    return gh && (int)gh < g_display.height ? (float)g_display.height / gh : 1.0f;
}

static RECT monitor_rect(HWND w, BOOL work)
{
    MONITORINFO mi = { sizeof mi };
    HMONITOR m = w ? MonitorFromWindow(w, MONITOR_DEFAULTTOPRIMARY) : MonitorFromPoint((POINT){ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    GetMonitorInfoA(m, &mi);
    return work ? mi.rcWork : mi.rcMonitor;
}

static BOOL full_screen(void) { return !g_windowed && g_display.mode == MODE_BORDERLESS; }

/* The largest rectangle of the game's aspect in a w x h area, centred. */
RECT display_dest(UINT w, UINT h)
{
    RECT d = { 0, 0, (LONG)w, (LONG)h };
    if (!g_gw || !g_gh || !w || !h) return d;
    UINT dw = w, dh = (UINT)((ULONGLONG)w * g_gh / g_gw);
    if (dh > h) { dh = h; dw = (UINT)((ULONGLONG)h * g_gw / g_gh); }
    SetRect(&d, (w - dw) / 2, (h - dh) / 2, (w - dw) / 2 + dw, (h - dh) / 2 + dh);
    return d;
}

/* The window's outer rectangle for the game's window mode: the game's size if it fits, else as large as fits. */
static RECT window_rect(HWND w)
{
    RECT work = monitor_rect(w, TRUE);
    DWORD style = GetWindowLongW(w, GWL_STYLE), ex = GetWindowLongW(w, GWL_EXSTYLE);
    RECT frame = { 0, 0, 0, 0 };
    AdjustWindowRectEx(&frame, style, FALSE, ex);
    UINT fw = frame.right - frame.left, fh = frame.bottom - frame.top;
    UINT aw = work.right - work.left - fw, ah = work.bottom - work.top - fh;
    RECT d = display_dest(aw, ah);
    UINT cw = d.right - d.left, ch = d.bottom - d.top;
    float s = display_scale(g_gh);
    UINT pw = (UINT)(g_gw * s + 0.5f), ph = (UINT)(g_gh * s + 0.5f);
    if (pw <= cw && ph <= ch) { cw = pw; ch = ph; }
    RECT r;
    r.left = work.left + (aw - cw) / 2;
    r.top = work.top + (ah - ch) / 2;
    r.right = r.left + cw + fw;
    r.bottom = r.top + ch + fh;
    return r;
}

/* The picture's rectangle in screen coordinates; FALSE when nothing is mapped (no window yet, exclusive mode, or the
   picture is the client area pixel for pixel). */
static BOOL mapping(RECT *d)
{
    if (!g_wnd || !g_gw || !g_gh || (g_display.mode == MODE_EXCLUSIVE && !g_windowed)) return FALSE;
    RECT c;
    GetClientRect(g_wnd, &c);
    *d = display_dest(c.right, c.bottom);
    if (d->right <= d->left || d->bottom <= d->top) return FALSE;
    if (d->left == 0 && d->top == 0 && (UINT)d->right == g_gw && (UINT)d->bottom == g_gh) return FALSE;
    POINT o = { 0, 0 };
    ClientToScreen(g_wnd, &o);
    OffsetRect(d, o.x, o.y);
    return TRUE;
}

/* Client coordinates of a mouse message -> the game's pixels. */
static LPARAM to_game(LPARAM lp)
{
    RECT d;
    if (!mapping(&d)) return lp;
    POINT o = { 0, 0 };
    ClientToScreen(g_wnd, &o);
    int x = (short)LOWORD(lp) + o.x, y = (short)HIWORD(lp) + o.y;
    x = (int)((LONGLONG)(x - d.left) * (int)g_gw / (d.right - d.left));
    y = (int)((LONGLONG)(y - d.top) * (int)g_gh / (d.bottom - d.top));
    return MAKELPARAM(x, y);
}

/* The cursor as the game reads it (GetCursorPos, then ScreenToClient on its window): a point of its picture. In
   background tests the user's cursor stays away from the game. */
void display_cursor(POINT *p)
{
    RECT d;
    if (test_cursor(p) || !mapping(&d)) return;
    LONG x = (LONG)((LONGLONG)(p->x - d.left) * (int)g_gw / (d.right - d.left));
    LONG y = (LONG)((LONGLONG)(p->y - d.top) * (int)g_gh / (d.bottom - d.top));
    POINT o = { 0, 0 };
    ClientToScreen(g_wnd, &o);
    p->x = o.x + x;
    p->y = o.y + y;
}

/* SetCursorPos: the game's point back to the screen's */
void display_to_screen(POINT *p)
{
    RECT d;
    if (!mapping(&d)) return;
    POINT o = { 0, 0 };
    ClientToScreen(g_wnd, &o);
    p->x = d.left + (LONG)((LONGLONG)(p->x - o.x) * (d.right - d.left) / (int)g_gw);
    p->y = d.top + (LONG)((LONGLONG)(p->y - o.y) * (d.bottom - d.top) / (int)g_gh);
}

static BOOL g_closing;

/* The game destroys its window after freeing the objects its window procedure uses: from then on Windows handles
   the messages. */
void display_closing(HWND w)
{
    if (w && w == g_wnd) {
        g_closing = TRUE;
        log_line("display: the game destroys its window");
    }
}

static LRESULT CALLBACK wndproc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    if (g_closing) return DefWindowProcW(w, msg, wp, lp);
    if (g_display.mode != MODE_EXCLUSIVE || g_windowed) {
        switch (msg) {
        case WM_STYLECHANGING:
            if (wp == GWL_STYLE && full_screen()) {
                STYLESTRUCT *s = (STYLESTRUCT *)lp;
                s->styleNew = (s->styleNew & ~(WS_CAPTION | WS_THICKFRAME | WS_SYSMENU)) | WS_POPUP;
            }
            break;
        case WM_WINDOWPOSCHANGING: {    /* the game sizes its window to its back buffer: ours instead */
            WINDOWPOS *p = (WINDOWPOS *)lp;
            if (full_screen()) {
                RECT r = monitor_rect(w, FALSE);
                p->x = r.left;
                p->y = r.top;
                p->cx = r.right - r.left;
                p->cy = r.bottom - r.top;
                p->flags &= ~(SWP_NOMOVE | SWP_NOSIZE);
            } else if (!(p->flags & SWP_NOSIZE) && g_gw) {      /* in a window: moves are the player's, sizes ours */
                RECT r = window_rect(w);
                p->cx = r.right - r.left;
                p->cy = r.bottom - r.top;
                if (!(p->flags & SWP_NOMOVE)) { p->x = r.left; p->y = r.top; }
            }
            break;
        }
        case WM_ERASEBKGND: {
            RECT c;
            GetClientRect(w, &c);
            FillRect((HDC)wp, &c, GetStockObject(BLACK_BRUSH));
            return 1;
        }
        case WM_MOUSEMOVE: case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_RBUTTONDBLCLK:
        case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MBUTTONDBLCLK:
            lp = to_game(lp);
            break;
        }
    }
    return CallWindowProcW(g_wndproc, w, msg, wp, lp);
}

void display_attach(HWND w, BOOL windowed, UINT gw, UINT gh)
{
    if (!w) return;
    BOOL first = w != g_wnd;
    if (first) {
        g_wnd = w;
        g_wndproc = (WNDPROC)SetWindowLongPtrW(w, GWLP_WNDPROC, (LONG_PTR)wndproc);
        test_window(w);
    }
    g_windowed = windowed;
    g_gw = gw;
    g_gh = gh;
    if (g_display.mode == MODE_EXCLUSIVE && !windowed) return;
    LONG style = GetWindowLongW(w, GWL_STYLE);
    if (full_screen()) style = (style & ~(WS_CAPTION | WS_THICKFRAME | WS_SYSMENU)) | WS_POPUP;
    else style = (style & ~WS_POPUP) | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    SetWindowLongW(w, GWL_STYLE, style | WS_VISIBLE);
    RECT r = full_screen() ? monitor_rect(w, FALSE) : window_rect(w);
    if (g_test_background)
        SetWindowPos(w, HWND_BOTTOM, r.left, r.top, r.right - r.left, r.bottom - r.top,
                     SWP_FRAMECHANGED | SWP_SHOWWINDOW | SWP_NOACTIVATE);
    else
        SetWindowPos(w, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    /* The window comes a second or two after the start: Windows keeps it behind the window in front by then (the
       launcher gone, Explorer's), unless the game asks for the foreground; the launcher allows it
       (AllowSetForegroundWindow). Once only: a later device reset must not take the screen back after Alt+Tab. */
    if (first && !g_test_background && !SetForegroundWindow(w)) log_line("display: the window could not come to the front");
    RECT c;
    GetClientRect(w, &c);
    log_line("display: game %ux%u %s, window %ldx%ld at %ld,%ld", gw, gh, full_screen() ? "full screen" : "in a window",
             c.right, c.bottom, r.left, r.top);
}

void display_show(void)
{
    if (g_wnd && !IsWindowVisible(g_wnd) && !IsIconic(g_wnd) && (g_display.mode != MODE_EXCLUSIVE || g_windowed)) {
        log_line("display: showing the window");
        ShowWindow(g_wnd, g_test_background ? SW_SHOWNA : SW_SHOW);
    }
}

BOOL display_exclusive(BOOL game_windowed) { return g_display.mode == MODE_EXCLUSIVE && !game_windowed; }

HWND display_window(void) { return g_wnd; }

void display_game_size(UINT *w, UINT *h)
{
    *w = g_gw ? g_gw : (UINT)g_display.game_width;
    *h = g_gh ? g_gh : (UINT)g_display.game_height;
}

/* [display] max_fps: the engine runs its world at any frame rate, but some scripted moves and the physics of 2004
   were tuned for at most 60-100. Without vsync a waitable high-resolution timer, else whole refreshes. */
void display_frame_limit(void)
{
    static LARGE_INTEGER freq, next;
    static HANDLE timer;
    if (g_display.max_fps <= 0) return;
    if (!freq.QuadPart) {
        QueryPerformanceFrequency(&freq);
        timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    }
    LONGLONG period = freq.QuadPart / g_display.max_fps;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!next.QuadPart || now.QuadPart - next.QuadPart > period * 4) next = now;
    LONGLONG wait = next.QuadPart - now.QuadPart;
    if (wait > 0) {
        if (timer) {
            LARGE_INTEGER due;
            due.QuadPart = -(wait * 10000000 / freq.QuadPart);
            SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE);
            WaitForSingleObject(timer, INFINITE);
        } else Sleep((DWORD)(wait * 1000 / freq.QuadPart));
    }
    next.QuadPart += period;
}

/* Settings, and the size the game draws at. */
void display_init(void)
{
    char mode[32];
    GetPrivateProfileStringA("display", "mode", "borderless", mode, sizeof mode, g_ini);
    g_display.mode = !lstrcmpiA(mode, "exclusive") ? MODE_EXCLUSIVE : !lstrcmpiA(mode, "window") ? MODE_WINDOW : MODE_BORDERLESS;
    g_display.vsync = ini_int("display", "vsync", 1);
    g_display.msaa = ini_int("display", "antialiasing", 4);
    g_display.anisotropy = ini_int("display", "anisotropy", 16);
    g_display.widescreen = ini_int("display", "widescreen", 1);
    g_display.max_fps = ini_int("display", "max_fps", 60);

    if (g_test_background && !env_on("HP3_TEST_FULLSCREEN")) g_display.mode = MODE_WINDOW;   /* tests: a window, unless asked */
    RECT m = monitor_rect(NULL, FALSE);
    int mw = m.right - m.left, mh = m.bottom - m.top;
    static const char *const names[] = { "borderless", "window", "exclusive" };

    /* The size the game draws at: the ini's, else the monitor's (5/6 of it in a window); 4:3 without widescreen. */
    int w = ini_int("display", "width", 0), h = ini_int("display", "height", 0);
    if (w < 640 || h < 480) {
        if (g_display.mode == MODE_WINDOW) { mw = mw * 5 / 6; mh = mh * 5 / 6; }
        h = mh;
        w = g_display.widescreen ? mw : h * 4 / 3;
        if (w > mw) { w = mw; h = w * 3 / 4; }
        w &= ~7;
        h &= ~7;
    }
    g_display.width = w;
    g_display.height = h;
    g_display.ui_height = ini_int("display", "ui_height", 768);
    int gh = g_display.mode != MODE_EXCLUSIVE && g_display.ui_height >= 480 && g_display.ui_height < h ? g_display.ui_height : h;
    g_display.game_height = gh;
    g_display.game_width = gh == h ? w : (int)((LONGLONG)w * gh / h) & ~1;
    log_line("display: monitor %ldx%ld, mode %s, picture %dx%d, game %dx%d, vsync %d, antialiasing %d, anisotropy %d, "
             "widescreen %d, max_fps %d", m.right - m.left, m.bottom - m.top, names[g_display.mode], w, h,
             g_display.game_width, g_display.game_height, g_display.vsync, g_display.msaa, g_display.anisotropy,
             g_display.widescreen, g_display.max_fps);
}
