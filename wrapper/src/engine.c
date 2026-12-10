/* Patches to the game's Unreal Engine 2 modules, recognised by their PE time stamp.

   Hor+ ([display] widescreen): the engine keeps a camera's horizontal field of view whatever the screen's shape,
   so a wide screen loses the top and bottom of the 4:3 picture. The camera's constructor gets the field of view
   a 4:3 screen of the same height would have: as tall as the original, wider at the sides. The engine builds its
   projection and its culling from that same value, so nothing at the sides goes missing. */

#include "port.h"
#include "log.h"
#include <math.h>

#define ENGINE_TIME_STAMP 0x40968bf3u
#define CAMERA_THUNK      0xb4bfu       /* jmp FCameraSceneNode::FCameraSceneNode(UViewport*, FRenderTarget*, AActor*, FVector, FRotator, float) */
#define CAMERA_BODY       0x19aa90u

static void *g_camera_body;

/* The field of view (degrees) a camera drawing into the render target gets. */
static float __stdcall hor_plus(void **target, float fov)
{
    typedef int (__fastcall *size_fn)(void *self, void *edx);     /* __thiscall, no arguments */
    void **vtable = *(void ***)target;
    int w = ((size_fn)vtable[7])(target, NULL), h = ((size_fn)vtable[8])(target, NULL);
    if (w <= 0 || h <= 0 || fov <= 0.0f || fov >= 180.0f || w * 3 <= h * 4) return fov;
    double half = tan(fov * 3.14159265358979 / 360.0) * (w * 3.0) / (h * 4.0);
    return (float)(atan(half) * 360.0 / 3.14159265358979);
}

/* The constructor's entry: ecx this, [esp+8] the render target, [esp+0x28] the field of view. */
static __declspec(naked) void camera_entry(void)
{
    __asm {
        push ecx
        push dword ptr [esp + 0x2c]
        push dword ptr [esp + 0x10]
        call hor_plus
        fstp dword ptr [esp + 0x2c]
        pop ecx
        jmp g_camera_body
    }
}

static DWORD time_stamp(HMODULE mod)
{
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)mod;
    return ((IMAGE_NT_HEADERS *)((BYTE *)mod + dos->e_lfanew))->FileHeader.TimeDateStamp;
}

/* Replaces the rel32 of a jmp at rva, after checking it goes where it should. */
static BOOL patch_jump(HMODULE mod, DWORD rva, DWORD target_rva, void *to, void **original)
{
    BYTE *at = (BYTE *)mod + rva;
    if (at[0] != 0xe9 || at + 5 + *(LONG *)(at + 1) != (BYTE *)mod + target_rva) return FALSE;
    DWORD old;
    if (!VirtualProtect(at, 5, PAGE_EXECUTE_READWRITE, &old)) return FALSE;
    *original = (BYTE *)mod + target_rva;
    *(LONG *)(at + 1) = (LONG)((BYTE *)to - (at + 5));
    VirtualProtect(at, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, 5);
    return TRUE;
}

void engine_patch(HMODULE mod, const char *name)
{
    if (lstrcmpiA(name, "Engine.dll") || time_stamp(mod) != ENGINE_TIME_STAMP) return;
    if (!g_display.widescreen) return;
    if (patch_jump(mod, CAMERA_THUNK, CAMERA_BODY, camera_entry, &g_camera_body))
        log_line("engine: Hor+ field of view for wide screens");
    else
        log_line("engine: unexpected bytes at the camera's constructor, no Hor+");
}
