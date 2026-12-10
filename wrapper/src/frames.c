/* HP3_FRAMES=<seconds> (tests): the picture the game drew, every n seconds, as BMP files in HP3_FRAMES_DIR. */
#include "port.h"
#include "log.h"
#define COBJMACROS
#include <d3d9.h>
#include <stdio.h>
#include <stdlib.h>

void frames_capture(void *dev_, void *surf_)
{
    static int every = -1;
    static DWORD next;
    static char dir[MAX_PATH];
    if (every < 0) {
        char v[16];
        every = GetEnvironmentVariableA("HP3_FRAMES", v, sizeof v) ? atoi(v) * 1000 : 0;
        if (every && !GetEnvironmentVariableA("HP3_FRAMES_DIR", dir, sizeof dir)) wsprintfA(dir, "%s", g_game);
        next = GetTickCount() + every;
    }
    if (!every || !surf_ || (LONG)(GetTickCount() - next) < 0) return;
    next += every;
    IDirect3DDevice9 *dev = dev_;
    IDirect3DSurface9 *src = surf_, *tmp = NULL;
    D3DSURFACE_DESC sd;
    IDirect3DSurface9_GetDesc(src, &sd);
    D3DLOCKED_RECT lr;
    if (FAILED(IDirect3DDevice9_CreateOffscreenPlainSurface(dev, sd.Width, sd.Height, sd.Format, D3DPOOL_SYSTEMMEM, &tmp, NULL)))
        return;
    if (SUCCEEDED(IDirect3DDevice9_GetRenderTargetData(dev, src, tmp)) &&
        SUCCEEDED(IDirect3DSurface9_LockRect(tmp, &lr, NULL, D3DLOCK_READONLY))) {
        char path[MAX_PATH];
        wsprintfA(path, "%s\\frame_%06lu.bmp", dir, log_ms());
        FILE *f = fopen(path, "wb");
        if (f) {
            BITMAPFILEHEADER fh = { 0x4d42 };
            BITMAPINFOHEADER ih = { sizeof ih, (LONG)sd.Width, -(LONG)sd.Height, 1, 32, BI_RGB };
            fh.bfOffBits = sizeof fh + sizeof ih;
            fh.bfSize = fh.bfOffBits + sd.Width * sd.Height * 4;
            fwrite(&fh, sizeof fh, 1, f);
            fwrite(&ih, sizeof ih, 1, f);
            for (UINT y = 0; y < sd.Height; y++) fwrite((BYTE *)lr.pBits + y * lr.Pitch, 4, sd.Width, f);
            fclose(f);
            log_line("frame saved: %s", path);
        }
        IDirect3DSurface9_UnlockRect(tmp);
    }
    IDirect3DSurface9_Release(tmp);
}
