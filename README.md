# Harry Potter and the Prisoner of Azkaban Revived

*[Leggi in italiano](README.it.md)*

[![Support me on Ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/xsauroxplayer)

![The Hogwarts Express at 3440x1440, menus laid out for 768 lines](docs/screenshot.png)

**Harry Potter and the Prisoner of Azkaban** (KnowWonder / Electronic Arts, 2004), the PC game on Unreal Engine 2,
now runs on Windows 10 and 11 from a folder, at the monitor's resolution and on wide screens, in English and
Italian.

The game draws through Direct3D 8, and Windows' own Direct3D 8 hangs it at the start on today's drivers. This
project gives it a new `d3d8.dll`: Direct3D 8 written on top of Direct3D 9, which the engine loads from its own
`System` folder. The game's files stay unchanged.

## Play

1. Download `HarryPotter-PrisonerOfAzkaban-Revived.zip` from the [Releases](../../releases) page and extract it.
2. Run `Harry Potter e il Prigioniero di Azkaban\HarryPotterAzkaban.exe`, choose the language (English or Italian)
   and full screen or window, and press Play.

No installation, no CD, no administrator rights, and nothing is written to the registry or to Documents. Saves,
settings and the logs stay in the game's folder.

## What it fixes

- **Starts again.** Windows' Direct3D 8 crashes inside the graphics driver two seconds after the start (the
  original hangs without a window). The new `d3d8.dll` implements what the engine's Direct3D driver uses and draws
  it with Direct3D 9.
- **No installation.** The game is the folder its installer made, with the English and the Italian texts and voices
  beside each other. The engine's user folder (settings, saves, log)
  would be `Documents\Harry Potter e il Prigioniero di Azkaban`: it is the game's `System` folder. Any registry key
  the game writes goes to `registry.ini` beside it. Windows' DirectInput records every program that uses it in the
  registry, so the mouse comes from Raw Input instead.
- **Resolution.** Full screen at the monitor's resolution, with 4x antialiasing and 16x anisotropic filtering. The
  engine's fonts are bitmaps of a fixed size and its menus are laid out in pixels, so at 1440 lines the texts would
  be tiny: the game is given the monitor's shape at 768 lines (`ui_height`), and the port draws its 3D with every
  pixel of the screen anyway.
- **Wide screens.** The 3D view shows more at the sides instead of cutting the top and bottom (Hor+).
- **Logo movie.** The Warner Bros. logo came in one file for each width the game offered (512 to 1280): at any
  other width the engine found none and skipped it. The port picks the largest that fits.
- **Brightness.** Gamma, brightness and contrast (Options) changed the gamma of the whole monitor; now they change
  the game's picture only.
- **Full screen.** A borderless window over the monitor, without changing the screen mode; Alt+Tab is instant. It
  can also run in a window or in the game's own full screen mode.
- **Game speed.** At most 60 frames a second, as the game's scripts expect.
- **Language.** `language=` picks the texts and the voices; `auto` follows Windows.

The menus fill the width of a wide screen, as in the original (they were drawn for 4:3).

## Settings

`HP3Revived.ini`, in the game's folder (open it with Notepad):

| Section | Key | Values (default first) | Effect |
| --- | --- | --- | --- |
| `[game]` | `language` | `auto`, `it`, `en` | texts and voices; auto = Italian on an Italian Windows, else English |
| `[display]` | `mode` | `borderless`, `window`, `exclusive` | borderless is a window over the monitor; exclusive the game's own full screen |
| `[display]` | `width`, `height` | `0`, pixels | the picture's size; 0 = the monitor's (in a window: 5/6 of it) |
| `[display]` | `ui_height` | `768`, `0`, lines | the height menus and texts are laid out for; 0 = the screen's own (small texts) |
| `[display]` | `widescreen` | `1`, `0` | 0 = the original field of view (cuts the top and bottom on wide screens) |
| `[display]` | `antialiasing` | `4`, `0`, `2`, `8` | antialiasing samples |
| `[display]` | `anisotropy` | `16`, `1`..`16` | anisotropic filtering (1 = off) |
| `[display]` | `vsync` | `1`, `0` | wait for the monitor's refresh |
| `[display]` | `max_fps` | `60`, `0`, any number | frames a second at most (0 = no limit) |
| `[display]` | `renderer` | `d3d9`, `system` | system = Windows' own Direct3D 8, without the port's fixes |
| `[launcher]` | `ask` | `1`, `0` | 0 = `HarryPotterAzkaban.exe` starts the game without asking (hold Shift to be asked again) |
| `[port]` | `log` | `1`, `0`, `2` | `HP3Revived.log`: 0 nothing, 1 start-up and problems, 2 everything |

