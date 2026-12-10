# Notes: Harry Potter and the Prisoner of Azkaban (PC, 2004)

How the game works and what the port does about it. Addresses are of the Italian release's modules (the only
build the port knows; it checks each module's PE time stamp before patching).

## The game

- KnowWonder / Electronic Arts, 2004, Unreal Engine 2 (build 2226). `System\hppoa.exe` (PE time stamp
  `0x4097db66`, base `0x10900000`, MD5 `150f0d721e2ca78eab59f40aee2e857e`) loads `Core.dll` (`0x40968be8`),
  `Engine.dll` (`0x40968bf3`, base `0x10300000`), `WinDrv.dll` (`0x40968c08`, base `0x11100000`), `D3DDrv.dll`
  (`0x40968c19`, base `0x10000000`), `ALAudio.dll`, script packages `*.u` (Engine, GUI, KWGame, HGame...).
- Languages: `[Engine.Engine] Language` (`Ita` or `int`) picks the texts (`*.Ita`, else `*.int`) and the voices
  (`Sounds\alldialog.ita_uax`, else `alldialog.uax`). Core's `appInit` copies `Default.ini`'s language over the
  game's ini at every start, so `config.c` writes both. The menu's title logo follows the language too.
- Italian release (the installed copy): Italian and English texts, Italian voices only, no EA Games logo.
- US release (MyAbandonware "US release (English only)", `HPPoA_Na.bin/.cue`, MODE1/2352: 16-byte header, 2048
  bytes of data per sector; the game is the CD's `compressed.zip`). Compared file by file with the Italian copy: the
  same maps, textures, packages, `ScriptTimes.int` and `*.int`; only in the US release `Sounds\alldialog.uax` and
  `Movies\eag_512/640/800/1024/1280.bik`; only in the Italian one the `*.Ita` files and `alldialog.ita_uax`.
  Different: `hppoa.exe` (same time stamp, 454656 bytes against 424073: the US one is the copy-protected one),
  `kwGame.u` (20 bytes of a per-disc signature; the CD copies its own at install), `Default.ini` (`Language`),
  `Credits.txt`, `Version.txt` (544 / 546). The release takes the Italian copy and adds the US voices and logos.
- No copy protection on the installed files, no CD check.
- Sound: ALAudio loads OpenAL through `DefOpenAL32.dll`, shipped in `System` (it works on Windows 11). Movies:
  `binkw32.dll`. C runtime: `msvcr70.dll`, shipped. Nothing else needs installing.
- Joystick: `UseJoystick=False` and no bindings in the original settings.

## Why it no longer runs

Windows' own `d3d8.dll` crashes on current drivers: an exception from the NVIDIA driver inside it breaks the heap
about two seconds after the start, and the game hangs without a window. With our `d3d8.dll` (Direct3D 8 written on
Direct3D 9, `wrapper\src\d3d8to9.c`) it runs. `[display] renderer=system` loads Windows' own for comparison.

## Files and folders

- `Core.dll` `appInit` names the settings `<user folder>\<package>.ini` and `<user folder>\User.ini`, the user
  folder being `SHGetFolderPathW(CSIDL_PERSONAL)\<the game's title>` (Documents). The port refuses
  `SHGetFolderPathW`, so the user folder is `System`, as in the other Unreal games: `System\hppoa.ini` (made from
  `Default.ini`), `System\User.ini` (from `DefUser.ini`), `System\HPPOA.LOG`.
- `appInit` copies `Default.ini` over `hppoa.ini` when `Default.ini` is the larger file; `config.c` makes
  `hppoa.ini` first and writes the resolution and renderer options before the engine reads them.
- Saves: the engine's "Save Slot Path" is `System\Save` (`Save300.usa`...).
- Command line: `-INI=x.ini` names other settings (plain `INI=` as the first word is taken as a URL to connect to).
  `USERINI=` overflows a stack buffer in `appInit` (original bug, crash): never use it.
  `-LOG=hppoa.log -CREATELOG` writes the engine's log.
- Registry: Engine writes with `RegCreateKeyExA` / `RegSetValueExA`; `registry.c` keeps every key outside
  Microsoft's in `registry.ini` in the game folder.
- DirectInput: WinDrv takes the mouse from DirectInput 8 (`GUID_SysMouse`, `c_dfDIMouse2`, buffered, relative) and
  Windows' DirectInput records the program under `HKCU\System\CurrentControlSet\Control\MediaProperties\
  PrivateProperties\DirectInput`. `dinput8.c` is our own: movement from Raw Input, no joystick listed.

## Input (WinDrv)

- In the game (not the editor) the GUI cursor's position comes from `WM_MOUSEMOVE` then `GetCursorPos` /
  `ScreenToClient`, also in full screen; the clicks only from DirectInput; the keys from `WM_KEYDOWN` through
  `CauseInputEvent`. DirectInput's movement turns the camera.
- Bindings (`DefUser.ini`): Enter `Use|BypassCutscene`, Escape `ShowMenu`, Space `Jump`, W `MoveForward`, F9 shot.

## Display

- `[display] mode=borderless`: the engine believes it is full screen (`config.c` gives it the size); our window
  covers the monitor and each Present scales the picture into it keeping its shape.
- UI scale (`ui_height`, default 768): fonts are bitmaps (at most about 37 pixels, chosen by resolution through
  `FontArrayResolutions`) and the GUI is laid out in pixels. The game gets a back buffer of the monitor's shape
  768 lines high (1832x768 on 2864x1200, 1834x768 on 3440x1440); the port's render target is the screen's size
  (`Dev8.rw/rh`, `scale`), `SetViewport` / `GetViewport` / `Clear` are scaled, the width snapped to the screen's when
  within 3 pixels. The 3D gets every pixel; text and menus keep the game's layout.
- Antialiasing: the engine asks a lockable back buffer. Ours is multisampled and never locked directly:
  - `ReduceMouseLag=True` (default): D3DDrv locks `(0,0,1,1)` READONLY each frame to wait for the GPU. Locks of up
    to 16x16 pixels read only those pixels (a 16x16 render target and system memory surface).
  - Bigger locks get a copy of the whole picture at the game's size (resolve, downscale, `GetRenderTargetData`).
  - Movies (below) lock the whole back buffer for writing: on `UnlockRect` the copy goes back into the picture
    (`UpdateSurface` to a texture, `StretchRect` onto the render target).
  - `GetFrontBuffer` (screenshots) gets the same copy.
- Hor+ (`engine.c`): `FCameraSceneNode`'s constructor keeps the horizontal FOV whatever the shape. Its incremental
  link thunk at Engine rva `0xb4bf` (`jmp 0x19aa90`) is redirected: the FOV argument (`[esp+0x28]` at entry) becomes
  `2*atan(tan(fov/2) * (w*3)/(h*4))` when the render target (vtable `+0x1c` GetWidth, `+0x20` GetHeight) is wider
  than 4:3. The engine builds projection and culling from that value (stored at `this+0x1e0`).
- Menus: the GUI scales X and Y independently, so menus fill a wide screen. Restricting `UCanvas` (`+0x38` OrgX,
  `+0x3c` OrgY, `+0x40` ClipX, `+0x44` ClipY, `+0x64` SizeX, `+0x68` SizeY; `UCanvas::Update` thunk rva `0x854e`)
  to 4:3 changed nothing: the GUI does not use them. Not done.
- Gamma: D3DDrv computes a ramp from `WinDrv.WindowsClient` Brightness / Contrast / Gamma (0.5 / 0.5 / 1.0 = the
  identity) and calls GDI `SetDeviceGammaRamp` (the whole monitor) unless the device reports
  `D3DCAPS2_FULLSCREENGAMMA`. Both `SetDeviceGammaRamp` and `IDirect3DDevice8::SetGammaRamp` land in `gamma_set`;
  when the ramp is not the identity, Present draws the picture through a 256x1 lookup texture with a pixel shader
  (`wrapper\shaders\gamma.hlsl`).
- Frame limit 60 (`max_fps`) with a high resolution waitable timer.
- Frame rate: 60 at 3440x1440 with 4x antialiasing on a current card; the GPU work takes well under the frame time.
  The dips in the log's frame rate lines are single stalls of about 2 seconds while a level or a cutscene loads.

## Movies

- `UCanvas::execPlay` (Engine `FUN_10459bb0`) opens `..\Movies\<name>.bik` through the render device's
  `GetNewMovie`; D3DDrv's `RenderMovie` gets the back buffer (`GetRenderTarget`) and its movie's render function
  (`0x100243b0`) locks it whole, clears it to black and has Bink copy the frame in the middle (32-bit when the format
  is X8R8G8B8), only when the movie fits.
- The start-up logos: `eag_<width>.bik` then `eag.bik` (EA Games, only on the US disc), `wb_<width>.bik` then
  `wb.bik`. The discs have `wb_512/640/800/1024/1280.bik` (4:3, 25 fps): at any other width (1832 here) the logo
  was skipped.
  `my_BinkOpen` opens the largest variant not wider than asked and not taller than the game's screen.
- Movies inside packages (`MovieTexture`) are opened from memory (`BINKFROMMEMORY`) and left alone.
- The intro cutscene (`Cutscenes\0010Intro.int`) starts with `NoBypass`: Enter does not skip it, as in the original.
- `KWLogo.bik` (KnowWonder) is named in `HP_Preamble.unr`; the tests never saw the engine open it.

## Tests

`tools\run_test.ps1` (see README): background window never activated, muted, input from `HP3_INPUT`. In game
pixels (1832x768): "Nuova partita" at 437,429, then the first empty slot at the same spot; quit: "Esci" 605,579,
then "Sì" 916,445. A new game reaches the intro cutscene (about 35 s) and the gameplay on the Hogwarts Express
(about 120 s).
