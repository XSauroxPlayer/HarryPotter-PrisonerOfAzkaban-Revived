/* The Direct3D 8 types the port needs (d3d8.h is not in the Windows SDK). Those equal in Direct3D 9 come from d3d9.h. */
#pragma once
#define COBJMACROS
#include <d3d9.h>

typedef struct {
    UINT BackBufferWidth, BackBufferHeight;
    D3DFORMAT BackBufferFormat;
    UINT BackBufferCount;
    D3DMULTISAMPLE_TYPE MultiSampleType;
    DWORD SwapEffect;                   /* 1 discard, 2 flip, 3 copy, 4 copy vsync */
    HWND hDeviceWindow;
    BOOL Windowed;
    BOOL EnableAutoDepthStencil;
    D3DFORMAT AutoDepthStencilFormat;
    DWORD Flags;
    UINT FullScreen_RefreshRateInHz;
    UINT FullScreen_PresentationInterval;
} D3DPRESENT_PARAMETERS8;

typedef struct {
    D3DFORMAT Format;
    D3DRESOURCETYPE Type;
    DWORD Usage;
    D3DPOOL Pool;
    UINT Size;
    D3DMULTISAMPLE_TYPE MultiSampleType;
    UINT Width, Height;
} D3DSURFACE_DESC8;

typedef struct {
    D3DFORMAT Format;
    D3DRESOURCETYPE Type;
    DWORD Usage;
    D3DPOOL Pool;
    UINT Size;
    UINT Width, Height, Depth;
} D3DVOLUME_DESC8;

typedef struct {
    char Driver[512];
    char Description[512];
    LARGE_INTEGER DriverVersion;
    DWORD VendorId, DeviceId, SubSysId, Revision;
    GUID DeviceIdentifier;
    DWORD WHQLLevel;
} D3DADAPTER_IDENTIFIER8;

/* D3DCAPS9 starts with the same fields */
typedef struct {
    D3DDEVTYPE DeviceType;
    UINT AdapterOrdinal;
    DWORD Caps, Caps2, Caps3, PresentationIntervals, CursorCaps, DevCaps, PrimitiveMiscCaps, RasterCaps, ZCmpCaps,
          SrcBlendCaps, DestBlendCaps, AlphaCmpCaps, ShadeCaps, TextureCaps, TextureFilterCaps, CubeTextureFilterCaps,
          VolumeTextureFilterCaps, TextureAddressCaps, VolumeTextureAddressCaps, LineCaps, MaxTextureWidth,
          MaxTextureHeight, MaxVolumeExtent, MaxTextureRepeat, MaxTextureAspectRatio, MaxAnisotropy;
    float MaxVertexW, GuardBandLeft, GuardBandTop, GuardBandRight, GuardBandBottom, ExtentsAdjust;
    DWORD StencilCaps, FVFCaps, TextureOpCaps, MaxTextureBlendStages, MaxSimultaneousTextures, VertexProcessingCaps,
          MaxActiveLights, MaxUserClipPlanes, MaxVertexBlendMatrices, MaxVertexBlendMatrixIndex;
    float MaxPointSize;
    DWORD MaxPrimitiveCount, MaxVertexIndex, MaxStreams, MaxStreamStride, VertexShaderVersion, MaxVertexShaderConst,
          PixelShaderVersion;
    float MaxPixelShaderValue;
} D3DCAPS8;

/* render states and texture stage states that differ */
enum {
    D3DRS8_LINEPATTERN = 10, D3DRS8_ZVISIBLE = 30, D3DRS8_EDGEANTIALIAS = 40, D3DRS8_ZBIAS = 47,
    D3DRS8_SOFTWAREVERTEXPROCESSING = 153, D3DRS8_PATCHSEGMENTS = 164,
};
enum {
    D3DTSS8_ADDRESSU = 13, D3DTSS8_ADDRESSV = 14, D3DTSS8_BORDERCOLOR = 15, D3DTSS8_MAGFILTER = 16,
    D3DTSS8_MINFILTER = 17, D3DTSS8_MIPFILTER = 18, D3DTSS8_MIPMAPLODBIAS = 19, D3DTSS8_MAXMIPLEVEL = 20,
    D3DTSS8_MAXANISOTROPY = 21, D3DTSS8_ADDRESSW = 25,
};