The engine's own settings are in `System\hppoa.ini` and `System\User.ini` (made at the first start; the game's
Options write them).

## Building

You need Python 3 (with `pefile` and `capstone` only for `tools\disasm.py`, `Pillow` for `tools\sheet.py`), 7-Zip
and Visual Studio 2022 with C++. The game is not in this repository: `tools\build.py` reads an installed copy of
the Italian release (`System\hppoa.exe` MD5 `150f0d721e2ca78eab59f40aee2e857e`) and, for the English voices and the
EA Games logo, the US release's game files (its CD's `compressed.zip` unpacked). The two releases are the same game
but for the language.

```
powershell -ExecutionPolicy Bypass -File tools/make_dist.ps1 -Src "path\to\the\installed\game" -SrcEn "path\to\the\US\files"
```

It runs `build.bat` (the DLL and the launcher) and `tools\build.py` (the game folder, from the installed files only),
then writes `dist\Harry Potter e il Prigioniero di Azkaban\` and `dist\HarryPotter-PrisonerOfAzkaban-Revived.zip`.
It stops if a file the game needs is missing, or if the folder holds a save, a log or settings of someone's play. For development,
`python tools\build.py --src "path\to\the\game" --src-en "path\to\the\US\files" --port` makes `game\` and `build.bat` puts
the DLL and the launcher there.

| Path | Content |
| --- | --- |
| `wrapper\src\` | the sources of `d3d8.dll` (C): `d3d8to9.c` Direct3D 8 on Direct3D 9 (scaling, readbacks, brightness), `display.c` window and sizes, `engine.c` the engine patch for wide screens, `config.c` the engine's settings, `dinput8.c` the mouse, `registry.c` the registry kept in a file, `main.c` hooks, `test.c` / `frames.c` / `watchdog.c` background tests |
| `wrapper\shaders\` | the brightness pixel shader (compiled into `wrapper\src\gamma_ps.h` with `fxc`) |
| `wrapper\HP3Revived.ini` | the default settings |
| `launcher\` | `HarryPotterAzkaban.exe`: asks the language and the display mode (written to `HP3Revived.ini`), then starts `System\hppoa.exe` |
| `tools\` | `build.py`, `make_dist.ps1`, `run_test.ps1` (automatic tests), `sheet.py` (contact sheet of the frames), `disasm.py`, `upkg.py` (Unreal packages), Ghidra export script `ghidra\` |
| `NOTES.md` | how the game and the port work, and the findings behind each fix |

## Testing

`tools\run_test.ps1` starts the game, sends input at given seconds, saves the frames it shows, closes it and
prints what happened, including a registry and Documents check. A test stays in the background, so the computer
stays usable: the game's window is never activated and stays behind the others, the game is silent, and the input
reaches the game as window messages and as the port's own mouse. The engine uses its own test settings
(`System\HP3Test.ini`) and the saves are set aside during the run, so the player's are never touched. A new game
up to the Hogwarts Express, in full screen:

```
pwsh -File tools/run_test.ps1 -Fullscreen -Seconds 190 -Frames 5 -Events "18:move:400,400 20:at:437,429 30:at:437,429 165:down:w 168:up:w"
```

Environment variables read by `d3d8.dll`:

| Variable | Effect |
| --- | --- |
| `HP3_TEST_BACKGROUND=1` | the background test mode described above (`HP3_TEST_FULLSCREEN=1`: borderless over the monitor) |
| `HP3_TEST_MUTE=1` | silence the game's sound output (the test still logs whether it plays) |
| `HP3_INPUT=events` | the test's input (the `-Events` syntax, see `wrapper\src\test.c`) |
| `HP3_LOG_LEVEL=n` | log level, replaces `[port] log` |
| `HP3_FRAMES=s`, `HP3_FRAMES_DIR=folder` | save the picture the game shows every s seconds |
| `HP3_WATCHDOG=1` | when no frame comes for 3 seconds, log where the main thread is |

## License

The code in this repository is under the [MIT license](LICENSE). Harry Potter and the Prisoner of Azkaban and its
data belong to their rights holders.

## Support

This project is free. If you find it useful, you can [buy me a coffee on Ko-fi](https://ko-fi.com/xsauroxplayer).
