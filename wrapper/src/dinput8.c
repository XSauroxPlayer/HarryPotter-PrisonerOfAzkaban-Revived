/* The game's DirectInput 8: ours, for the mouse.

   WinDrv.dll (UWindowsClient::Init) calls DirectInput8Create and keeps IDirectInput8W; every viewport creates the
   mouse (GUID_SysMouse, c_dfDIMouse2, a buffer, relative axes) and enumerates joysticks. UpdateInput reads the mouse
   one buffered event at a time (GetDeviceData, 20-byte DIDEVICEOBJECTDATA): DIMOFS_X/Y/Z and the buttons. The
   keyboard comes from window messages.

   Windows' DirectInput records every program that uses it in the registry
   (HKCU\System\CurrentControlSet\Control\MediaProperties\PrivateProperties\DirectInput). Here the movement comes from
   Raw Input (WM_INPUT, only while the game's window is the foreground window), caught in the window procedure of the
   window given to SetCooperativeLevel. No joystick is listed. Tests add movement and clicks (input_mouse_*). */
#define DIRECTINPUT_VERSION 0x0800
#include "port.h"
#include "log.h"
#include <dinput.h>
#include <stdlib.h>

#define BUFFER_MAX 512

typedef struct {
    IDirectInputDevice8W iface;
    LONG ref;
    BOOL acquired;
    DWORD buffer;                   /* DIPROP_BUFFERSIZE */
    DIMOUSESTATE2 state;
} Device;

static CRITICAL_SECTION g_lock;
static Device *g_mouse;             /* the one acquired last */
static DIDEVICEOBJECTDATA g_events[BUFFER_MAX];
static int g_nevents;
static DWORD g_seq;
static HWND g_hwnd;
static WNDPROC g_prev_proc;

/* ---- events ---- */

static void push(DWORD ofs, DWORD data)
{
    EnterCriticalSection(&g_lock);
    Device *d = g_mouse;
    if (d && d->acquired) {
        switch (ofs) {
        case DIMOFS_X: d->state.lX += (LONG)data; break;
        case DIMOFS_Y: d->state.lY += (LONG)data; break;
        case DIMOFS_Z: d->state.lZ += (LONG)data; break;
        default: if (ofs >= DIMOFS_BUTTON0 && ofs <= DIMOFS_BUTTON7) d->state.rgbButtons[ofs - DIMOFS_BUTTON0] = (BYTE)data;
        }
        int max = d->buffer && d->buffer < BUFFER_MAX ? (int)d->buffer : BUFFER_MAX;
        if (d->buffer) {
            /* movements in a row add up: a full buffer would drop the clicks */
            DIDEVICEOBJECTDATA *last = g_nevents ? &g_events[g_nevents - 1] : NULL;
            if (last && last->dwOfs == ofs && ofs <= (DWORD)DIMOFS_Z) last->dwData += data;
            else {
                if (g_nevents == max) {
                    memmove(g_events, g_events + 1, (g_nevents - 1) * sizeof *g_events);
                    g_nevents--;
                }
                g_events[g_nevents++] = (DIDEVICEOBJECTDATA){ ofs, data, GetTickCount(), g_seq++, 0 };
            }
        }
    }
    LeaveCriticalSection(&g_lock);
}

void input_mouse_move(int dx, int dy)
{
    if (dx) push(DIMOFS_X, (DWORD)dx);
    if (dy) push(DIMOFS_Y, (DWORD)dy);
}

void input_mouse_button(int button, BOOL down)
{
    if (button >= 0 && button < 8) push(DIMOFS_BUTTON0 + button, down ? 0x80 : 0);
}

void input_mouse_wheel(int delta) { push(DIMOFS_Z, (DWORD)delta); }

/* ---- Raw Input ---- */

