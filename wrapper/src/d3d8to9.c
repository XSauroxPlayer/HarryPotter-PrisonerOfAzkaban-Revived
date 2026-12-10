/* The game's Direct3D 8, made with Direct3D 9.

   Windows' own d3d8.dll crashes on current drivers (an exception from the NVIDIA driver inside it breaks the heap
   two seconds after the start: the original game hangs without a window). Direct3D 9 does the same work and is well
   supported, and it lets the port draw the game at any size: the game draws into a render target of its own size
   (with antialiasing), which each Present scales into the window (display.c).

   Every Direct3D 8 interface the game can get is an object of ours around the Direct3D 9 one. The same Direct3D 9
   object always gives the same object of ours (found through its private data). */
#include "port.h"
#include "log.h"
#include "d3d8types.h"
#include <stdlib.h>
#include <math.h>
#include <intrin.h>
#include <psapi.h>

#define METHOD(ret, name, ...) static ret WINAPI name(__VA_ARGS__)

/* {B5E5A1D0-7C1E-4E6B-9C55-6A2B0F1D8E01}: our object, in the private data of a Direct3D 9 one */
static const GUID GUID_PORT = { 0xb5e5a1d0, 0x7c1e, 0x4e6b, { 0x9c, 0x55, 0x6a, 0x2b, 0x0f, 0x1d, 0x8e, 0x01 } };

typedef struct D3D8 D3D8;
typedef struct Dev8 Dev8;

struct D3D8 {
    const void *const *vtbl;
    LONG ref;
    IDirect3D9 *d3d9;
};

enum Kind { K_TEXTURE, K_CUBE, K_VOLTEX, K_SURFACE, K_VOLUME, K_VB, K_IB };

typedef struct {
    const void *const *vtbl;
    LONG ref;
    IUnknown *real;
    Dev8 *dev;
    enum Kind kind;
    BYTE *shadow;                       /* a screen-space vertex buffer's copy in memory, for fix_screen */
    BYTE *locked;
    UINT lock_off, lock_size, len;
} Res8;

typedef struct {                        /* a vertex shader handle: the pointer | 1 (an FVF has bit 0 clear) */
    IDirect3DVertexDeclaration9 *decl;
    IDirect3DVertexShader9 *vs;
    DWORD *tokens, ntokens;             /* the Direct3D 8 declaration */
    DWORD *func, nfunc;                 /* and function, as given */
    float *consts;                      /* D3DVSD_CONST: loaded at each SetVertexShader */
    DWORD const_reg, const_count;
} VShader;

typedef struct {
    IDirect3DPixelShader9 *ps;
    DWORD *func, nfunc;
} PShader;

struct Dev8 {
    const void *const *vtbl;
    LONG ref;
    IDirect3DDevice9 *dev;
    D3D8 *d3d;
    HWND wnd;
    D3DPRESENT_PARAMETERS8 pp;          /* the game's */
    UINT gw, gh;                        /* its back buffer */
    UINT rw, rh;                        /* ours, the picture we draw: larger when the game's is smaller than the
                                           screen, so the 3D gets every pixel while menus and text keep the game's
                                           layout and size (display_scale) */
    float scale;                        /* rw / gw */
    IDirect3DSurface9 *readback;        /* the back buffer while the game has it locked */
    BOOL writing;                       /* locked for writing: the copy goes back on UnlockRect (the movies) */
    IDirect3DTexture9 *upload;          /* for that, the game's size */
    IDirect3DSurface9 *probe_rt, *probe_mem;    /* 16x16, for locks of a few pixels (s_LockRect) */
    IDirect3DTexture9 *gamma_pic, *gamma_lut;   /* gamma_present */
    IDirect3DPixelShader9 *gamma_ps;
    LONG gamma_serial;
    UINT bbw, bbh;                      /* the real one */
    D3DMULTISAMPLE_TYPE ms;
    IDirect3DSurface9 *rt, *resolve, *ds;
    INT base_vertex;
    Res8 *stream0;
    UINT stride0;
    BOOL offscreen;                     /* drawing into a texture, not the picture */
    DWORD vshader, pshader;
    DWORD rs8[256];                     /* render states Direct3D 9 does not have */
};

static const void *const *vtbl_of(enum Kind k);
static UINT g_draws;                    /* draw calls since the last Present */

#define DEV(d) ((d)->dev)

/* A rectangle of the game's back buffer in our picture's pixels. */
static RECT scaled_rect(const Dev8 *d, LONG x0, LONG y0, LONG x1, LONG y1)
{
    RECT r = { (LONG)(x0 * d->scale + 0.5f), (LONG)(y0 * d->scale + 0.5f), (LONG)(x1 * d->scale + 0.5f),
               (LONG)(y1 * d->scale + 0.5f) };
    if (r.right > (LONG)d->rw) r.right = d->rw;
    if (r.bottom > (LONG)d->rh) r.bottom = d->rh;
    return r;
}

/* ---- our objects around Direct3D 9 ones ---- */

/* Resources, surfaces and volumes all have Set/Get/FreePrivateData in the same vtable slots. */
static Res8 *lookup(IUnknown *real)
{
    Res8 *r = NULL;
    DWORD n = sizeof r;
    if (FAILED(IDirect3DResource9_GetPrivateData((IDirect3DResource9 *)real, &GUID_PORT, &r, &n))) return NULL;
    return r;
}

/* Ours for `real`, taking over the reference the caller got. */
static Res8 *wrap(Dev8 *d, void *real_, enum Kind k)
{
    IUnknown *real = real_;
    if (!real) return NULL;
    Res8 *r = lookup(real);
    if (r) {
        InterlockedIncrement(&r->ref);
        IUnknown_Release(real);
        return r;
    }
    r = calloc(1, sizeof *r);
    r->vtbl = vtbl_of(k);
    r->ref = 1;
    r->real = real;
    r->dev = d;
    r->kind = k;
    IDirect3DResource9_SetPrivateData((IDirect3DResource9 *)real, &GUID_PORT, &r, sizeof r, 0);
    return r;
}

static enum Kind kind_of(IDirect3DBaseTexture9 *t)
{
    switch (IDirect3DBaseTexture9_GetType(t)) {
    case D3DRTYPE_CUBETEXTURE: return K_CUBE;
    case D3DRTYPE_VOLUMETEXTURE: return K_VOLTEX;
    default: return K_TEXTURE;
    }
}

#define REAL(p) ((p) ? ((Res8 *)(p))->real : NULL)

static UINT format_size(D3DFORMAT f, UINT w, UINT h, UINT depth)
{
    UINT bpp;
    switch (f) {
    case D3DFMT_DXT1: return ((w + 3) / 4) * ((h + 3) / 4) * 8 * depth;
    case D3DFMT_DXT2: case D3DFMT_DXT3: case D3DFMT_DXT4: case D3DFMT_DXT5:
        return ((w + 3) / 4) * ((h + 3) / 4) * 16 * depth;
    case D3DFMT_A8R8G8B8: case D3DFMT_X8R8G8B8: case D3DFMT_D24S8: case D3DFMT_D24X8: case D3DFMT_D32:
    case D3DFMT_A2B10G10R10: case D3DFMT_G16R16: case D3DFMT_X8L8V8U8: case D3DFMT_Q8W8V8U8: case D3DFMT_V16U16:
    case D3DFMT_D24X4S4:
        bpp = 4; break;
    case D3DFMT_R8G8B8: bpp = 3; break;
    case D3DFMT_A8: case D3DFMT_L8: case D3DFMT_P8: case D3DFMT_A4L4: case D3DFMT_R3G3B2: bpp = 1; break;
    default: bpp = 2; break;
    }
    return w * h * depth * bpp;
}

static void desc8(const D3DSURFACE_DESC *s, D3DSURFACE_DESC8 *d)
{
    d->Format = s->Format;
    d->Type = s->Type;
    d->Usage = s->Usage;
    d->Pool = s->Pool;
    d->Size = format_size(s->Format, s->Width, s->Height, 1);
    d->MultiSampleType = s->MultiSampleType;
    d->Width = s->Width;
    d->Height = s->Height;
}

static void vdesc8(const D3DVOLUME_DESC *s, D3DVOLUME_DESC8 *d)
{
    d->Format = s->Format;
    d->Type = s->Type;
    d->Usage = s->Usage;
    d->Pool = s->Pool;
    d->Size = format_size(s->Format, s->Width, s->Height, s->Depth);
    d->Width = s->Width;
    d->Height = s->Height;
    d->Depth = s->Depth;
}

/* ---- IUnknown and IDirect3DResource8, shared ---- */

METHOD(HRESULT, res_QueryInterface, Res8 *r, REFIID iid, void **out)
{
    *out = r;
    InterlockedIncrement(&r->ref);
    return S_OK;
}

METHOD(ULONG, res_AddRef, Res8 *r) { return InterlockedIncrement(&r->ref); }

METHOD(ULONG, res_Release, Res8 *r)
{
    LONG n = InterlockedDecrement(&r->ref);
    if (n == 0) {
        IDirect3DResource9_FreePrivateData((IDirect3DResource9 *)r->real, &GUID_PORT);
        IUnknown_Release(r->real);
        free(r->shadow);
        free(r);
    }
    return n;
}

METHOD(HRESULT, res_GetDevice, Res8 *r, void **out)
{
    *out = r->dev;
    InterlockedIncrement(&r->dev->ref);
    return D3D_OK;
}

METHOD(HRESULT, res_SetPrivateData, Res8 *r, REFGUID g, const void *data, DWORD size, DWORD flags)
{
    return IDirect3DResource9_SetPrivateData((IDirect3DResource9 *)r->real, g, data, size, flags);
}

METHOD(HRESULT, res_GetPrivateData, Res8 *r, REFGUID g, void *data, DWORD *size)
{
    return IDirect3DResource9_GetPrivateData((IDirect3DResource9 *)r->real, g, data, size);
}

METHOD(HRESULT, res_FreePrivateData, Res8 *r, REFGUID g)
{
    return IDirect3DResource9_FreePrivateData((IDirect3DResource9 *)r->real, g);
}

METHOD(DWORD, res_SetPriority, Res8 *r, DWORD p) { return IDirect3DResource9_SetPriority((IDirect3DResource9 *)r->real, p); }
METHOD(DWORD, res_GetPriority, Res8 *r) { return IDirect3DResource9_GetPriority((IDirect3DResource9 *)r->real); }
METHOD(void, res_PreLoad, Res8 *r) { IDirect3DResource9_PreLoad((IDirect3DResource9 *)r->real); }
METHOD(D3DRESOURCETYPE, res_GetType, Res8 *r) { return IDirect3DResource9_GetType((IDirect3DResource9 *)r->real); }

/* IDirect3DBaseTexture8 */
METHOD(DWORD, tex_SetLOD, Res8 *r, DWORD lod) { return IDirect3DBaseTexture9_SetLOD((IDirect3DBaseTexture9 *)r->real, lod); }
METHOD(DWORD, tex_GetLOD, Res8 *r) { return IDirect3DBaseTexture9_GetLOD((IDirect3DBaseTexture9 *)r->real); }
METHOD(DWORD, tex_GetLevelCount, Res8 *r) { return IDirect3DBaseTexture9_GetLevelCount((IDirect3DBaseTexture9 *)r->real); }

/* ---- IDirect3DTexture8 ---- */

#define T9(r) ((IDirect3DTexture9 *)(r)->real)

METHOD(HRESULT, t_GetLevelDesc, Res8 *r, UINT level, D3DSURFACE_DESC8 *d)
{
    D3DSURFACE_DESC s;
    HRESULT hr = IDirect3DTexture9_GetLevelDesc(T9(r), level, &s);
    if (SUCCEEDED(hr)) desc8(&s, d);
    return hr;
}

METHOD(HRESULT, t_GetSurfaceLevel, Res8 *r, UINT level, Res8 **out)
{
    IDirect3DSurface9 *s = NULL;
    HRESULT hr = IDirect3DTexture9_GetSurfaceLevel(T9(r), level, &s);
    *out = SUCCEEDED(hr) ? wrap(r->dev, s, K_SURFACE) : NULL;
    return hr;
}

METHOD(HRESULT, t_LockRect, Res8 *r, UINT level, D3DLOCKED_RECT *lr, const RECT *rc, DWORD flags)
{
    return IDirect3DTexture9_LockRect(T9(r), level, lr, rc, flags);
}

METHOD(HRESULT, t_UnlockRect, Res8 *r, UINT level)
{
    return IDirect3DTexture9_UnlockRect(T9(r), level);
}
METHOD(HRESULT, t_AddDirtyRect, Res8 *r, const RECT *rc) { return IDirect3DTexture9_AddDirtyRect(T9(r), rc); }

static const void *const VT_TEX[] = {
    res_QueryInterface, res_AddRef, res_Release, res_GetDevice, res_SetPrivateData, res_GetPrivateData,
    res_FreePrivateData, res_SetPriority, res_GetPriority, res_PreLoad, res_GetType, tex_SetLOD, tex_GetLOD,
    tex_GetLevelCount, t_GetLevelDesc, t_GetSurfaceLevel, t_LockRect, t_UnlockRect, t_AddDirtyRect,
};

/* ---- IDirect3DCubeTexture8 ---- */

#define C9(r) ((IDirect3DCubeTexture9 *)(r)->real)

METHOD(HRESULT, c_GetLevelDesc, Res8 *r, UINT level, D3DSURFACE_DESC8 *d)
{
    D3DSURFACE_DESC s;
    HRESULT hr = IDirect3DCubeTexture9_GetLevelDesc(C9(r), level, &s);
    if (SUCCEEDED(hr)) desc8(&s, d);
    return hr;
}

METHOD(HRESULT, c_GetCubeMapSurface, Res8 *r, D3DCUBEMAP_FACES face, UINT level, Res8 **out)
{
    IDirect3DSurface9 *s = NULL;
    HRESULT hr = IDirect3DCubeTexture9_GetCubeMapSurface(C9(r), face, level, &s);
    *out = SUCCEEDED(hr) ? wrap(r->dev, s, K_SURFACE) : NULL;
    return hr;
}

METHOD(HRESULT, c_LockRect, Res8 *r, D3DCUBEMAP_FACES face, UINT level, D3DLOCKED_RECT *lr, const RECT *rc, DWORD flags)
{
    return IDirect3DCubeTexture9_LockRect(C9(r), face, level, lr, rc, flags);
}

METHOD(HRESULT, c_UnlockRect, Res8 *r, D3DCUBEMAP_FACES face, UINT level)
{
    return IDirect3DCubeTexture9_UnlockRect(C9(r), face, level);
}

METHOD(HRESULT, c_AddDirtyRect, Res8 *r, D3DCUBEMAP_FACES face, const RECT *rc)
{
    return IDirect3DCubeTexture9_AddDirtyRect(C9(r), face, rc);
}

static const void *const VT_CUBE[] = {
    res_QueryInterface, res_AddRef, res_Release, res_GetDevice, res_SetPrivateData, res_GetPrivateData,
    res_FreePrivateData, res_SetPriority, res_GetPriority, res_PreLoad, res_GetType, tex_SetLOD, tex_GetLOD,
    tex_GetLevelCount, c_GetLevelDesc, c_GetCubeMapSurface, c_LockRect, c_UnlockRect, c_AddDirtyRect,
};

/* ---- IDirect3DVolumeTexture8 ---- */

#define V9(r) ((IDirect3DVolumeTexture9 *)(r)->real)

METHOD(HRESULT, vt_GetLevelDesc, Res8 *r, UINT level, D3DVOLUME_DESC8 *d)
{
    D3DVOLUME_DESC s;
    HRESULT hr = IDirect3DVolumeTexture9_GetLevelDesc(V9(r), level, &s);
    if (SUCCEEDED(hr)) vdesc8(&s, d);
    return hr;
}

METHOD(HRESULT, vt_GetVolumeLevel, Res8 *r, UINT level, Res8 **out)
{
    IDirect3DVolume9 *v = NULL;
    HRESULT hr = IDirect3DVolumeTexture9_GetVolumeLevel(V9(r), level, &v);
    *out = SUCCEEDED(hr) ? wrap(r->dev, v, K_VOLUME) : NULL;
    return hr;
}

METHOD(HRESULT, vt_LockBox, Res8 *r, UINT level, D3DLOCKED_BOX *lb, const D3DBOX *box, DWORD flags)
{
    return IDirect3DVolumeTexture9_LockBox(V9(r), level, lb, box, flags);
}

METHOD(HRESULT, vt_UnlockBox, Res8 *r, UINT level) { return IDirect3DVolumeTexture9_UnlockBox(V9(r), level); }
METHOD(HRESULT, vt_AddDirtyBox, Res8 *r, const D3DBOX *box) { return IDirect3DVolumeTexture9_AddDirtyBox(V9(r), box); }

static const void *const VT_VOLTEX[] = {
    res_QueryInterface, res_AddRef, res_Release, res_GetDevice, res_SetPrivateData, res_GetPrivateData,
    res_FreePrivateData, res_SetPriority, res_GetPriority, res_PreLoad, res_GetType, tex_SetLOD, tex_GetLOD,
    tex_GetLevelCount, vt_GetLevelDesc, vt_GetVolumeLevel, vt_LockBox, vt_UnlockBox, vt_AddDirtyBox,
};

/* ---- IDirect3DSurface8 ---- */

#define S9(r) ((IDirect3DSurface9 *)(r)->real)

static HRESULT container(Res8 *r, IUnknown *c, void **out)
{
    IDirect3DBaseTexture9 *t = NULL;
    if (SUCCEEDED(IUnknown_QueryInterface(c, &IID_IDirect3DBaseTexture9, (void **)&t))) {
        IUnknown_Release(c);
        *out = wrap(r->dev, t, kind_of(t));
        return D3D_OK;
    }
    IDirect3DDevice9 *dev = NULL;
    if (SUCCEEDED(IUnknown_QueryInterface(c, &IID_IDirect3DDevice9, (void **)&dev))) {
        IDirect3DDevice9_Release(dev);
        IUnknown_Release(c);
        *out = r->dev;
        InterlockedIncrement(&r->dev->ref);
        return D3D_OK;
    }
    IUnknown_Release(c);
    *out = NULL;
    return E_NOINTERFACE;
}

METHOD(HRESULT, s_GetContainer, Res8 *r, REFIID iid, void **out)
{
    IUnknown *c = NULL;
    if (FAILED(IDirect3DSurface9_GetContainer(S9(r), &IID_IUnknown, (void **)&c))) { *out = NULL; return E_NOINTERFACE; }
    return container(r, c, out);
}

static HRESULT read_picture(Dev8 *d, IDirect3DSurface9 **out);
static BOOL is_back_buffer(Res8 *r) { return r->dev && S9(r) == r->dev->rt; }

METHOD(HRESULT, s_GetDesc, Res8 *r, D3DSURFACE_DESC8 *d)
{
    D3DSURFACE_DESC s;
    HRESULT hr = IDirect3DSurface9_GetDesc(S9(r), &s);
    if (SUCCEEDED(hr) && is_back_buffer(r)) {           /* as the game made it */
        s.Width = r->dev->gw;
        s.Height = r->dev->gh;
        s.MultiSampleType = D3DMULTISAMPLE_NONE;
    }
    if (SUCCEEDED(hr)) desc8(&s, d);
    return hr;
}

/* A few pixels of the picture (at most 16x16) in d->probe_mem; the GPU finishes the frame first. */
static HRESULT read_pixels(Dev8 *d, const RECT *rc)
{
    IDirect3DDevice9 *dev = DEV(d);
    HRESULT hr = D3D_OK;
    if (!d->probe_rt) hr = IDirect3DDevice9_CreateRenderTarget(dev, 16, 16, D3DFMT_X8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &d->probe_rt, NULL);
    if (SUCCEEDED(hr) && !d->probe_mem)
        hr = IDirect3DDevice9_CreateOffscreenPlainSurface(dev, 16, 16, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &d->probe_mem, NULL);
    RECT src = scaled_rect(d, rc->left, rc->top, rc->right, rc->bottom), dst = { 0, 0, rc->right - rc->left, rc->bottom - rc->top };
    if (src.right <= src.left) src.right = src.left + 1;
    if (src.bottom <= src.top) src.bottom = src.top + 1;
    if (SUCCEEDED(hr)) hr = IDirect3DDevice9_StretchRect(dev, d->rt, &src, d->probe_rt, &dst, D3DTEXF_NONE);
    if (SUCCEEDED(hr)) hr = IDirect3DDevice9_GetRenderTargetData(dev, d->probe_rt, d->probe_mem);
    return hr;
}

/* The back buffer (multisampled, larger than the game's): locked as a copy of the picture, at the game's size. The
   engine's ReduceMouseLag locks one pixel each frame, to wait for the GPU: a few pixels are read alone. Its movies
   (Bink) are written into the whole back buffer: that copy goes back into the picture (s_UnlockRect). */
METHOD(HRESULT, s_LockRect, Res8 *r, D3DLOCKED_RECT *lr, const RECT *rc, DWORD flags)
{
    if (!is_back_buffer(r)) return IDirect3DSurface9_LockRect(S9(r), lr, rc, flags);
    Dev8 *d = r->dev;
    if (d->readback) return D3DERR_INVALIDCALL;
    if (!(flags & D3DLOCK_READONLY) && rc) log_once("d3d: a part of the back buffer locked for writing: what the game writes is lost");
    if (rc && rc->right > rc->left && rc->bottom > rc->top && rc->right - rc->left <= 16 && rc->bottom - rc->top <= 16) {
        RECT part = { 0, 0, rc->right - rc->left, rc->bottom - rc->top };
        HRESULT hr = read_pixels(d, rc);
        if (SUCCEEDED(hr)) hr = IDirect3DSurface9_LockRect(d->probe_mem, lr, &part, D3DLOCK_READONLY);
        if (SUCCEEDED(hr)) {
            IDirect3DSurface9_AddRef(d->probe_mem);
            d->readback = d->probe_mem;
        }
        return hr;
    }
    log_once("d3d: the whole back buffer read back");
    HRESULT hr = read_picture(d, &d->readback);
    if (SUCCEEDED(hr)) hr = IDirect3DSurface9_LockRect(d->readback, lr, rc, flags);
    if (FAILED(hr) && d->readback) { IDirect3DSurface9_Release(d->readback); d->readback = NULL; }
    d->writing = SUCCEEDED(hr) && !rc && !(flags & D3DLOCK_READONLY);
    return hr;
}

/* What the game wrote into the back buffer (d->readback, unlocked), into our picture. */
static void write_picture(Dev8 *d)
{
    IDirect3DDevice9 *dev = DEV(d);
    IDirect3DSurface9 *s = NULL;
    HRESULT hr = D3D_OK;
    if (!d->upload)
        hr = IDirect3DDevice9_CreateTexture(dev, d->gw, d->gh, 1, 0, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &d->upload, NULL);
    if (SUCCEEDED(hr)) hr = IDirect3DTexture9_GetSurfaceLevel(d->upload, 0, &s);
    if (SUCCEEDED(hr)) hr = IDirect3DDevice9_UpdateSurface(dev, d->readback, NULL, s, NULL);
    if (SUCCEEDED(hr)) hr = IDirect3DDevice9_StretchRect(dev, s, NULL, d->rt, NULL, D3DTEXF_LINEAR);
    if (s) IDirect3DSurface9_Release(s);
    if (FAILED(hr)) log_once("d3d: what the game wrote into the back buffer is lost: %08lx", hr);
    else log_once("d3d: the game wrote into the back buffer (a movie)");
}

METHOD(HRESULT, s_UnlockRect, Res8 *r)
{
    if (!is_back_buffer(r)) return IDirect3DSurface9_UnlockRect(S9(r));
    Dev8 *d = r->dev;
    if (!d->readback) return D3DERR_INVALIDCALL;
    IDirect3DSurface9_UnlockRect(d->readback);
    if (d->writing) write_picture(d);
    d->writing = FALSE;
    IDirect3DSurface9_Release(d->readback);
    d->readback = NULL;
    return D3D_OK;
}

static const void *const VT_SURF[] = {
    res_QueryInterface, res_AddRef, res_Release, res_GetDevice, res_SetPrivateData, res_GetPrivateData,
    res_FreePrivateData, s_GetContainer, s_GetDesc, s_LockRect, s_UnlockRect,
};

/* ---- IDirect3DVolume8 ---- */

#define VO9(r) ((IDirect3DVolume9 *)(r)->real)

METHOD(HRESULT, vo_GetContainer, Res8 *r, REFIID iid, void **out)
{
    IUnknown *c = NULL;
    if (FAILED(IDirect3DVolume9_GetContainer(VO9(r), &IID_IUnknown, (void **)&c))) { *out = NULL; return E_NOINTERFACE; }
    return container(r, c, out);
}

METHOD(HRESULT, vo_GetDesc, Res8 *r, D3DVOLUME_DESC8 *d)
{
    D3DVOLUME_DESC s;
    HRESULT hr = IDirect3DVolume9_GetDesc(VO9(r), &s);
    if (SUCCEEDED(hr)) vdesc8(&s, d);
    return hr;
}

METHOD(HRESULT, vo_LockBox, Res8 *r, D3DLOCKED_BOX *lb, const D3DBOX *box, DWORD flags)
{
    return IDirect3DVolume9_LockBox(VO9(r), lb, box, flags);
}

METHOD(HRESULT, vo_UnlockBox, Res8 *r) { return IDirect3DVolume9_UnlockBox(VO9(r)); }

static const void *const VT_VOL[] = {
    res_QueryInterface, res_AddRef, res_Release, res_GetDevice, res_SetPrivateData, res_GetPrivateData,
    res_FreePrivateData, vo_GetContainer, vo_GetDesc, vo_LockBox, vo_UnlockBox,
};

/* ---- IDirect3DVertexBuffer8, IDirect3DIndexBuffer8 ---- */

/* A screen-space buffer is written into its copy, which goes to the real one at Unlock: draws read it back. The copy
   keeps what the game wrote, never read back from the buffer, whose vertices the draws change. */
METHOD(HRESULT, vb_Lock, Res8 *r, UINT off, UINT size, BYTE **data, DWORD flags)
{
    HRESULT hr = IDirect3DVertexBuffer9_Lock((IDirect3DVertexBuffer9 *)r->real, off, size, (void **)data, flags);
    if (FAILED(hr) || !r->shadow || off >= r->len) return hr;
    r->locked = *data;
    r->lock_off = off;
    r->lock_size = size && size <= r->len - off ? size : r->len - off;
    *data = r->shadow + off;
    return hr;
}

METHOD(HRESULT, vb_Unlock, Res8 *r)
{
    if (r->locked) {
        memcpy(r->locked, r->shadow + r->lock_off, r->lock_size);
        r->locked = NULL;
    }
    return IDirect3DVertexBuffer9_Unlock((IDirect3DVertexBuffer9 *)r->real);
}

METHOD(HRESULT, vb_GetDesc, Res8 *r, D3DVERTEXBUFFER_DESC *d)
{
    return IDirect3DVertexBuffer9_GetDesc((IDirect3DVertexBuffer9 *)r->real, d);
}

static const void *const VT_VB[] = {
    res_QueryInterface, res_AddRef, res_Release, res_GetDevice, res_SetPrivateData, res_GetPrivateData,
    res_FreePrivateData, res_SetPriority, res_GetPriority, res_PreLoad, res_GetType, vb_Lock, vb_Unlock, vb_GetDesc,
};

METHOD(HRESULT, ib_Lock, Res8 *r, UINT off, UINT size, BYTE **data, DWORD flags)
{
    return IDirect3DIndexBuffer9_Lock((IDirect3DIndexBuffer9 *)r->real, off, size, (void **)data, flags);
}

METHOD(HRESULT, ib_Unlock, Res8 *r)
{
    return IDirect3DIndexBuffer9_Unlock((IDirect3DIndexBuffer9 *)r->real);
}

METHOD(HRESULT, ib_GetDesc, Res8 *r, D3DINDEXBUFFER_DESC *d)
{
    return IDirect3DIndexBuffer9_GetDesc((IDirect3DIndexBuffer9 *)r->real, d);
}

static const void *const VT_IB[] = {
    res_QueryInterface, res_AddRef, res_Release, res_GetDevice, res_SetPrivateData, res_GetPrivateData,
    res_FreePrivateData, res_SetPriority, res_GetPriority, res_PreLoad, res_GetType, ib_Lock, ib_Unlock, ib_GetDesc,
};

/* ---- the device: render target, present parameters ---- */