static void raw_input(HRAWINPUT h)
{
    RAWINPUT ri;
    UINT size = sizeof ri;
    if (GetRawInputData(h, RID_INPUT, &ri, &size, sizeof ri.header) == (UINT)-1 || ri.header.dwType != RIM_TYPEMOUSE)
        return;
    const RAWMOUSE *m = &ri.data.mouse;
    if (m->usFlags & MOUSE_MOVE_ABSOLUTE) {
        /* remote desktops and tablets: positions in 0..65535 of the screen (or the virtual desktop) */
        static LONG lx = -1, ly = -1;
        BOOL virt = (m->usFlags & MOUSE_VIRTUAL_DESKTOP) != 0;
        int w = GetSystemMetrics(virt ? SM_CXVIRTUALSCREEN : SM_CXSCREEN);
        int hgt = GetSystemMetrics(virt ? SM_CYVIRTUALSCREEN : SM_CYSCREEN);
        LONG x = MulDiv(m->lLastX, w, 65535), y = MulDiv(m->lLastY, hgt, 65535);
        if (lx >= 0) input_mouse_move(x - lx, y - ly);
        lx = x;
        ly = y;
    } else input_mouse_move(m->lLastX, m->lLastY);
    static const USHORT down[5] = { RI_MOUSE_BUTTON_1_DOWN, RI_MOUSE_BUTTON_2_DOWN, RI_MOUSE_BUTTON_3_DOWN,
                                    RI_MOUSE_BUTTON_4_DOWN, RI_MOUSE_BUTTON_5_DOWN };
    for (int i = 0; i < 5; i++) {
        if (m->usButtonFlags & down[i]) input_mouse_button(i, TRUE);
        if (m->usButtonFlags & (down[i] << 1)) input_mouse_button(i, FALSE);
    }
    if (m->usButtonFlags & RI_MOUSE_WHEEL) input_mouse_wheel((SHORT)m->usButtonData);
}

static LRESULT CALLBACK input_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_INPUT) raw_input((HRAWINPUT)lp);
    return CallWindowProcW(g_prev_proc, w, msg, wp, lp);
}

static void watch_window(HWND w)
{
    if (!w || w == g_hwnd) return;
    if (g_hwnd && g_prev_proc && (WNDPROC)GetWindowLongPtrW(g_hwnd, GWLP_WNDPROC) == input_proc)
        SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, (LONG_PTR)g_prev_proc);
    g_hwnd = w;
    g_prev_proc = (WNDPROC)SetWindowLongPtrW(w, GWLP_WNDPROC, (LONG_PTR)input_proc);
    RAWINPUTDEVICE rid = { 1, 2, 0, w };    /* generic desktop, mouse: only while the window has the focus */
    if (!RegisterRawInputDevices(&rid, 1, sizeof rid)) log_line("input: RegisterRawInputDevices failed: %lu", GetLastError());
    log_line("input: the mouse is read from window %p", w);
}

/* ---- IDirectInputDevice8W: the mouse ---- */

#define DEV(This) ((Device *)(This))