static void release_targets(Dev8 *d)
{
    if (d->rt) IDirect3DSurface9_Release(d->rt);
    if (d->resolve) IDirect3DSurface9_Release(d->resolve);
    if (d->ds) IDirect3DSurface9_Release(d->ds);
    if (d->readback) IDirect3DSurface9_Release(d->readback);
    if (d->probe_rt) IDirect3DSurface9_Release(d->probe_rt);
    if (d->probe_mem) IDirect3DSurface9_Release(d->probe_mem);
    if (d->upload) IDirect3DTexture9_Release(d->upload);
    d->upload = NULL;
    d->writing = FALSE;
    d->rt = d->resolve = d->ds = d->readback = d->probe_rt = d->probe_mem = NULL;
    if (d->gamma_pic) IDirect3DTexture9_Release(d->gamma_pic);
    if (d->gamma_lut) IDirect3DTexture9_Release(d->gamma_lut);
    if (d->gamma_ps) IDirect3DPixelShader9_Release(d->gamma_ps);
    d->gamma_pic = d->gamma_lut = NULL;
    d->gamma_ps = NULL;
    d->gamma_serial = 0;
    d->offscreen = FALSE;
}

/* The multisampling the settings ask for, as far as the card does it for both formats. */
static D3DMULTISAMPLE_TYPE pick_ms(Dev8 *d, D3DFORMAT depth)
{
    for (int n = g_display.msaa; n >= 2; n--) {
        if (SUCCEEDED(IDirect3D9_CheckDeviceMultiSampleType(d->d3d->d3d9, 0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, TRUE, n, NULL)) &&
            (!depth || SUCCEEDED(IDirect3D9_CheckDeviceMultiSampleType(d->d3d->d3d9, 0, D3DDEVTYPE_HAL, depth, TRUE, n, NULL))))
            return (D3DMULTISAMPLE_TYPE)n;
    }
    return D3DMULTISAMPLE_NONE;
}

/* The game's back buffer and depth buffer: ours, at its size. */
static HRESULT create_targets(Dev8 *d)
{
    D3DFORMAT depth = d->pp.EnableAutoDepthStencil ? d->pp.AutoDepthStencilFormat : D3DFMT_UNKNOWN;
    BOOL lockable = (d->pp.Flags & D3DPRESENTFLAG_LOCKABLE_BACKBUFFER) != 0;
    d->ms = pick_ms(d, depth);          /* a lockable back buffer is locked through a copy (s_LockRect) */
    d->scale = display_exclusive(d->pp.Windowed) ? 1.0f : display_scale(d->gh);
    d->rw = (UINT)(d->gw * d->scale + 0.5f);
    d->rh = (UINT)(d->gh * d->scale + 0.5f);
    if (d->scale != 1.0f && abs((int)d->rw - g_display.width) <= 3 && d->rh == (UINT)g_display.height)
        d->rw = g_display.width;        /* the game's width was rounded: the picture's, not a stretch by a pixel */
    HRESULT hr = IDirect3DDevice9_CreateRenderTarget(DEV(d), d->rw, d->rh, D3DFMT_X8R8G8B8, d->ms, 0, FALSE, &d->rt, NULL);
    if (SUCCEEDED(hr) && d->ms)
        hr = IDirect3DDevice9_CreateRenderTarget(DEV(d), d->rw, d->rh, D3DFMT_X8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &d->resolve, NULL);
    if (SUCCEEDED(hr) && depth)
        hr = IDirect3DDevice9_CreateDepthStencilSurface(DEV(d), d->rw, d->rh, depth, d->ms, 0, FALSE, &d->ds, NULL);
    if (SUCCEEDED(hr)) {
        IDirect3DDevice9_SetRenderTarget(DEV(d), 0, d->rt);
        IDirect3DDevice9_SetDepthStencilSurface(DEV(d), d->ds);
    }
    log_line("d3d: render target %ux%u (the game's %ux%u x %.3g), antialiasing x%d%s, depth format %d: %08lx", d->rw, d->rh,
             d->gw, d->gh, d->scale, d->ms, lockable ? " (lockable)" : "", depth, hr);
    return hr;
}

/* The game's present parameters -> the real ones. */
static void present_params(Dev8 *d, const D3DPRESENT_PARAMETERS8 *pp, D3DPRESENT_PARAMETERS *p9)
{
    d->pp = *pp;
    d->wnd = pp->hDeviceWindow ? pp->hDeviceWindow : d->wnd;
    RECT c;
    GetClientRect(d->wnd, &c);
    d->gw = pp->BackBufferWidth ? pp->BackBufferWidth : (UINT)c.right;
    d->gh = pp->BackBufferHeight ? pp->BackBufferHeight : (UINT)c.bottom;
    display_attach(d->wnd, pp->Windowed, d->gw, d->gh);
    memset(p9, 0, sizeof *p9);
    p9->BackBufferCount = 1;
    p9->SwapEffect = D3DSWAPEFFECT_DISCARD;
    p9->hDeviceWindow = d->wnd;
    p9->PresentationInterval = g_display.vsync ? D3DPRESENT_INTERVAL_ONE : D3DPRESENT_INTERVAL_IMMEDIATE;
    if (display_exclusive(pp->Windowed)) {
        p9->BackBufferWidth = d->gw;
        p9->BackBufferHeight = d->gh;
        p9->BackBufferFormat = D3DFMT_X8R8G8B8;
        p9->FullScreen_RefreshRateInHz = pp->FullScreen_RefreshRateInHz;
    } else {
        GetClientRect(d->wnd, &c);
        p9->BackBufferWidth = c.right > 0 ? c.right : d->gw;
        p9->BackBufferHeight = c.bottom > 0 ? c.bottom : d->gh;
        p9->BackBufferFormat = D3DFMT_UNKNOWN;
        p9->Windowed = TRUE;
    }
    d->bbw = p9->BackBufferWidth;
    d->bbh = p9->BackBufferHeight;
    log_line("d3d: game asks %ux%u format %d %s, swap %lu, depth %d; back buffer %ux%u %s", d->gw, d->gh,
             pp->BackBufferFormat, pp->Windowed ? "windowed" : "full screen", pp->SwapEffect,
             pp->EnableAutoDepthStencil ? pp->AutoDepthStencilFormat : 0, d->bbw, d->bbh,
             p9->Windowed ? "windowed" : "full screen");
}

/* ---- IDirect3DDevice8 ---- */

METHOD(HRESULT, d_QueryInterface, Dev8 *d, REFIID iid, void **out)
{
    *out = d;
    InterlockedIncrement(&d->ref);
    return S_OK;
}

METHOD(ULONG, d_AddRef, Dev8 *d) { return InterlockedIncrement(&d->ref); }

METHOD(ULONG, d_Release, Dev8 *d)
{
    LONG n = InterlockedDecrement(&d->ref);
    if (n == 0) {                       /* the structure stays: resources of the game may still point to it */
        release_targets(d);
        IDirect3DDevice9_Release(DEV(d));
        log_line("d3d: device released");
    }
    return n;
}

METHOD(HRESULT, d_TestCooperativeLevel, Dev8 *d) { return IDirect3DDevice9_TestCooperativeLevel(DEV(d)); }
METHOD(UINT, d_GetAvailableTextureMem, Dev8 *d) { return IDirect3DDevice9_GetAvailableTextureMem(DEV(d)); }
METHOD(HRESULT, d_ResourceManagerDiscardBytes, Dev8 *d, DWORD bytes) { return IDirect3DDevice9_EvictManagedResources(DEV(d)); }

METHOD(HRESULT, d_GetDirect3D, Dev8 *d, D3D8 **out)
{
    *out = d->d3d;
    InterlockedIncrement(&d->d3d->ref);
    return D3D_OK;
}

static void caps8(const D3DCAPS9 *c9, D3DCAPS8 *c8)
{
    memcpy(c8, c9, sizeof *c8);
    if (c8->VertexShaderVersion > D3DVS_VERSION(1, 1)) c8->VertexShaderVersion = D3DVS_VERSION(1, 1);
    if (c8->PixelShaderVersion > D3DPS_VERSION(1, 4)) c8->PixelShaderVersion = D3DPS_VERSION(1, 4);
    if (c8->MaxVertexShaderConst > 256) c8->MaxVertexShaderConst = 256;
    /* Textures in powers of two only, as on the cards of its time: the game builds the mipmaps of a texture from
       files of its own (name_mip1...) sized for a power-of-two texture. With any size allowed, D3DX makes a 31x31
       texture whose levels (15x15, 7x7) are smaller than the 16x16, 8x8 files copied into them. */
    c8->TextureCaps = (c8->TextureCaps & ~D3DPTEXTURECAPS_NONPOW2CONDITIONAL) | D3DPTEXTURECAPS_POW2 |
                      D3DPTEXTURECAPS_CUBEMAP_POW2 | D3DPTEXTURECAPS_VOLUMEMAP_POW2;
}

METHOD(HRESULT, d_GetDeviceCaps, Dev8 *d, D3DCAPS8 *caps)
{
    D3DCAPS9 c9;
    HRESULT hr = IDirect3DDevice9_GetDeviceCaps(DEV(d), &c9);
    if (SUCCEEDED(hr)) caps8(&c9, caps);
    return hr;
}

METHOD(HRESULT, d_GetDisplayMode, Dev8 *d, D3DDISPLAYMODE *m) { return IDirect3DDevice9_GetDisplayMode(DEV(d), 0, m); }

METHOD(HRESULT, d_GetCreationParameters, Dev8 *d, D3DDEVICE_CREATION_PARAMETERS *p)
{
    return IDirect3DDevice9_GetCreationParameters(DEV(d), p);
}

METHOD(HRESULT, d_SetCursorProperties, Dev8 *d, UINT x, UINT y, Res8 *s)
{
    return IDirect3DDevice9_SetCursorProperties(DEV(d), x, y, (IDirect3DSurface9 *)REAL(s));
}

METHOD(void, d_SetCursorPosition, Dev8 *d, int x, int y, DWORD flags) { IDirect3DDevice9_SetCursorPosition(DEV(d), x, y, flags); }
METHOD(BOOL, d_ShowCursor, Dev8 *d, BOOL show) { return IDirect3DDevice9_ShowCursor(DEV(d), show); }

METHOD(HRESULT, d_CreateAdditionalSwapChain, Dev8 *d, D3DPRESENT_PARAMETERS8 *pp, void **out)
{
    log_once("d3d: CreateAdditionalSwapChain not supported");
    *out = NULL;
    return D3DERR_NOTAVAILABLE;
}

METHOD(HRESULT, d_Reset, Dev8 *d, D3DPRESENT_PARAMETERS8 *pp)
{
    D3DPRESENT_PARAMETERS p9;
    release_targets(d);
    present_params(d, pp, &p9);
    HRESULT hr = IDirect3DDevice9_Reset(DEV(d), &p9);
    if (SUCCEEDED(hr)) hr = create_targets(d);
    log_line("d3d: Reset = %08lx", hr);
    return hr;
}

/* ---- the gamma ramp of the game's options (brightness, contrast, gamma) ----
   The game sets it on the whole desktop through GDI in a window (SetDeviceGammaRamp, which would also undo a
   monitor's calibration), Direct3D 9 ignores it in a window. Kept here instead, and applied to the picture alone at
   each Present when it is not the identity. */
static WORD g_ramp[3][256];
static volatile LONG g_ramp_serial;     /* 0: the identity */

void gamma_set(const void *ramp)
{
    const WORD *r = ramp;
    BOOL identity = TRUE;
    for (int i = 0; i < 3 * 256 && identity; i++) identity = abs((int)r[i] - (i % 256) * 257) <= 256;
    static BOOL was_identity = TRUE;
    if (identity != was_identity) log_line("gamma: %s", identity ? "the identity" : "the game's ramp on the picture");
    was_identity = identity;
    if (identity) { g_ramp_serial = 0; return; }
    if (!memcmp(g_ramp, r, sizeof g_ramp) && g_ramp_serial) return;
    memcpy(g_ramp, r, sizeof g_ramp);
    LONG n = InterlockedIncrement(&g_ramp_serial);
    if (n <= 0) g_ramp_serial = 1;
}

#include "gamma_ps.h"