static HRESULT WINAPI dev_QueryInterface(IDirectInputDevice8W *This, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDirectInputDevice8W)) {
        *out = This;
        This->lpVtbl->AddRef(This);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI dev_AddRef(IDirectInputDevice8W *This) { return InterlockedIncrement(&DEV(This)->ref); }

static ULONG WINAPI dev_Release(IDirectInputDevice8W *This)
{
    LONG r = InterlockedDecrement(&DEV(This)->ref);
    if (!r) {
        EnterCriticalSection(&g_lock);
        if (g_mouse == DEV(This)) g_mouse = NULL;
        LeaveCriticalSection(&g_lock);
        free(This);
    }
    return r;
}

static HRESULT WINAPI dev_GetCapabilities(IDirectInputDevice8W *This, LPDIDEVCAPS c)
{
    if (!c || c->dwSize < sizeof(DIDEVCAPS_DX3)) return DIERR_INVALIDPARAM;
    DWORD size = c->dwSize;
    ZeroMemory(c, size);
    c->dwSize = size;
    c->dwFlags = DIDC_ATTACHED;
    c->dwDevType = DI8DEVTYPE_MOUSE | (DI8DEVTYPEMOUSE_UNKNOWN << 8);
    c->dwAxes = 3;
    c->dwButtons = 5;
    return DI_OK;
}

static HRESULT WINAPI dev_EnumObjects(IDirectInputDevice8W *This, LPDIENUMDEVICEOBJECTSCALLBACKW cb, void *ctx, DWORD f)
{
    return DI_OK;
}

static HRESULT WINAPI dev_GetProperty(IDirectInputDevice8W *This, REFGUID g, LPDIPROPHEADER p)
{
    if ((ULONG_PTR)g == 1 /* DIPROP_BUFFERSIZE */) {
        ((DIPROPDWORD *)p)->dwData = DEV(This)->buffer;
        return DI_OK;
    }
    if ((ULONG_PTR)g == 2 /* DIPROP_AXISMODE */) {
        ((DIPROPDWORD *)p)->dwData = DIPROPAXISMODE_REL;
        return DI_OK;
    }
    return DIERR_UNSUPPORTED;
}

static HRESULT WINAPI dev_SetProperty(IDirectInputDevice8W *This, REFGUID g, LPCDIPROPHEADER p)
{
    if ((ULONG_PTR)g == 1 /* DIPROP_BUFFERSIZE */) {
        DEV(This)->buffer = ((const DIPROPDWORD *)p)->dwData;
        log_debug("input: mouse buffer %lu", DEV(This)->buffer);
    }
    return DI_OK;
}

static HRESULT WINAPI dev_Acquire(IDirectInputDevice8W *This)
{
    EnterCriticalSection(&g_lock);
    BOOL was = DEV(This)->acquired;
    DEV(This)->acquired = TRUE;
    if (g_mouse != DEV(This)) g_nevents = 0;
    g_mouse = DEV(This);
    LeaveCriticalSection(&g_lock);
    if (!was) log_debug("input: mouse acquired");
    return was ? S_FALSE : DI_OK;
}

static HRESULT WINAPI dev_Unacquire(IDirectInputDevice8W *This)
{
    EnterCriticalSection(&g_lock);
    BOOL was = DEV(This)->acquired;
    DEV(This)->acquired = FALSE;
    if (g_mouse == DEV(This)) g_nevents = 0;
    ZeroMemory(&DEV(This)->state, sizeof DEV(This)->state);
    LeaveCriticalSection(&g_lock);
    if (was) log_debug("input: mouse unacquired");
    return was ? DI_OK : DI_NOEFFECT;
}

static HRESULT WINAPI dev_GetDeviceState(IDirectInputDevice8W *This, DWORD size, void *data)
{
    Device *d = DEV(This);
    if (!d->acquired) return DIERR_NOTACQUIRED;
    EnterCriticalSection(&g_lock);
    memcpy(data, &d->state, min(size, sizeof d->state));
    if (size > sizeof d->state) ZeroMemory((BYTE *)data + sizeof d->state, size - sizeof d->state);
    d->state.lX = d->state.lY = d->state.lZ = 0;       /* relative axes: the movement since the last read */
    LeaveCriticalSection(&g_lock);
    return DI_OK;
}

static HRESULT WINAPI dev_GetDeviceData(IDirectInputDevice8W *This, DWORD size, LPDIDEVICEOBJECTDATA out, LPDWORD n,
                                        DWORD flags)
{
    Device *d = DEV(This);
    if (!n) return DIERR_INVALIDPARAM;
    if (!d->acquired) {
        *n = 0;
        return DIERR_NOTACQUIRED;
    }
    EnterCriticalSection(&g_lock);
    DWORD count = 0;
    if (g_mouse == d) {
        count = out ? min(*n, (DWORD)g_nevents) : (DWORD)g_nevents;
        if (out)
            for (DWORD i = 0; i < count; i++) {
                ZeroMemory((BYTE *)out + i * size, size);
                memcpy((BYTE *)out + i * size, &g_events[i], min(size, sizeof *g_events));
            }
        if (!(flags & DIGDD_PEEK)) {
            memmove(g_events, g_events + count, (g_nevents - count) * sizeof *g_events);
            g_nevents -= count;
        }
    }
    LeaveCriticalSection(&g_lock);
    *n = count;
    return DI_OK;
}

static HRESULT WINAPI dev_SetDataFormat(IDirectInputDevice8W *This, LPCDIDATAFORMAT f) { return DI_OK; }
static HRESULT WINAPI dev_SetEventNotification(IDirectInputDevice8W *This, HANDLE e) { return DI_OK; }

static HRESULT WINAPI dev_SetCooperativeLevel(IDirectInputDevice8W *This, HWND hwnd, DWORD flags)
{
    log_debug("input: mouse cooperative level %lx, window %p", flags, hwnd);
    watch_window(hwnd);
    return DI_OK;
}

static HRESULT WINAPI dev_GetDeviceInfo(IDirectInputDevice8W *This, LPDIDEVICEINSTANCEW i)
{
    if (!i || i->dwSize < sizeof(DIDEVICEINSTANCE_DX3W)) return DIERR_INVALIDPARAM;
    DWORD size = i->dwSize;
    ZeroMemory(i, size);
    i->dwSize = size;
    i->guidInstance = i->guidProduct = GUID_SysMouse;
    i->dwDevType = DI8DEVTYPE_MOUSE | (DI8DEVTYPEMOUSE_UNKNOWN << 8);
    lstrcpyW(i->tszInstanceName, L"Mouse");
    lstrcpyW(i->tszProductName, L"Mouse");
    return DI_OK;
}

static HRESULT WINAPI dev_Poll(IDirectInputDevice8W *This) { return DEV(This)->acquired ? DI_NOEFFECT : DIERR_NOTACQUIRED; }

#define DEV_UNSUPPORTED(name, ...) \
    static HRESULT WINAPI dev_##name(IDirectInputDevice8W *This, __VA_ARGS__) { return DIERR_UNSUPPORTED; }
DEV_UNSUPPORTED(GetObjectInfo, LPDIDEVICEOBJECTINSTANCEW o, DWORD obj, DWORD how)
DEV_UNSUPPORTED(RunControlPanel, HWND h, DWORD f)
DEV_UNSUPPORTED(Initialize, HINSTANCE i, DWORD v, REFGUID g)
DEV_UNSUPPORTED(CreateEffect, REFGUID g, LPCDIEFFECT e, LPDIRECTINPUTEFFECT *out, LPUNKNOWN o)
DEV_UNSUPPORTED(EnumEffects, LPDIENUMEFFECTSCALLBACKW cb, void *ctx, DWORD t)
DEV_UNSUPPORTED(GetEffectInfo, LPDIEFFECTINFOW e, REFGUID g)
DEV_UNSUPPORTED(GetForceFeedbackState, LPDWORD s)
DEV_UNSUPPORTED(SendForceFeedbackCommand, DWORD f)
DEV_UNSUPPORTED(EnumCreatedEffectObjects, LPDIENUMCREATEDEFFECTOBJECTSCALLBACK cb, void *ctx, DWORD f)
DEV_UNSUPPORTED(Escape, LPDIEFFESCAPE e)
DEV_UNSUPPORTED(SendDeviceData, DWORD size, LPCDIDEVICEOBJECTDATA d, LPDWORD n, DWORD f)
DEV_UNSUPPORTED(EnumEffectsInFile, LPCWSTR file, LPDIENUMEFFECTSINFILECALLBACK cb, void *ctx, DWORD f)
DEV_UNSUPPORTED(WriteEffectToFile, LPCWSTR file, DWORD n, LPDIFILEEFFECT e, DWORD f)
DEV_UNSUPPORTED(BuildActionMap, LPDIACTIONFORMATW f, LPCWSTR user, DWORD flags)
DEV_UNSUPPORTED(SetActionMap, LPDIACTIONFORMATW f, LPCWSTR user, DWORD flags)
DEV_UNSUPPORTED(GetImageInfo, LPDIDEVICEIMAGEINFOHEADERW h)

static const void *const dev_vtbl[] = {
    dev_QueryInterface, dev_AddRef, dev_Release, dev_GetCapabilities, dev_EnumObjects, dev_GetProperty,
    dev_SetProperty, dev_Acquire, dev_Unacquire, dev_GetDeviceState, dev_GetDeviceData, dev_SetDataFormat,
    dev_SetEventNotification, dev_SetCooperativeLevel, dev_GetObjectInfo, dev_GetDeviceInfo, dev_RunControlPanel,
    dev_Initialize, dev_CreateEffect, dev_EnumEffects, dev_GetEffectInfo, dev_GetForceFeedbackState,
    dev_SendForceFeedbackCommand, dev_EnumCreatedEffectObjects, dev_Escape, dev_Poll, dev_SendDeviceData,
    dev_EnumEffectsInFile, dev_WriteEffectToFile, dev_BuildActionMap, dev_SetActionMap, dev_GetImageInfo,
};

/* ---- IDirectInput8W ---- */

typedef struct { IDirectInput8W iface; LONG ref; } DInput;

static HRESULT WINAPI di_QueryInterface(IDirectInput8W *This, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDirectInput8W)) {
        *out = This;
        This->lpVtbl->AddRef(This);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI di_AddRef(IDirectInput8W *This) { return InterlockedIncrement(&((DInput *)This)->ref); }

static ULONG WINAPI di_Release(IDirectInput8W *This)
{
    LONG r = InterlockedDecrement(&((DInput *)This)->ref);
    if (!r) free(This);
    return r;
}

static HRESULT WINAPI di_CreateDevice(IDirectInput8W *This, REFGUID g, LPDIRECTINPUTDEVICE8W *out, LPUNKNOWN outer)
{
    if (!out) return E_POINTER;
    *out = NULL;
    if (!IsEqualGUID(g, &GUID_SysMouse)) {
        log_line("input: CreateDevice %s: not a device of ours", fmt_guid(g));
        return DIERR_DEVICENOTREG;
    }
    Device *d = calloc(1, sizeof *d);
    d->iface.lpVtbl = (IDirectInputDevice8WVtbl *)dev_vtbl;
    d->ref = 1;
    *out = &d->iface;
    log_line("input: mouse created");
    return DI_OK;
}

static HRESULT WINAPI di_EnumDevices(IDirectInput8W *This, DWORD type, LPDIENUMDEVICESCALLBACKW cb, void *ctx, DWORD f)
{
    log_debug("input: EnumDevices type %lu: no joystick", type);
    return DI_OK;
}

static HRESULT WINAPI di_GetDeviceStatus(IDirectInput8W *This, REFGUID g)
{
    return IsEqualGUID(g, &GUID_SysMouse) ? DI_OK : DI_NOTATTACHED;
}

static HRESULT WINAPI di_RunControlPanel(IDirectInput8W *This, HWND h, DWORD f) { return DIERR_UNSUPPORTED; }
static HRESULT WINAPI di_Initialize(IDirectInput8W *This, HINSTANCE i, DWORD v) { return DI_OK; }
static HRESULT WINAPI di_FindDevice(IDirectInput8W *This, REFGUID g, LPCWSTR name, LPGUID out) { return DIERR_DEVICENOTREG; }
static HRESULT WINAPI di_EnumDevicesBySemantics(IDirectInput8W *This, LPCWSTR user, LPDIACTIONFORMATW f,
                                                LPDIENUMDEVICESBYSEMANTICSCBW cb, void *ctx, DWORD flags)
{
    return DI_OK;
}
static HRESULT WINAPI di_ConfigureDevices(IDirectInput8W *This, LPDICONFIGUREDEVICESCALLBACK cb,
                                          LPDICONFIGUREDEVICESPARAMSW p, DWORD flags, void *data)
{
    return DIERR_UNSUPPORTED;
}

static const void *const di_vtbl[] = {
    di_QueryInterface, di_AddRef, di_Release, di_CreateDevice, di_EnumDevices, di_GetDeviceStatus,
    di_RunControlPanel, di_Initialize, di_FindDevice, di_EnumDevicesBySemantics, di_ConfigureDevices,
};

HRESULT WINAPI port_DirectInput8Create(HINSTANCE inst, DWORD version, REFIID iid, void **out, void *outer)
{
    if (!out) return E_POINTER;
    if (!IsEqualIID(iid, &IID_IDirectInput8W)) {
        log_line("input: DirectInput8Create for %s: not supported", fmt_guid(iid));
        *out = NULL;
        return DIERR_NOINTERFACE;
    }
    DInput *d = calloc(1, sizeof *d);
    d->iface.lpVtbl = (IDirectInput8WVtbl *)di_vtbl;
    d->ref = 1;
    *out = &d->iface;
    log_line("input: DirectInput8Create %lx: the port's mouse", version);
    return DI_OK;
}

void input_init(void)
{
    InitializeCriticalSection(&g_lock);
}