/* Our picture into the back buffer's rectangle r through the ramp; FALSE: not possible, copy it plainly. */
static BOOL gamma_present(Dev8 *d, IDirect3DSurface9 *from, IDirect3DSurface9 *bb, const RECT *r)
{
    IDirect3DDevice9 *dev = DEV(d);
    LONG serial = g_ramp_serial;
    if (!serial) return FALSE;
    if (!d->gamma_pic && FAILED(IDirect3DDevice9_CreateTexture(dev, d->rw, d->rh, 1, D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8,
                                                               D3DPOOL_DEFAULT, &d->gamma_pic, NULL))) return FALSE;
    if (!d->gamma_lut && FAILED(IDirect3DDevice9_CreateTexture(dev, 256, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED,
                                                               &d->gamma_lut, NULL))) return FALSE;
    if (!d->gamma_ps && FAILED(IDirect3DDevice9_CreatePixelShader(dev, (const DWORD *)g_gamma_ps, &d->gamma_ps))) return FALSE;
    if (d->gamma_serial != serial) {
        D3DLOCKED_RECT lr;
        if (FAILED(IDirect3DTexture9_LockRect(d->gamma_lut, 0, &lr, NULL, 0))) return FALSE;
        DWORD *t = lr.pBits;
        for (int i = 0; i < 256; i++)
            t[i] = 0xff000000u | (g_ramp[0][i] >> 8) << 16 | (g_ramp[1][i] >> 8) << 8 | g_ramp[2][i] >> 8;
        IDirect3DTexture9_UnlockRect(d->gamma_lut, 0);
        d->gamma_serial = serial;
    }
    IDirect3DSurface9 *pic = NULL, *old_rt = NULL, *old_ds = NULL;
    IDirect3DStateBlock9 *sb = NULL;
    if (FAILED(IDirect3DTexture9_GetSurfaceLevel(d->gamma_pic, 0, &pic))) return FALSE;
    BOOL ok = SUCCEEDED(IDirect3DDevice9_StretchRect(dev, from, NULL, pic, NULL, D3DTEXF_NONE)) &&
              SUCCEEDED(IDirect3DDevice9_CreateStateBlock(dev, D3DSBT_ALL, &sb));
    IDirect3DSurface9_Release(pic);
    if (!ok) return FALSE;
    IDirect3DDevice9_GetRenderTarget(dev, 0, &old_rt);
    IDirect3DDevice9_GetDepthStencilSurface(dev, &old_ds);
    IDirect3DDevice9_SetRenderTarget(dev, 0, bb);
    IDirect3DDevice9_SetDepthStencilSurface(dev, NULL);
    static const DWORD states[][2] = {
        { D3DRS_ZENABLE, FALSE }, { D3DRS_ALPHABLENDENABLE, FALSE }, { D3DRS_ALPHATESTENABLE, FALSE },
        { D3DRS_CULLMODE, D3DCULL_NONE }, { D3DRS_STENCILENABLE, FALSE }, { D3DRS_FOGENABLE, FALSE },
        { D3DRS_COLORWRITEENABLE, 15 }, { D3DRS_SRGBWRITEENABLE, FALSE }, { D3DRS_SCISSORTESTENABLE, FALSE },
        { D3DRS_CLIPPLANEENABLE, 0 },
    };
    for (int i = 0; i < ARRAYSIZE(states); i++) IDirect3DDevice9_SetRenderState(dev, states[i][0], states[i][1]);
    BOOL same = (UINT)(r->right - r->left) == d->rw && (UINT)(r->bottom - r->top) == d->rh;
    for (DWORD i = 0; i < 2; i++) {
        D3DTEXTUREFILTERTYPE f = i == 0 && same ? D3DTEXF_POINT : D3DTEXF_LINEAR;
        IDirect3DDevice9_SetSamplerState(dev, i, D3DSAMP_MINFILTER, f);
        IDirect3DDevice9_SetSamplerState(dev, i, D3DSAMP_MAGFILTER, f);
        IDirect3DDevice9_SetSamplerState(dev, i, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        IDirect3DDevice9_SetSamplerState(dev, i, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        IDirect3DDevice9_SetSamplerState(dev, i, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        IDirect3DDevice9_SetSamplerState(dev, i, D3DSAMP_SRGBTEXTURE, FALSE);
    }
    IDirect3DDevice9_SetTexture(dev, 0, (IDirect3DBaseTexture9 *)d->gamma_pic);
    IDirect3DDevice9_SetTexture(dev, 1, (IDirect3DBaseTexture9 *)d->gamma_lut);
    IDirect3DDevice9_SetVertexShader(dev, NULL);
    IDirect3DDevice9_SetPixelShader(dev, d->gamma_ps);
    IDirect3DDevice9_SetFVF(dev, D3DFVF_XYZRHW | D3DFVF_TEX1);
    float x0 = r->left - 0.5f, y0 = r->top - 0.5f, x1 = r->right - 0.5f, y1 = r->bottom - 0.5f;
    const float quad[4][6] = { { x0, y0, 0, 1, 0, 0 }, { x1, y0, 0, 1, 1, 0 }, { x0, y1, 0, 1, 0, 1 }, { x1, y1, 0, 1, 1, 1 } };
    IDirect3DDevice9_BeginScene(dev);
    IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, quad, sizeof quad[0]);
    IDirect3DDevice9_EndScene(dev);
    IDirect3DStateBlock9_Apply(sb);
    IDirect3DStateBlock9_Release(sb);
    IDirect3DDevice9_SetRenderTarget(dev, 0, old_rt);
    IDirect3DDevice9_SetDepthStencilSurface(dev, old_ds);
    if (old_rt) IDirect3DSurface9_Release(old_rt);
    if (old_ds) IDirect3DSurface9_Release(old_ds);
    return TRUE;
}

METHOD(HRESULT, d_Present, Dev8 *d, const RECT *src, const RECT *dst, HWND wnd, const RGNDATA *dirty)
{
    static int frames;
    static LARGE_INTEGER t0, freq;
    static LONGLONG in_present, in_limit;   /* time in Direct3D 9's Present (the GPU's work) and in the limiter */
    static ULONGLONG draws;
    static LARGE_INTEGER last;
    static LONGLONG longest;            /* the longest frame */
    LARGE_INTEGER now, t1, t2;
    QueryPerformanceCounter(&now);
    if (!t0.QuadPart) { QueryPerformanceFrequency(&freq); t0 = last = now; }
    if (now.QuadPart - last.QuadPart > longest) longest = now.QuadPart - last.QuadPart;
    last = now;
    draws += g_draws;
    g_draws = 0;
    if (++frames, now.QuadPart - t0.QuadPart >= freq.QuadPart * 10) {   /* the frame rate, every 10 s */
        double ms = 1000.0 / (double)freq.QuadPart / frames;
        log_line("d3d: %.1f frames/s, %llu draws a frame, %.1f ms in Present, %.1f ms waiting for the frame limit, "
                 "the longest frame %.0f ms", frames * (double)freq.QuadPart / (double)(now.QuadPart - t0.QuadPart),
                 draws / frames, in_present * ms, in_limit * ms, longest * 1000.0 / (double)freq.QuadPart);
        longest = 0;
        frames = 0;
        draws = 0;
        in_present = in_limit = 0;
        t0 = now;
    }
    watchdog_frame();
    display_show();
    IDirect3DSurface9 *bb = NULL, *from = d->rt;
    if (d->rt && SUCCEEDED(IDirect3DDevice9_GetBackBuffer(DEV(d), 0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) {
        if (d->resolve) {
            IDirect3DDevice9_StretchRect(DEV(d), d->rt, NULL, d->resolve, NULL, D3DTEXF_NONE);
            from = d->resolve;
        }
        RECT r = display_dest(d->bbw, d->bbh);
        if (r.left > 0 || r.top > 0) IDirect3DDevice9_ColorFill(DEV(d), bb, NULL, D3DCOLOR_XRGB(0, 0, 0));
        BOOL same = (UINT)(r.right - r.left) == d->rw && (UINT)(r.bottom - r.top) == d->rh;
        if (!gamma_present(d, from, bb, &r))
            IDirect3DDevice9_StretchRect(DEV(d), from, NULL, bb, &r, same ? D3DTEXF_NONE : D3DTEXF_LINEAR);
        frames_capture(DEV(d), bb);                     /* what the player sees */
        IDirect3DSurface9_Release(bb);
    }
    QueryPerformanceCounter(&t1);
    display_frame_limit();
    QueryPerformanceCounter(&t2);
    HRESULT hr = IDirect3DDevice9_Present(DEV(d), NULL, NULL, NULL, NULL);
    QueryPerformanceCounter(&now);
    in_limit += t2.QuadPart - t1.QuadPart;
    in_present += now.QuadPart - t2.QuadPart;
    if (FAILED(hr)) log_once("d3d: Present = %08lx", hr);
    return hr;
}

METHOD(HRESULT, d_GetBackBuffer, Dev8 *d, UINT index, D3DBACKBUFFER_TYPE type, Res8 **out)
{
    if (!d->rt) { *out = NULL; return D3DERR_INVALIDCALL; }
    IDirect3DSurface9_AddRef(d->rt);
    *out = wrap(d, d->rt, K_SURFACE);
    return D3D_OK;
}

METHOD(HRESULT, d_GetRasterStatus, Dev8 *d, D3DRASTER_STATUS *s) { return IDirect3DDevice9_GetRasterStatus(DEV(d), 0, s); }
METHOD(void, d_SetGammaRamp, Dev8 *d, DWORD flags, const D3DGAMMARAMP *r) { gamma_set(r); }
METHOD(void, d_GetGammaRamp, Dev8 *d, D3DGAMMARAMP *r)
{
    if (g_ramp_serial) memcpy(r, g_ramp, sizeof *r);
    else for (int i = 0; i < 256; i++) r->red[i] = r->green[i] = r->blue[i] = (WORD)(i * 257);
}

METHOD(HRESULT, d_CreateTexture, Dev8 *d, UINT w, UINT h, UINT levels, DWORD usage, D3DFORMAT f, D3DPOOL pool, Res8 **out)
{
    IDirect3DTexture9 *t = NULL;
    HRESULT hr = IDirect3DDevice9_CreateTexture(DEV(d), w, h, levels, usage, f, pool, &t, NULL);
    *out = SUCCEEDED(hr) ? wrap(d, t, K_TEXTURE) : NULL;
    if (FAILED(hr)) log_once("d3d: CreateTexture %ux%u format %d pool %d = %08lx", w, h, f, pool, hr);
    return hr;
}

METHOD(HRESULT, d_CreateVolumeTexture, Dev8 *d, UINT w, UINT h, UINT depth, UINT levels, DWORD usage, D3DFORMAT f,
       D3DPOOL pool, Res8 **out)
{
    IDirect3DVolumeTexture9 *t = NULL;
    HRESULT hr = IDirect3DDevice9_CreateVolumeTexture(DEV(d), w, h, depth, levels, usage, f, pool, &t, NULL);
    *out = SUCCEEDED(hr) ? wrap(d, t, K_VOLTEX) : NULL;
    return hr;
}

METHOD(HRESULT, d_CreateCubeTexture, Dev8 *d, UINT edge, UINT levels, DWORD usage, D3DFORMAT f, D3DPOOL pool, Res8 **out)
{
    IDirect3DCubeTexture9 *t = NULL;
    HRESULT hr = IDirect3DDevice9_CreateCubeTexture(DEV(d), edge, levels, usage, f, pool, &t, NULL);
    *out = SUCCEEDED(hr) ? wrap(d, t, K_CUBE) : NULL;
    return hr;
}

METHOD(HRESULT, d_CreateVertexBuffer, Dev8 *d, UINT len, DWORD usage, DWORD fvf, D3DPOOL pool, Res8 **out)
{
    IDirect3DVertexBuffer9 *b = NULL;
    HRESULT hr = IDirect3DDevice9_CreateVertexBuffer(DEV(d), len, usage, fvf, pool, &b, NULL);
    *out = SUCCEEDED(hr) ? wrap(d, b, K_VB) : NULL;
    log_debug("d3d: vertex buffer %p %u bytes usage %lx fvf %lx pool %d", *out, len, usage, fvf, pool);
    if (*out && (fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW) {   /* screen-space vertices: fix_screen */
        (*out)->shadow = calloc(1, len);
        (*out)->len = (*out)->shadow ? len : 0;
    }
    return hr;
}

METHOD(HRESULT, d_CreateIndexBuffer, Dev8 *d, UINT len, DWORD usage, D3DFORMAT f, D3DPOOL pool, Res8 **out)
{
    IDirect3DIndexBuffer9 *b = NULL;
    HRESULT hr = IDirect3DDevice9_CreateIndexBuffer(DEV(d), len, usage, f, pool, &b, NULL);
    *out = SUCCEEDED(hr) ? wrap(d, b, K_IB) : NULL;
    return hr;
}

METHOD(HRESULT, d_CreateRenderTarget, Dev8 *d, UINT w, UINT h, D3DFORMAT f, D3DMULTISAMPLE_TYPE ms, BOOL lockable, Res8 **out)
{
    IDirect3DSurface9 *s = NULL;
    HRESULT hr = IDirect3DDevice9_CreateRenderTarget(DEV(d), w, h, f, ms, 0, lockable, &s, NULL);
    *out = SUCCEEDED(hr) ? wrap(d, s, K_SURFACE) : NULL;
    return hr;
}

METHOD(HRESULT, d_CreateDepthStencilSurface, Dev8 *d, UINT w, UINT h, D3DFORMAT f, D3DMULTISAMPLE_TYPE ms, Res8 **out)
{
    IDirect3DSurface9 *s = NULL;
    HRESULT hr = IDirect3DDevice9_CreateDepthStencilSurface(DEV(d), w, h, f, ms, 0, FALSE, &s, NULL);
    *out = SUCCEEDED(hr) ? wrap(d, s, K_SURFACE) : NULL;
    return hr;
}

METHOD(HRESULT, d_CreateImageSurface, Dev8 *d, UINT w, UINT h, D3DFORMAT f, Res8 **out)
{
    IDirect3DSurface9 *s = NULL;
    HRESULT hr = IDirect3DDevice9_CreateOffscreenPlainSurface(DEV(d), w, h, f, D3DPOOL_SYSTEMMEM, &s, NULL);
    *out = SUCCEEDED(hr) ? wrap(d, s, K_SURFACE) : NULL;
    return hr;
}

/* Row by row through locks: any pools, same format. */
static HRESULT copy_locked(IDirect3DSurface9 *src, const RECT *sr, IDirect3DSurface9 *dst, POINT dp, D3DFORMAT f)
{
    RECT dr = { dp.x, dp.y, dp.x + sr->right - sr->left, dp.y + sr->bottom - sr->top };
    D3DLOCKED_RECT ls, ld;
    if (FAILED(IDirect3DSurface9_LockRect(src, &ls, sr, D3DLOCK_READONLY))) return D3DERR_INVALIDCALL;
    if (FAILED(IDirect3DSurface9_LockRect(dst, &ld, &dr, 0))) { IDirect3DSurface9_UnlockRect(src); return D3DERR_INVALIDCALL; }
    BOOL dxt = f == D3DFMT_DXT1 || f == D3DFMT_DXT2 || f == D3DFMT_DXT3 || f == D3DFMT_DXT4 || f == D3DFMT_DXT5;
    UINT w = sr->right - sr->left, h = sr->bottom - sr->top;
    UINT rows = dxt ? (h + 3) / 4 : h, bytes = dxt ? format_size(f, w, 4, 1) : format_size(f, w, 1, 1);
    for (UINT y = 0; y < rows; y++)
        memcpy((BYTE *)ld.pBits + y * ld.Pitch, (BYTE *)ls.pBits + y * ls.Pitch, bytes);
    IDirect3DSurface9_UnlockRect(dst);
    IDirect3DSurface9_UnlockRect(src);
    return D3D_OK;
}

METHOD(HRESULT, d_CopyRects, Dev8 *d, Res8 *src8, const RECT *rects, UINT n, Res8 *dst8, const POINT *points)
{
    IDirect3DSurface9 *src = (IDirect3DSurface9 *)REAL(src8), *dst = (IDirect3DSurface9 *)REAL(dst8);
    if (!src || !dst) return D3DERR_INVALIDCALL;
    D3DSURFACE_DESC sd, dd;
    IDirect3DSurface9_GetDesc(src, &sd);
    IDirect3DSurface9_GetDesc(dst, &dd);
    log_debug("d3d: CopyRects %ux%u format %d pool %d -> %ux%u format %d pool %d, %u rects", sd.Width, sd.Height,
              sd.Format, sd.Pool, dd.Width, dd.Height, dd.Format, dd.Pool, n);
    if ((src == d->rt || dst == d->rt) && d->rw != d->gw)
        log_once("d3d: CopyRects with the back buffer, which is larger than the game believes: not handled");
    RECT whole = { 0, 0, (LONG)sd.Width, (LONG)sd.Height };
    if (!rects || !n) { rects = &whole; n = 1; points = NULL; }
    HRESULT hr = D3D_OK;
    for (UINT i = 0; i < n && SUCCEEDED(hr); i++) {
        const RECT *sr = &rects[i];
        POINT p = points ? points[i] : (POINT){ sr->left, sr->top };
        RECT dr = { p.x, p.y, p.x + sr->right - sr->left, p.y + sr->bottom - sr->top };
        if (sr->left < 0 || sr->top < 0 || sr->right > (LONG)sd.Width || sr->bottom > (LONG)sd.Height ||
            sr->right <= sr->left || sr->bottom <= sr->top || dr.left < 0 || dr.top < 0 ||
            dr.right > (LONG)dd.Width || dr.bottom > (LONG)dd.Height) {
            /* Direct3D 8 refuses it; copied, it would write past the destination */
            log_once("d3d: CopyRects of a rectangle that does not fit refused (%ux%u -> %ux%u)", sd.Width, sd.Height,
                     dd.Width, dd.Height);
            hr = D3DERR_INVALIDCALL;
            break;
        }
        if (sd.Pool == D3DPOOL_DEFAULT && dd.Pool == D3DPOOL_DEFAULT)
            hr = IDirect3DDevice9_StretchRect(DEV(d), src, sr, dst, &dr, D3DTEXF_NONE);
        else if (sd.Pool == D3DPOOL_SYSTEMMEM && dd.Pool == D3DPOOL_DEFAULT)
            hr = IDirect3DDevice9_UpdateSurface(DEV(d), src, sr, dst, &p);
        else if (sd.Pool == D3DPOOL_DEFAULT && dd.Pool == D3DPOOL_SYSTEMMEM && sd.Width == dd.Width && sd.Height == dd.Height)
            hr = IDirect3DDevice9_GetRenderTargetData(DEV(d), src, dst);
        else
            hr = copy_locked(src, sr, dst, p, sd.Format);
    }
    if (FAILED(hr)) log_once("d3d: CopyRects pools %d -> %d failed: %08lx", sd.Pool, dd.Pool, hr);
    return hr;
}

METHOD(HRESULT, d_UpdateTexture, Dev8 *d, Res8 *src, Res8 *dst)
{
    return IDirect3DDevice9_UpdateTexture(DEV(d), (IDirect3DBaseTexture9 *)REAL(src), (IDirect3DBaseTexture9 *)REAL(dst));
}

/* The picture the game drew, at the size of its back buffer, in a system memory surface (X8R8G8B8). */
static HRESULT read_picture(Dev8 *d, IDirect3DSurface9 **out)
{
    IDirect3DSurface9 *from = d->rt, *reduced = NULL;
    *out = NULL;
    if (!from) return D3DERR_INVALIDCALL;
    HRESULT hr = D3D_OK;
    if (d->resolve) {
        IDirect3DDevice9_StretchRect(DEV(d), d->rt, NULL, d->resolve, NULL, D3DTEXF_NONE);
        from = d->resolve;
    }
    if (d->rw != d->gw || d->rh != d->gh) {             /* our larger picture at the game's size */
        hr = IDirect3DDevice9_CreateRenderTarget(DEV(d), d->gw, d->gh, D3DFMT_X8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &reduced, NULL);
        if (SUCCEEDED(hr)) hr = IDirect3DDevice9_StretchRect(DEV(d), from, NULL, reduced, NULL, D3DTEXF_LINEAR);
        from = reduced;
    }
    if (SUCCEEDED(hr))
        hr = IDirect3DDevice9_CreateOffscreenPlainSurface(DEV(d), d->gw, d->gh, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, out, NULL);
    if (SUCCEEDED(hr)) hr = IDirect3DDevice9_GetRenderTargetData(DEV(d), from, *out);
    if (FAILED(hr) && *out) { IDirect3DSurface9_Release(*out); *out = NULL; }
    if (reduced) IDirect3DSurface9_Release(reduced);
    if (FAILED(hr)) log_once("d3d: reading the picture back failed: %08lx", hr);
    return hr;
}

/* The picture the game drew (A8R8G8B8, the size of its back buffer). */
METHOD(HRESULT, d_GetFrontBuffer, Dev8 *d, Res8 *dst8)
{
    IDirect3DSurface9 *dst = (IDirect3DSurface9 *)REAL(dst8), *tmp = NULL;
    if (!dst) return D3DERR_INVALIDCALL;
    D3DSURFACE_DESC dd;
    IDirect3DSurface9_GetDesc(dst, &dd);
    HRESULT hr = read_picture(d, &tmp);
    D3DLOCKED_RECT ls, ld;
    if (SUCCEEDED(hr) && SUCCEEDED(hr = IDirect3DSurface9_LockRect(tmp, &ls, NULL, D3DLOCK_READONLY))) {
        if (SUCCEEDED(hr = IDirect3DSurface9_LockRect(dst, &ld, NULL, 0))) {
            UINT w = min(dd.Width, d->gw), h = min(dd.Height, d->gh);
            for (UINT y = 0; y < h; y++) {
                const DWORD *s = (const DWORD *)((BYTE *)ls.pBits + y * ls.Pitch);
                DWORD *o = (DWORD *)((BYTE *)ld.pBits + y * ld.Pitch);
                for (UINT x = 0; x < w; x++) o[x] = s[x] | 0xff000000;
            }
            IDirect3DSurface9_UnlockRect(dst);
        }
        IDirect3DSurface9_UnlockRect(tmp);
    }
    if (tmp) IDirect3DSurface9_Release(tmp);
    return hr;
}

METHOD(HRESULT, d_SetRenderTarget, Dev8 *d, Res8 *rt, Res8 *zs)
{
    HRESULT hr = D3D_OK;
    if (rt) {
        hr = IDirect3DDevice9_SetRenderTarget(DEV(d), 0, (IDirect3DSurface9 *)REAL(rt));
        d->offscreen = SUCCEEDED(hr) && (IDirect3DSurface9 *)REAL(rt) != d->rt;
        if (d->offscreen) {
            D3DSURFACE_DESC sd;
            IDirect3DSurface9_GetDesc((IDirect3DSurface9 *)REAL(rt), &sd);
            log_once("d3d: drawing into a %ux%u texture", sd.Width, sd.Height);
        }
    }
    IDirect3DSurface9 *z = (IDirect3DSurface9 *)REAL(zs);
    if (z && !d->offscreen && d->ds && z != d->ds && d->rw != d->gw) {
        D3DSURFACE_DESC zd;                             /* a depth buffer of the game's size: ours instead */
        IDirect3DSurface9_GetDesc(z, &zd);
        if (zd.Width < d->rw || zd.Height < d->rh) {
            log_once("d3d: the game's %ux%u depth buffer with the back buffer: ours instead", zd.Width, zd.Height);
            z = d->ds;
        }
    }
    if (SUCCEEDED(hr)) hr = IDirect3DDevice9_SetDepthStencilSurface(DEV(d), z);
    return hr;
}

METHOD(HRESULT, d_GetRenderTarget, Dev8 *d, Res8 **out)
{
    IDirect3DSurface9 *s = NULL;
    HRESULT hr = IDirect3DDevice9_GetRenderTarget(DEV(d), 0, &s);
    *out = SUCCEEDED(hr) ? wrap(d, s, K_SURFACE) : NULL;
    return hr;
}

METHOD(HRESULT, d_GetDepthStencilSurface, Dev8 *d, Res8 **out)
{
    IDirect3DSurface9 *s = NULL;
    HRESULT hr = IDirect3DDevice9_GetDepthStencilSurface(DEV(d), &s);
    *out = SUCCEEDED(hr) ? wrap(d, s, K_SURFACE) : NULL;
    return hr;
}

METHOD(HRESULT, d_BeginScene, Dev8 *d)
{
    return IDirect3DDevice9_BeginScene(DEV(d));
}
METHOD(HRESULT, d_EndScene, Dev8 *d)
{
    return IDirect3DDevice9_EndScene(DEV(d));
}

METHOD(HRESULT, d_Clear, Dev8 *d, DWORD n, const D3DRECT *r, DWORD flags, D3DCOLOR c, float z, DWORD stencil)
{
    D3DRECT rs[16];
    if (r && n && n <= ARRAYSIZE(rs) && !d->offscreen && d->scale != 1.0f) {
        for (DWORD i = 0; i < n; i++) {
            RECT s = scaled_rect(d, r[i].x1, r[i].y1, r[i].x2, r[i].y2);
            rs[i] = (D3DRECT){ s.left, s.top, s.right, s.bottom };
        }
        r = rs;
    }
    return IDirect3DDevice9_Clear(DEV(d), n, r, flags, c, z, stencil);
}

METHOD(HRESULT, d_SetTransform, Dev8 *d, D3DTRANSFORMSTATETYPE t, const D3DMATRIX *m)
{
    static float last11, last22;
    static int logged;
    if (t == D3DTS_PROJECTION && g_log_level >= 2 && logged < 20 && (m->_11 != last11 || m->_22 != last22)) {
        logged++;
        last11 = m->_11;
        last22 = m->_22;
        log_line("d3d: projection _11 %g _22 %g (aspect %g) _33 %g _43 %g _34 %g", m->_11, m->_22,
                 m->_11 ? m->_22 / m->_11 : 0, m->_33, m->_43, m->_34);
    }
    return IDirect3DDevice9_SetTransform(DEV(d), t, m);
}
METHOD(HRESULT, d_GetTransform, Dev8 *d, D3DTRANSFORMSTATETYPE t, D3DMATRIX *m) { return IDirect3DDevice9_GetTransform(DEV(d), t, m); }
METHOD(HRESULT, d_MultiplyTransform, Dev8 *d, D3DTRANSFORMSTATETYPE t, const D3DMATRIX *m) { return IDirect3DDevice9_MultiplyTransform(DEV(d), t, m); }
METHOD(HRESULT, d_SetViewport, Dev8 *d, const D3DVIEWPORT9 *v)
{
    static D3DVIEWPORT9 last;
    static int logged;
    if (g_log_level >= 2 && logged < 20 && memcmp(&last, v, sizeof last)) {
        logged++;
        last = *v;
        log_line("d3d: viewport %lu,%lu %lux%lu z %g..%g", v->X, v->Y, v->Width, v->Height, v->MinZ, v->MaxZ);
    }
    if (d->offscreen || d->scale == 1.0f) return IDirect3DDevice9_SetViewport(DEV(d), v);
    D3DVIEWPORT9 w = *v;
    RECT r = scaled_rect(d, v->X, v->Y, v->X + v->Width, v->Y + v->Height);
    w.X = r.left;
    w.Y = r.top;
    w.Width = r.right - r.left;
    w.Height = r.bottom - r.top;
    return IDirect3DDevice9_SetViewport(DEV(d), &w);
}
METHOD(HRESULT, d_GetViewport, Dev8 *d, D3DVIEWPORT9 *v)
{
    HRESULT hr = IDirect3DDevice9_GetViewport(DEV(d), v);
    if (SUCCEEDED(hr) && !d->offscreen && d->scale != 1.0f) {
        DWORD x1 = (DWORD)((v->X + v->Width) / d->scale + 0.5f), y1 = (DWORD)((v->Y + v->Height) / d->scale + 0.5f);
        v->X = (DWORD)(v->X / d->scale + 0.5f);
        v->Y = (DWORD)(v->Y / d->scale + 0.5f);
        v->Width = x1 - v->X;
        v->Height = y1 - v->Y;
    }
    return hr;
}
METHOD(HRESULT, d_SetMaterial, Dev8 *d, const D3DMATERIAL9 *m) { return IDirect3DDevice9_SetMaterial(DEV(d), m); }
METHOD(HRESULT, d_GetMaterial, Dev8 *d, D3DMATERIAL9 *m) { return IDirect3DDevice9_GetMaterial(DEV(d), m); }
METHOD(HRESULT, d_SetLight, Dev8 *d, DWORD i, const D3DLIGHT9 *l) { return IDirect3DDevice9_SetLight(DEV(d), i, l); }
METHOD(HRESULT, d_GetLight, Dev8 *d, DWORD i, D3DLIGHT9 *l) { return IDirect3DDevice9_GetLight(DEV(d), i, l); }
METHOD(HRESULT, d_LightEnable, Dev8 *d, DWORD i, BOOL on) { return IDirect3DDevice9_LightEnable(DEV(d), i, on); }
METHOD(HRESULT, d_GetLightEnable, Dev8 *d, DWORD i, BOOL *on) { return IDirect3DDevice9_GetLightEnable(DEV(d), i, on); }
METHOD(HRESULT, d_SetClipPlane, Dev8 *d, DWORD i, const float *p) { return IDirect3DDevice9_SetClipPlane(DEV(d), i, p); }
METHOD(HRESULT, d_GetClipPlane, Dev8 *d, DWORD i, float *p) { return IDirect3DDevice9_GetClipPlane(DEV(d), i, p); }

METHOD(HRESULT, d_SetRenderState, Dev8 *d, D3DRENDERSTATETYPE s, DWORD v)
{
    switch ((int)s) {
    case D3DRS8_LINEPATTERN: case D3DRS8_ZVISIBLE: case D3DRS8_PATCHSEGMENTS:
        d->rs8[s] = v;
        return D3D_OK;
    case D3DRS8_EDGEANTIALIAS:
        d->rs8[s] = v;
        return IDirect3DDevice9_SetRenderState(DEV(d), D3DRS_ANTIALIASEDLINEENABLE, v);
    case D3DRS8_ZBIAS: {
        d->rs8[s] = v;
        float bias = (float)(int)v * -0.000005f;
        return IDirect3DDevice9_SetRenderState(DEV(d), D3DRS_DEPTHBIAS, *(DWORD *)&bias);
    }
    case D3DRS8_SOFTWAREVERTEXPROCESSING:
        d->rs8[s] = v;
        return IDirect3DDevice9_SetSoftwareVertexProcessing(DEV(d), v);
    }
    return IDirect3DDevice9_SetRenderState(DEV(d), s, v);
}

METHOD(HRESULT, d_GetRenderState, Dev8 *d, D3DRENDERSTATETYPE s, DWORD *v)
{
    switch ((int)s) {
    case D3DRS8_LINEPATTERN: case D3DRS8_ZVISIBLE: case D3DRS8_PATCHSEGMENTS: case D3DRS8_EDGEANTIALIAS:
    case D3DRS8_ZBIAS: case D3DRS8_SOFTWAREVERTEXPROCESSING:
        *v = d->rs8[s];
        return D3D_OK;
    }
    return IDirect3DDevice9_GetRenderState(DEV(d), s, v);
}

METHOD(HRESULT, d_BeginStateBlock, Dev8 *d) { return IDirect3DDevice9_BeginStateBlock(DEV(d)); }

METHOD(HRESULT, d_EndStateBlock, Dev8 *d, DWORD *token)
{
    IDirect3DStateBlock9 *sb = NULL;
    HRESULT hr = IDirect3DDevice9_EndStateBlock(DEV(d), &sb);
    *token = (DWORD)(UINT_PTR)sb;
    return hr;
}

METHOD(HRESULT, d_ApplyStateBlock, Dev8 *d, DWORD token)
{
    return token ? IDirect3DStateBlock9_Apply((IDirect3DStateBlock9 *)(UINT_PTR)token) : D3DERR_INVALIDCALL;
}

METHOD(HRESULT, d_CaptureStateBlock, Dev8 *d, DWORD token)
{
    return token ? IDirect3DStateBlock9_Capture((IDirect3DStateBlock9 *)(UINT_PTR)token) : D3DERR_INVALIDCALL;
}

METHOD(HRESULT, d_DeleteStateBlock, Dev8 *d, DWORD token)
{
    if (token) IDirect3DStateBlock9_Release((IDirect3DStateBlock9 *)(UINT_PTR)token);
    return D3D_OK;
}

METHOD(HRESULT, d_CreateStateBlock, Dev8 *d, D3DSTATEBLOCKTYPE type, DWORD *token)
{
    IDirect3DStateBlock9 *sb = NULL;
    HRESULT hr = IDirect3DDevice9_CreateStateBlock(DEV(d), type, &sb);
    *token = (DWORD)(UINT_PTR)sb;
    return hr;
}

METHOD(HRESULT, d_SetClipStatus, Dev8 *d, const D3DCLIPSTATUS9 *s) { return IDirect3DDevice9_SetClipStatus(DEV(d), s); }
METHOD(HRESULT, d_GetClipStatus, Dev8 *d, D3DCLIPSTATUS9 *s) { return IDirect3DDevice9_GetClipStatus(DEV(d), s); }

METHOD(HRESULT, d_GetTexture, Dev8 *d, DWORD stage, Res8 **out)
{
    IDirect3DBaseTexture9 *t = NULL;
    HRESULT hr = IDirect3DDevice9_GetTexture(DEV(d), stage, &t);
    *out = SUCCEEDED(hr) && t ? wrap(d, t, kind_of(t)) : NULL;
    return hr;
}

METHOD(HRESULT, d_SetTexture, Dev8 *d, DWORD stage, Res8 *t)
{
    return IDirect3DDevice9_SetTexture(DEV(d), stage, (IDirect3DBaseTexture9 *)REAL(t));
}

/* Direct3D 8 texture stage states that are sampler states in Direct3D 9, or 0. */
static D3DSAMPLERSTATETYPE sampler_state(DWORD t)
{
    switch (t) {
    case D3DTSS8_ADDRESSU: return D3DSAMP_ADDRESSU;
    case D3DTSS8_ADDRESSV: return D3DSAMP_ADDRESSV;
    case D3DTSS8_ADDRESSW: return D3DSAMP_ADDRESSW;
    case D3DTSS8_BORDERCOLOR: return D3DSAMP_BORDERCOLOR;
    case D3DTSS8_MAGFILTER: return D3DSAMP_MAGFILTER;
    case D3DTSS8_MINFILTER: return D3DSAMP_MINFILTER;
    case D3DTSS8_MIPFILTER: return D3DSAMP_MIPFILTER;
    case D3DTSS8_MIPMAPLODBIAS: return D3DSAMP_MIPMAPLODBIAS;
    case D3DTSS8_MAXMIPLEVEL: return D3DSAMP_MAXMIPLEVEL;
    case D3DTSS8_MAXANISOTROPY: return D3DSAMP_MAXANISOTROPY;
    }
    return 0;
}

METHOD(HRESULT, d_GetTextureStageState, Dev8 *d, DWORD stage, D3DTEXTURESTAGESTATETYPE t, DWORD *v)
{
    D3DSAMPLERSTATETYPE s = sampler_state(t);
    return s ? IDirect3DDevice9_GetSamplerState(DEV(d), stage, s, v) : IDirect3DDevice9_GetTextureStageState(DEV(d), stage, t, v);
}

METHOD(HRESULT, d_SetTextureStageState, Dev8 *d, DWORD stage, D3DTEXTURESTAGESTATETYPE t, DWORD v)
{
    D3DSAMPLERSTATETYPE s = sampler_state(t);
    if (!s) return IDirect3DDevice9_SetTextureStageState(DEV(d), stage, t, v);
    if (g_display.anisotropy > 1 && s == D3DSAMP_MINFILTER && v == D3DTEXF_LINEAR) {
        /* [display] anisotropy: textures seen at a slant stay sharp */
        IDirect3DDevice9_SetSamplerState(DEV(d), stage, D3DSAMP_MAXANISOTROPY, g_display.anisotropy);
        v = D3DTEXF_ANISOTROPIC;
    }
    if (g_display.anisotropy > 1 && s == D3DSAMP_MAXANISOTROPY) return D3D_OK;
    return IDirect3DDevice9_SetSamplerState(DEV(d), stage, s, v);
}

METHOD(HRESULT, d_ValidateDevice, Dev8 *d, DWORD *passes) { return IDirect3DDevice9_ValidateDevice(DEV(d), passes); }
METHOD(HRESULT, d_GetInfo, Dev8 *d, DWORD id, void *data, DWORD size) { return S_FALSE; }
METHOD(HRESULT, d_SetPaletteEntries, Dev8 *d, UINT n, const PALETTEENTRY *e) { return IDirect3DDevice9_SetPaletteEntries(DEV(d), n, e); }
METHOD(HRESULT, d_GetPaletteEntries, Dev8 *d, UINT n, PALETTEENTRY *e) { return IDirect3DDevice9_GetPaletteEntries(DEV(d), n, e); }
METHOD(HRESULT, d_SetCurrentTexturePalette, Dev8 *d, UINT n) { return IDirect3DDevice9_SetCurrentTexturePalette(DEV(d), n); }
METHOD(HRESULT, d_GetCurrentTexturePalette, Dev8 *d, UINT *n) { return IDirect3DDevice9_GetCurrentTexturePalette(DEV(d), n); }

static UINT prim_vertices(D3DPRIMITIVETYPE t, UINT count)
{
    switch (t) {
    case D3DPT_POINTLIST: return count;
    case D3DPT_LINELIST: return count * 2;
    case D3DPT_LINESTRIP: return count + 1;
    case D3DPT_TRIANGLELIST: return count * 3;
    default: return count + 2;          /* strips and fans */
    }
}

/* Screen-space vertices from the game's memory, in a copy changed where needed (NULL when nothing changes):
   - z and rhw made valid: garbage there (NaN at times) made old drivers do nothing, today's drop the triangles.
   - x and y in the pixels of our larger picture (Dev8.scale). */
static const void *fix_screen(Dev8 *d, const void *data, UINT n, UINT stride)
{
    static BYTE *buf;
    static UINT size;
    if ((d->vshader & 1) || (d->vshader & D3DFVF_POSITION_MASK) != D3DFVF_XYZRHW || stride < 16 || !n) return NULL;
    BOOL scaled = !d->offscreen && d->scale != 1.0f, bad = FALSE;
    const BYTE *v = data;
    for (UINT i = 0; i < n && !bad; i++, v += stride) {
        const float *f = (const float *)v;
        if (!(f[2] >= 0.0f && f[2] <= 1.0f && f[3] > 0.0f && f[3] < 1e30f)) bad = TRUE;
    }
    if (!bad && !scaled) return NULL;
    log_once("d3d: screen-space vertices in use");
    if (size < n * stride) {
        free(buf);
        size = n * stride * 2;
        buf = malloc(size);
    }
    memcpy(buf, data, n * stride);
    BYTE *w = buf;
    for (UINT i = 0; i < n; i++, w += stride) {
        float *f = (float *)w;
        if (!(f[2] >= 0.0f)) f[2] = 0.0f;
        else if (f[2] > 1.0f) f[2] = 1.0f;
        if (!(f[3] > 0.0f && f[3] < 1e30f)) f[3] = 1.0f;
        if (scaled) { f[0] *= d->scale; f[1] *= d->scale; }
    }
    if (bad) log_once("d3d: screen-space vertices with an invalid z or rhw: made valid");
    return buf;
}

/* The same for the vertices a draw takes from a screen-space buffer: changed from its copy into the buffer itself.
   Drawing over vertices in use is harmless, since every draw of them writes the same. */
static void fix_buffer(Dev8 *d, INT first, UINT n)
{
    Res8 *vb = d->stream0;
    UINT stride = d->stride0;
    if (!vb || !vb->shadow || !stride || first < 0 || (UINT64)(first + n) * stride > vb->len) return;
    const void *fixed = fix_screen(d, vb->shadow + first * stride, n, stride);
    void *p;
    if (fixed && SUCCEEDED(IDirect3DVertexBuffer9_Lock((IDirect3DVertexBuffer9 *)vb->real, first * stride, n * stride, &p,
                                                        D3DLOCK_NOOVERWRITE))) {
        memcpy(p, fixed, n * stride);
        IDirect3DVertexBuffer9_Unlock((IDirect3DVertexBuffer9 *)vb->real);
    }
}

/* HP3_LOG_LEVEL=2: each kind of draw call once. Counts them all for the frame rate's line. */
static void log_draw(Dev8 *d, const char *how, D3DPRIMITIVETYPE t, UINT count, UINT stride, UINT nverts)
{
    static DWORD seen[512];
    static int nseen;
    g_draws++;
    if (g_log_level < 2) return;
    DWORD key = (DWORD)(UINT_PTR)how * 31 + t * 7919 + count * 104729 + stride * 13 + d->vshader * 17 + nverts * 3;
    for (int i = 0; i < nseen; i++) if (seen[i] == key) return;
    if (nseen < ARRAYSIZE(seen)) seen[nseen++] = key; else return;
    DWORD cull = 0, z = 0, lit = 0, ab = 0;
    IDirect3DDevice9_GetRenderState(DEV(d), D3DRS_CULLMODE, &cull);
    IDirect3DDevice9_GetRenderState(DEV(d), D3DRS_ZENABLE, &z);
    IDirect3DDevice9_GetRenderState(DEV(d), D3DRS_LIGHTING, &lit);
    IDirect3DDevice9_GetRenderState(DEV(d), D3DRS_ALPHABLENDENABLE, &ab);
    log_debug("d3d: draw %s type %d count %u verts %u stride %u shader %lx; cull %lu z %lu lighting %lu blend %lu", how, t,
              count, nverts, stride, d->vshader, cull, z, lit, ab);
}

METHOD(HRESULT, d_DrawPrimitive, Dev8 *d, D3DPRIMITIVETYPE t, UINT start, UINT count)
{
    log_draw(d, "DP", t, count, 0, start);
    fix_buffer(d, start, prim_vertices(t, count));
    return IDirect3DDevice9_DrawPrimitive(DEV(d), t, start, count);
}

METHOD(HRESULT, d_DrawIndexedPrimitive, Dev8 *d, D3DPRIMITIVETYPE t, UINT min_index, UINT nverts, UINT start, UINT count)
{
    log_draw(d, "DIP", t, count, d->base_vertex, nverts);
    fix_buffer(d, d->base_vertex + min_index, nverts);
    return IDirect3DDevice9_DrawIndexedPrimitive(DEV(d), t, d->base_vertex, min_index, nverts, start, count);
}

METHOD(HRESULT, d_DrawPrimitiveUP, Dev8 *d, D3DPRIMITIVETYPE t, UINT count, const void *data, UINT stride)
{
    log_draw(d, "DPUP", t, count, stride, 0);
    const void *fixed = fix_screen(d, data, prim_vertices(t, count), stride);
    return IDirect3DDevice9_DrawPrimitiveUP(DEV(d), t, count, fixed ? fixed : data, stride);
}

METHOD(HRESULT, d_DrawIndexedPrimitiveUP, Dev8 *d, D3DPRIMITIVETYPE t, UINT min_index, UINT nverts, UINT count,
       const void *indices, D3DFORMAT f, const void *data, UINT stride)
{
    log_draw(d, "DIPUP", t, count, stride, nverts);
    const void *fixed = fix_screen(d, data, min_index + nverts, stride);
    return IDirect3DDevice9_DrawIndexedPrimitiveUP(DEV(d), t, min_index, nverts, count, indices, f, fixed ? fixed : data, stride);
}

METHOD(HRESULT, d_ProcessVertices, Dev8 *d, UINT src, UINT dst, UINT count, Res8 *vb, DWORD flags)
{
    return IDirect3DDevice9_ProcessVertices(DEV(d), src, dst, count, (IDirect3DVertexBuffer9 *)REAL(vb), NULL, flags);
}

/* ---- shaders ---- */

/* Direct3D 8 declaration register -> Direct3D 9 usage and index */
static void reg_usage(DWORD reg, BYTE *usage, BYTE *index)
{
    static const BYTE U[17] = { D3DDECLUSAGE_POSITION, D3DDECLUSAGE_BLENDWEIGHT, D3DDECLUSAGE_BLENDINDICES,
        D3DDECLUSAGE_NORMAL, D3DDECLUSAGE_PSIZE, D3DDECLUSAGE_COLOR, D3DDECLUSAGE_COLOR, D3DDECLUSAGE_TEXCOORD,
        D3DDECLUSAGE_TEXCOORD, D3DDECLUSAGE_TEXCOORD, D3DDECLUSAGE_TEXCOORD, D3DDECLUSAGE_TEXCOORD,
        D3DDECLUSAGE_TEXCOORD, D3DDECLUSAGE_TEXCOORD, D3DDECLUSAGE_TEXCOORD, D3DDECLUSAGE_POSITION, D3DDECLUSAGE_NORMAL };
    static const BYTE I[17] = { 0, 0, 0, 0, 0, 0, 1, 0, 1, 2, 3, 4, 5, 6, 7, 1, 1 };
    if (reg < 17) { *usage = U[reg]; *index = I[reg]; }
    else { *usage = D3DDECLUSAGE_TEXCOORD; *index = (BYTE)(reg - 9); }
}

static const BYTE TYPE_SIZE[] = { 4, 8, 12, 16, 4, 4, 4, 8 };

METHOD(HRESULT, d_CreateVertexShader, Dev8 *d, const DWORD *decl, const DWORD *func, DWORD *handle, DWORD usage)
{
    D3DVERTEXELEMENT9 el[64];
    DWORD regs[64];
    int n = 0;
    WORD stream = 0, offset = 0;
    VShader *s = calloc(1, sizeof *s);
    const DWORD *t = decl;
    for (; *t != 0xffffffff && n < 63; t++) {
        DWORD kind = *t >> 29;
        if (kind == 1) { stream = (WORD)(*t & 0xf); offset = 0; }                  /* D3DVSD_STREAM */
        else if (kind == 2 && !(*t & 0x10000000)) {                               /* D3DVSD_REG */
            DWORD type = (*t >> 16) & 0xf, reg = *t & 0x1f;
            el[n].Stream = stream;
            el[n].Offset = offset;
            el[n].Type = (BYTE)type;
            el[n].Method = D3DDECLMETHOD_DEFAULT;
            reg_usage(reg, &el[n].Usage, &el[n].UsageIndex);
            regs[n++] = reg;
            offset += type < 8 ? TYPE_SIZE[type] : 4;
        } else if (kind == 2) offset += (WORD)(((*t >> 16) & 0xf) * 4);            /* D3DVSD_SKIP */
        else if (kind == 4) {                                                       /* D3DVSD_CONST */
            DWORD count = (*t >> 25) & 0xf;
            s->const_reg = *t & 0x7f;
            s->const_count = count;
            s->consts = malloc(count * 16);
            memcpy(s->consts, t + 1, count * 16);
            t += count * 4;
        } else if (kind == 3) log_once("d3d: vertex shader tessellator token ignored");
    }
    el[n] = (D3DVERTEXELEMENT9)D3DDECL_END();
    s->ntokens = (DWORD)(t - decl) + 1;
    s->tokens = malloc(s->ntokens * 4);
    memcpy(s->tokens, decl, s->ntokens * 4);
    HRESULT hr = IDirect3DDevice9_CreateVertexDeclaration(DEV(d), el, &s->decl);
    if (SUCCEEDED(hr) && func) {
        /* Direct3D 9 wants the inputs declared (dcl) also in vs_1_1: one dcl per declaration register */
        DWORD len = 1;
        while (func[len] != 0x0000ffff) len++;
        len++;
        s->nfunc = len;
        s->func = malloc(len * 4);
        memcpy(s->func, func, len * 4);
        DWORD *code = malloc((len + n * 3) * 4), k = 0;
        code[k++] = D3DVS_VERSION(1, 1);
        for (int i = 0; i < n; i++) {
            code[k++] = D3DSIO_DCL;
            code[k++] = 0x80000000 | el[i].Usage | ((DWORD)el[i].UsageIndex << 16);
            code[k++] = 0x80000000 | (D3DSPR_INPUT << D3DSP_REGTYPE_SHIFT) | D3DSP_WRITEMASK_ALL | regs[i];
        }
        memcpy(code + k, func + 1, (len - 1) * 4);
        hr = IDirect3DDevice9_CreateVertexShader(DEV(d), code, &s->vs);
        free(code);
        log_line("d3d: vertex shader with %d inputs, %lu tokens: %08lx", n, len, hr);
    }
    if (FAILED(hr)) {
        log_line("d3d: CreateVertexShader failed: %08lx", hr);
        if (s->decl) IDirect3DVertexDeclaration9_Release(s->decl);
        free(s->tokens); free(s->func); free(s->consts); free(s);
        *handle = 0;
        return hr;
    }
    *handle = (DWORD)(UINT_PTR)s | 1;
    return D3D_OK;
}

#define VSHADER(h) ((VShader *)(UINT_PTR)((h) & ~1u))

METHOD(HRESULT, d_SetVertexShader, Dev8 *d, DWORD h)
{
    d->vshader = h;
    if (!(h & 1)) {
        IDirect3DDevice9_SetVertexShader(DEV(d), NULL);
        return IDirect3DDevice9_SetFVF(DEV(d), h);
    }
    VShader *s = VSHADER(h);
    IDirect3DDevice9_SetVertexDeclaration(DEV(d), s->decl);
    if (s->consts) IDirect3DDevice9_SetVertexShaderConstantF(DEV(d), s->const_reg, s->consts, s->const_count);
    return IDirect3DDevice9_SetVertexShader(DEV(d), s->vs);
}

METHOD(HRESULT, d_GetVertexShader, Dev8 *d, DWORD *h) { *h = d->vshader; return D3D_OK; }

METHOD(HRESULT, d_DeleteVertexShader, Dev8 *d, DWORD h)
{
    if (!(h & 1)) return D3DERR_INVALIDCALL;
    VShader *s = VSHADER(h);
    if (d->vshader == h) {
        IDirect3DDevice9_SetVertexShader(DEV(d), NULL);
        IDirect3DDevice9_SetVertexDeclaration(DEV(d), NULL);
        d->vshader = 0;
    }
    if (s->vs) IDirect3DVertexShader9_Release(s->vs);
    if (s->decl) IDirect3DVertexDeclaration9_Release(s->decl);
    free(s->tokens); free(s->func); free(s->consts); free(s);
    return D3D_OK;
}

METHOD(HRESULT, d_SetVertexShaderConstant, Dev8 *d, DWORD reg, const void *data, DWORD count)
{
    return IDirect3DDevice9_SetVertexShaderConstantF(DEV(d), reg, data, count);
}

METHOD(HRESULT, d_GetVertexShaderConstant, Dev8 *d, DWORD reg, void *data, DWORD count)
{
    return IDirect3DDevice9_GetVertexShaderConstantF(DEV(d), reg, data, count);
}

static HRESULT copy_out(const DWORD *src, DWORD n, void *data, DWORD *size)
{
    if (!src) return D3DERR_INVALIDCALL;
    if (data && *size < n * 4) { *size = n * 4; return D3DERR_MOREDATA; }
    if (data) memcpy(data, src, n * 4);
    *size = n * 4;
    return D3D_OK;
}

METHOD(HRESULT, d_GetVertexShaderDeclaration, Dev8 *d, DWORD h, void *data, DWORD *size)
{
    return h & 1 ? copy_out(VSHADER(h)->tokens, VSHADER(h)->ntokens, data, size) : D3DERR_INVALIDCALL;
}

METHOD(HRESULT, d_GetVertexShaderFunction, Dev8 *d, DWORD h, void *data, DWORD *size)
{
    return h & 1 ? copy_out(VSHADER(h)->func, VSHADER(h)->nfunc, data, size) : D3DERR_INVALIDCALL;
}

METHOD(HRESULT, d_SetStreamSource, Dev8 *d, UINT n, Res8 *vb, UINT stride)
{
    if (n == 0) {
        d->stream0 = vb;
        d->stride0 = stride;
    }
    return IDirect3DDevice9_SetStreamSource(DEV(d), n, (IDirect3DVertexBuffer9 *)REAL(vb), 0, stride);
}

METHOD(HRESULT, d_GetStreamSource, Dev8 *d, UINT n, Res8 **vb, UINT *stride)
{
    IDirect3DVertexBuffer9 *b = NULL;
    UINT off;
    HRESULT hr = IDirect3DDevice9_GetStreamSource(DEV(d), n, &b, &off, stride);
    *vb = SUCCEEDED(hr) && b ? wrap(d, b, K_VB) : NULL;
    return hr;
}

METHOD(HRESULT, d_SetIndices, Dev8 *d, Res8 *ib, UINT base)
{
    d->base_vertex = base;
    return IDirect3DDevice9_SetIndices(DEV(d), (IDirect3DIndexBuffer9 *)REAL(ib));
}

METHOD(HRESULT, d_GetIndices, Dev8 *d, Res8 **ib, UINT *base)
{
    IDirect3DIndexBuffer9 *b = NULL;
    HRESULT hr = IDirect3DDevice9_GetIndices(DEV(d), &b);
    *ib = SUCCEEDED(hr) && b ? wrap(d, b, K_IB) : NULL;
    *base = d->base_vertex;
    return hr;
}

METHOD(HRESULT, d_CreatePixelShader, Dev8 *d, const DWORD *func, DWORD *handle)
{
    PShader *s = calloc(1, sizeof *s);
    DWORD len = 1;
    while (func[len] != 0x0000ffff) len++;
    s->nfunc = ++len;
    s->func = malloc(len * 4);
    memcpy(s->func, func, len * 4);
    HRESULT hr = IDirect3DDevice9_CreatePixelShader(DEV(d), func, &s->ps);
    log_line("d3d: pixel shader version %08lx, %lu tokens: %08lx", func[0], len, hr);
    if (FAILED(hr)) { free(s->func); free(s); *handle = 0; return hr; }
    *handle = (DWORD)(UINT_PTR)s;
    return D3D_OK;
}

METHOD(HRESULT, d_SetPixelShader, Dev8 *d, DWORD h)
{
    d->pshader = h;
    return IDirect3DDevice9_SetPixelShader(DEV(d), h ? ((PShader *)(UINT_PTR)h)->ps : NULL);
}

METHOD(HRESULT, d_GetPixelShader, Dev8 *d, DWORD *h) { *h = d->pshader; return D3D_OK; }

METHOD(HRESULT, d_DeletePixelShader, Dev8 *d, DWORD h)
{
    PShader *s = (PShader *)(UINT_PTR)h;
    if (!s) return D3DERR_INVALIDCALL;
    if (d->pshader == h) { IDirect3DDevice9_SetPixelShader(DEV(d), NULL); d->pshader = 0; }
    IDirect3DPixelShader9_Release(s->ps);
    free(s->func);
    free(s);
    return D3D_OK;
}

METHOD(HRESULT, d_SetPixelShaderConstant, Dev8 *d, DWORD reg, const void *data, DWORD count)
{
    return IDirect3DDevice9_SetPixelShaderConstantF(DEV(d), reg, data, count);
}

METHOD(HRESULT, d_GetPixelShaderConstant, Dev8 *d, DWORD reg, void *data, DWORD count)
{
    return IDirect3DDevice9_GetPixelShaderConstantF(DEV(d), reg, data, count);
}

METHOD(HRESULT, d_GetPixelShaderFunction, Dev8 *d, DWORD h, void *data, DWORD *size)
{
    return h ? copy_out(((PShader *)(UINT_PTR)h)->func, ((PShader *)(UINT_PTR)h)->nfunc, data, size) : D3DERR_INVALIDCALL;
}

METHOD(HRESULT, d_DrawRectPatch, Dev8 *d, UINT h, const float *segs, const D3DRECTPATCH_INFO *info)
{
    return IDirect3DDevice9_DrawRectPatch(DEV(d), h, segs, info);
}

METHOD(HRESULT, d_DrawTriPatch, Dev8 *d, UINT h, const float *segs, const D3DTRIPATCH_INFO *info)
{
    return IDirect3DDevice9_DrawTriPatch(DEV(d), h, segs, info);
}

METHOD(HRESULT, d_DeletePatch, Dev8 *d, UINT h) { return IDirect3DDevice9_DeletePatch(DEV(d), h); }

static const void *const VT_DEV8[] = {
    d_QueryInterface, d_AddRef, d_Release, d_TestCooperativeLevel, d_GetAvailableTextureMem,
    d_ResourceManagerDiscardBytes, d_GetDirect3D, d_GetDeviceCaps, d_GetDisplayMode, d_GetCreationParameters,
    d_SetCursorProperties, d_SetCursorPosition, d_ShowCursor, d_CreateAdditionalSwapChain, d_Reset, d_Present,
    d_GetBackBuffer, d_GetRasterStatus, d_SetGammaRamp, d_GetGammaRamp, d_CreateTexture, d_CreateVolumeTexture,
    d_CreateCubeTexture, d_CreateVertexBuffer, d_CreateIndexBuffer, d_CreateRenderTarget, d_CreateDepthStencilSurface,
    d_CreateImageSurface, d_CopyRects, d_UpdateTexture, d_GetFrontBuffer, d_SetRenderTarget, d_GetRenderTarget,
    d_GetDepthStencilSurface, d_BeginScene, d_EndScene, d_Clear, d_SetTransform, d_GetTransform, d_MultiplyTransform,
    d_SetViewport, d_GetViewport, d_SetMaterial, d_GetMaterial, d_SetLight, d_GetLight, d_LightEnable,
    d_GetLightEnable, d_SetClipPlane, d_GetClipPlane, d_SetRenderState, d_GetRenderState, d_BeginStateBlock,
    d_EndStateBlock, d_ApplyStateBlock, d_CaptureStateBlock, d_DeleteStateBlock, d_CreateStateBlock,
    d_SetClipStatus, d_GetClipStatus, d_GetTexture, d_SetTexture, d_GetTextureStageState, d_SetTextureStageState,
    d_ValidateDevice, d_GetInfo, d_SetPaletteEntries, d_GetPaletteEntries, d_SetCurrentTexturePalette,
    d_GetCurrentTexturePalette, d_DrawPrimitive, d_DrawIndexedPrimitive, d_DrawPrimitiveUP, d_DrawIndexedPrimitiveUP,
    d_ProcessVertices, d_CreateVertexShader, d_SetVertexShader, d_GetVertexShader, d_DeleteVertexShader,
    d_SetVertexShaderConstant, d_GetVertexShaderConstant, d_GetVertexShaderDeclaration, d_GetVertexShaderFunction,
    d_SetStreamSource, d_GetStreamSource, d_SetIndices, d_GetIndices, d_CreatePixelShader, d_SetPixelShader,
    d_GetPixelShader, d_DeletePixelShader, d_SetPixelShaderConstant, d_GetPixelShaderConstant,
    d_GetPixelShaderFunction, d_DrawRectPatch, d_DrawTriPatch, d_DeletePatch,
};

/* ---- IDirect3D8 ---- */


METHOD(HRESULT, i_QueryInterface, D3D8 *i, REFIID iid, void **out)
{
    *out = i;
    InterlockedIncrement(&i->ref);
    return S_OK;
}

METHOD(ULONG, i_AddRef, D3D8 *i) { return InterlockedIncrement(&i->ref); }

METHOD(ULONG, i_Release, D3D8 *i)
{
    LONG n = InterlockedDecrement(&i->ref);
    if (n == 0) IDirect3D9_Release(i->d3d9);   /* the structure stays, like the device's */
    return n;
}

METHOD(HRESULT, i_RegisterSoftwareDevice, D3D8 *i, void *fn) { return IDirect3D9_RegisterSoftwareDevice(i->d3d9, fn); }
METHOD(UINT, i_GetAdapterCount, D3D8 *i) { return IDirect3D9_GetAdapterCount(i->d3d9); }

METHOD(HRESULT, i_GetAdapterIdentifier, D3D8 *i, UINT a, DWORD flags, D3DADAPTER_IDENTIFIER8 *id)
{
    D3DADAPTER_IDENTIFIER9 id9;
    HRESULT hr = IDirect3D9_GetAdapterIdentifier(i->d3d9, a, flags & ~2u, &id9);   /* D3DENUM_NO_WHQL_LEVEL in 8 */
    if (FAILED(hr)) return hr;
    memcpy(id->Driver, id9.Driver, sizeof id->Driver);
    memcpy(id->Description, id9.Description, sizeof id->Description);
    id->DriverVersion = id9.DriverVersion;
    id->VendorId = id9.VendorId;
    id->DeviceId = id9.DeviceId;
    id->SubSysId = id9.SubSysId;
    id->Revision = id9.Revision;
    id->DeviceIdentifier = id9.DeviceIdentifier;
    id->WHQLLevel = id9.WHQLLevel;
    return D3D_OK;
}

/* The display modes the game sees: every size of the monitor's (640x480 and up) once, at the desktop's refresh rate
   when the monitor has it, and the port's game size, each in 32 and in 16 bits. base.cmo looks its size up in this
   list at 16 bits (TT List ScreenModes, then TT Change ScreenMode with the index found): the cards of 2004 had every
   mode in both, Windows 10/11 lists no 16-bit modes, and a size not found left the game on a black screen. The port
   draws in 32 bits whatever the game asks. */
static D3DDISPLAYMODE *g_modes;
static UINT g_nmodes;

static UINT g_desk_hz;

/* a size once (both formats): at the desktop's refresh rate if the monitor has it there, else its highest */
static void add_mode(UINT *n, UINT w, UINT h, UINT hz)
{
    for (UINT k = 0; k < *n; k += 2)
        if (g_modes[k].Width == w && g_modes[k].Height == h) {
            if (g_modes[k].RefreshRate != g_desk_hz && (hz == g_desk_hz || hz > g_modes[k].RefreshRate))
                g_modes[k].RefreshRate = g_modes[k + 1].RefreshRate = hz;
            return;
        }
    g_modes[(*n)++] = (D3DDISPLAYMODE){ w, h, hz, D3DFMT_X8R8G8B8 };
    g_modes[(*n)++] = (D3DDISPLAYMODE){ w, h, hz, D3DFMT_R5G6B5 };
}

static int cmp_mode(const void *a, const void *b)
{
    const D3DDISPLAYMODE *x = a, *y = b;
    if (x->Format != y->Format) return x->Format == D3DFMT_R5G6B5 ? -1 : 1;   /* 16 bits first, as cards listed them */
    if (x->Width != y->Width) return x->Width < y->Width ? -1 : 1;
    return x->Height < y->Height ? -1 : x->Height > y->Height;
}

static void list_modes(D3D8 *i)
{
    if (g_modes) return;
    UINT total = IDirect3D9_GetAdapterModeCount(i->d3d9, 0, D3DFMT_X8R8G8B8);
    g_modes = calloc(2 * total + 2, sizeof *g_modes);
    D3DDISPLAYMODE desk = { 0 };
    IDirect3D9_GetAdapterDisplayMode(i->d3d9, 0, &desk);
    g_desk_hz = desk.RefreshRate ? desk.RefreshRate : 60;
    UINT n = 0;
    for (UINT k = 0; k < total; k++) {
        D3DDISPLAYMODE m;
        if (FAILED(IDirect3D9_EnumAdapterModes(i->d3d9, 0, D3DFMT_X8R8G8B8, k, &m)) || m.Width < 640 || m.Height < 480)
            continue;
        add_mode(&n, m.Width, m.Height, m.RefreshRate);
    }
    if (g_display.game_width > 0 && g_display.mode != MODE_EXCLUSIVE)
        add_mode(&n, g_display.game_width, g_display.game_height, g_desk_hz);
    qsort(g_modes, n, sizeof *g_modes, cmp_mode);
    g_nmodes = n;
    log_line("d3d: %u display modes listed", g_nmodes);
    for (UINT k = 0; k < g_nmodes; k++)
        log_debug("d3d:   mode %u: %ux%u %uHz format %d", k, g_modes[k].Width, g_modes[k].Height, g_modes[k].RefreshRate,
                  g_modes[k].Format);
}

METHOD(UINT, i_GetAdapterModeCount, D3D8 *i, UINT a)
{
    if (a) return 0;
    list_modes(i);
    return g_nmodes;
}

METHOD(HRESULT, i_EnumAdapterModes, D3D8 *i, UINT a, UINT mode, D3DDISPLAYMODE *m)
{
    list_modes(i);
    if (a || mode >= g_nmodes || !m) return D3DERR_INVALIDCALL;
    *m = g_modes[mode];
    return D3D_OK;
}

METHOD(HRESULT, i_GetAdapterDisplayMode, D3D8 *i, UINT a, D3DDISPLAYMODE *m) { return IDirect3D9_GetAdapterDisplayMode(i->d3d9, a, m); }

METHOD(HRESULT, i_CheckDeviceType, D3D8 *i, UINT a, D3DDEVTYPE t, D3DFORMAT display, D3DFORMAT bb, BOOL windowed)
{
    HRESULT hr = IDirect3D9_CheckDeviceType(i->d3d9, a, t, display, bb, windowed);
    log_debug("d3d: CheckDeviceType(%u, %d, %d, %d, %d) = %08lx", a, t, display, bb, windowed, hr);
    /* the port always draws in 32 bits: 16-bit back buffers are fine too */
    if (FAILED(hr) && (bb == D3DFMT_R5G6B5 || bb == D3DFMT_X1R5G5B5 || bb == D3DFMT_A1R5G5B5)) hr = D3D_OK;
    return hr;
}

METHOD(HRESULT, i_CheckDeviceFormat, D3D8 *i, UINT a, D3DDEVTYPE t, D3DFORMAT af, DWORD usage, D3DRESOURCETYPE rt, D3DFORMAT f)
{
    HRESULT hr = IDirect3D9_CheckDeviceFormat(i->d3d9, a, t, af == D3DFMT_R5G6B5 ? D3DFMT_X8R8G8B8 : af, usage, rt, f);
    log_debug("d3d: CheckDeviceFormat(%u, %d, %d, %lx, %d, %d) = %08lx", a, t, af, usage, rt, f, hr);
    return hr;
}

METHOD(HRESULT, i_CheckDeviceMultiSampleType, D3D8 *i, UINT a, D3DDEVTYPE t, D3DFORMAT f, BOOL windowed, D3DMULTISAMPLE_TYPE ms)
{
    return IDirect3D9_CheckDeviceMultiSampleType(i->d3d9, a, t, f, windowed, ms, NULL);
}

METHOD(HRESULT, i_CheckDepthStencilMatch, D3D8 *i, UINT a, D3DDEVTYPE t, D3DFORMAT af, D3DFORMAT rt, D3DFORMAT ds)
{
    HRESULT hr = IDirect3D9_CheckDepthStencilMatch(i->d3d9, a, t, af, rt, ds);
    if (FAILED(hr)) hr = IDirect3D9_CheckDepthStencilMatch(i->d3d9, a, t, D3DFMT_X8R8G8B8, D3DFMT_X8R8G8B8, ds);
    log_debug("d3d: CheckDepthStencilMatch(%u, %d, %d, %d, %d) = %08lx", a, t, af, rt, ds, hr);
    return hr;
}

METHOD(HRESULT, i_GetDeviceCaps, D3D8 *i, UINT a, D3DDEVTYPE t, D3DCAPS8 *caps)
{
    D3DCAPS9 c9;
    HRESULT hr = IDirect3D9_GetDeviceCaps(i->d3d9, a, t, &c9);
    if (SUCCEEDED(hr)) caps8(&c9, caps);
    log_debug("d3d: GetDeviceCaps(%u, %d) = %08lx", a, t, hr);
    return hr;
}

METHOD(HMONITOR, i_GetAdapterMonitor, D3D8 *i, UINT a) { return IDirect3D9_GetAdapterMonitor(i->d3d9, a); }

METHOD(HRESULT, i_CreateDevice, D3D8 *i, UINT a, D3DDEVTYPE t, HWND focus, DWORD flags, D3DPRESENT_PARAMETERS8 *pp, Dev8 **out)
{
    Dev8 *d = calloc(1, sizeof *d);
    d->vtbl = VT_DEV8;
    d->ref = 1;
    d->d3d = i;
    d->wnd = focus;
    D3DPRESENT_PARAMETERS p9;
    present_params(d, pp, &p9);
    HRESULT hr = IDirect3D9_CreateDevice(i->d3d9, a, t, focus, flags, &p9, &d->dev);
    log_line("d3d: CreateDevice(adapter %u, type %d, focus %p, flags %lx) = %08lx", a, t, focus, flags, hr);
    /* Once it failed with D3DERR_INVALIDCALL and the same parameters worked at the next starts: the engine would end
       with its error window, so try again a few times first. */
    for (int n = 1; n <= 3 && FAILED(hr) && hr != D3DERR_OUTOFVIDEOMEMORY && hr != E_OUTOFMEMORY; n++) {
        Sleep(500);
        hr = IDirect3D9_CreateDevice(i->d3d9, a, t, focus, flags, &p9, &d->dev);
        log_line("d3d: CreateDevice again (%d) = %08lx", n, hr);
    }
    if (FAILED(hr)) {
        D3DDISPLAYMODE m = { 0 };
        IDirect3D9_GetAdapterDisplayMode(i->d3d9, a, &m);
        log_line("d3d:   desktop %ux%u format %d; asked %ux%u format %d count %u ms %d swap %d wnd %p windowed %d "
                 "depth %d/%d flags %lx refresh %u interval %x", m.Width, m.Height, m.Format, p9.BackBufferWidth,
                 p9.BackBufferHeight, p9.BackBufferFormat, p9.BackBufferCount, p9.MultiSampleType, p9.SwapEffect,
                 p9.hDeviceWindow, p9.Windowed, p9.EnableAutoDepthStencil, p9.AutoDepthStencilFormat, p9.Flags,
                 p9.FullScreen_RefreshRateInHz, p9.PresentationInterval);
    }
    if (SUCCEEDED(hr)) hr = create_targets(d);
    if (FAILED(hr)) {
        if (d->dev) IDirect3DDevice9_Release(d->dev);
        free(d);
        *out = NULL;
        return hr;
    }
    InterlockedIncrement(&i->ref);
    *out = d;
    return D3D_OK;
}

static const void *const VT_D3D8[] = {
    i_QueryInterface, i_AddRef, i_Release, i_RegisterSoftwareDevice, i_GetAdapterCount, i_GetAdapterIdentifier,
    i_GetAdapterModeCount, i_EnumAdapterModes, i_GetAdapterDisplayMode, i_CheckDeviceType, i_CheckDeviceFormat,
    i_CheckDeviceMultiSampleType, i_CheckDepthStencilMatch, i_GetDeviceCaps, i_GetAdapterMonitor, i_CreateDevice,
};

static const void *const *vtbl_of(enum Kind k)
{
    switch (k) {
    case K_TEXTURE: return VT_TEX;
    case K_CUBE: return VT_CUBE;
    case K_VOLTEX: return VT_VOLTEX;
    case K_SURFACE: return VT_SURF;
    case K_VOLUME: return VT_VOL;
    case K_VB: return VT_VB;
    default: return VT_IB;
    }
}

/* The display driver's modules in the process, for the log (when the hardware device is missing, whether the
   driver's Direct3D 9 module, nvd3dum.dll on NVIDIA, got loaded). */
static void log_driver_modules(void)
{
    HMODULE mods[512];
    DWORD bytes = 0;
    char name[MAX_PATH], list[2048] = "";
    if (K32EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &bytes)) {
        for (DWORD i = 0; i < bytes / sizeof(HMODULE) && lstrlenA(list) < 1800; i++) {
            GetModuleBaseNameA(GetCurrentProcess(), mods[i], name, sizeof name);
            if (!_strnicmp(name, "nv", 2) || !_strnicmp(name, "d3d", 3) || !_strnicmp(name, "amd", 3) ||
                !_strnicmp(name, "aticfx", 6) || !_strnicmp(name, "igd", 3) || !_strnicmp(name, "dxgi", 4))
                wsprintfA(list + lstrlenA(list), "%s ", name);
        }
    }
    log_line("d3d: driver modules: %s", list);
}

void *d3d8_create(void)
{
    IDirect3D9 *d3d9 = NULL;
    /* At times (rarely, seen during test sessions) Direct3D 9 finds no hardware device: try again a little. */
    HRESULT hr = E_FAIL;
    for (int tries = 0; tries < 3; tries++) {
        if (d3d9) { IDirect3D9_Release(d3d9); Sleep(250); }
        d3d9 = Direct3DCreate9(D3D_SDK_VERSION);
        if (!d3d9) break;
        hr = IDirect3D9_CheckDeviceType(d3d9, 0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, D3DFMT_X8R8G8B8, TRUE);
        D3DADAPTER_IDENTIFIER9 id;
        IDirect3D9_GetAdapterIdentifier(d3d9, 0, 0, &id);
        log_line("d3d: Direct3D 9 on %s (%u adapters): hardware device %s", id.Description,
                 IDirect3D9_GetAdapterCount(d3d9), SUCCEEDED(hr) ? "ok" : "missing");
        if (SUCCEEDED(hr)) break;
    }
    log_driver_modules();
    if (!d3d9) { log_line("d3d: Direct3DCreate9 failed"); return NULL; }
    D3D8 *i = calloc(1, sizeof *i);
    i->vtbl = VT_D3D8;
    i->ref = 1;
    i->d3d9 = d3d9;
    return i;
}
