# Reader Rabbit's Kindergarten for macOS and Windows 10/11

An unofficial port of **Reader Rabbit's Kindergarten** (version 2.0, The Learning Company, 1998) to Apple
Silicon Macs and modern 64-bit Windows.

It isn't a remake. The app runs the game's own program, `rrk32.exe` from your CD, unchanged, together with
the copy of Microsoft's MFC library that comes on the same CD, inside a small purpose-built Windows
environment: an x86 interpreter plus native versions of the Windows, DirectDraw, DirectSound and OLE
functions the game uses. So Reader Rabbit, his friends and the activities look, sound and play as they did
in 1998.

**You need your own CD.** Nothing from the game is included in this repository or in the downloads. On first
launch the app asks for an image of your disc and copies the game files out of it.

## Download and install

Get the latest build from the [Releases page](https://github.com/vanseters/ReaderRabbitKindergarten/releases/latest):

* **Mac** (Apple Silicon, macOS 11 or later): `ReaderRabbit-Mac.dmg`. Open it, drag **Reader Rabbit
  Kindergarten** into Applications. The first time, macOS can't verify the app: click **Done**, then
  **System Settings → Privacy & Security → Open Anyway**.
* **Windows 10/11** (64-bit): `ReaderRabbit-Windows.exe`. There's nothing to install; put it anywhere and
  double-click it. If "Windows protected your PC" appears, click **More info → Run anyway**.

The warnings appear because the builds aren't signed with a paid Apple or Microsoft developer certificate.

## First launch

Click **Choose CD image…** and pick your disc image: an `.iso` of the disc, or a `.cue` file (keep the
matching `.bin` in the same folder). You can also drag the file onto the window. If an image with "rrk" (the
disc's own name is `RRK20`), or both "rabbit" and "kinder", in its name is in your Downloads, Desktop or
Documents folder, or next to the app, it's found automatically.

The app copies what the original setup installed plus the game's resource libraries from the CD, about
250 MB in all; after that the disc image isn't needed any more and you can move or delete it. The disc has
no copy protection, so a plain `.iso` is all you need.

## Playing

Everything works as in the original, with the mouse. A click skips a scene or a speech.

| | |
|---|---|
| Full screen on/off | **Alt+Enter** or **F11** (Windows), **⌘F** or **F11** (Mac) |
| Quit | the **STOP** sign on the sign-in screen, the **Exit** button in the forest, or close the window / **⌘Q**: the game asks "Do you want to stop playing?" |

The game's 640×480 screen keeps its shape at any window size; pixels are scaled sharply, with black bars in
full screen.

**Not available:** speech recognition (the original used Microsoft's 1998 Speech API, which doesn't exist on
today's systems; the game is fully playable with the mouse, as it was without a microphone) and printing
(the game behaves as if no printer were installed).

## Where your players are kept

* **Mac:** `~/Library/Application Support/The Learning Company/Reader Rabbit Kindergarten/`
* **Windows:** `%APPDATA%\The Learning Company\Reader Rabbit Kindergarten\`

Inside, `CD` holds the resource libraries copied from your disc (it plays as the CD drive, D:, labelled
RRK20), and `C/TLC/RRK` is the installed game. Like the original, the game keeps its settings, the player
list and each player's progress in `C/WINDOWS/RRK32.INI`. `rrk.log` is the port's log, started fresh at each
launch. To re-import the CD, quit and delete the `CD` folder (your players are kept).

## Faithfulness notes

* The game runs at its original 640×480 in 256 colours through full-screen DirectDraw, as on Windows 98; the
  palette is converted to true colour for today's screens.
* Speech, songs and sound effects stream through DirectSound buffers as the game wrote them, mixed natively.
* The installed layout is recreated as the original setup made it: `RRK32.EXE`, `MFC42.DLL` and
  `MainMenu.trl` in `C:\TLC\RRK`, and `RRK32.INI` in the Windows folder with the setup's `CD:` and `HD:`
  placeholders filled in. The 41 resource libraries (`LIBS\*.trl`) are read from the "CD".
* The CD's `RESOURCE` folder (the older 16-bit edition of the game), demos and extras aren't copied.

## Building from source

You need CMake 3.20+ and a C++17 compiler (Xcode command line tools on the Mac, Visual Studio 2022 on
Windows). SDL2 and FreeType are downloaded and built automatically.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

On Linux the same build works too; it's used for automated testing. To use system SDL2/FreeType instead of
downloading them, add `-DDH_FETCH_DEPS=OFF`.

Environment variables for testing: `RRK_DATA` (data folder), `RRK_HEADLESS=1` (no window or sound),
`RRK_SCRIPT` (scripted input and screenshots; see `src/main.cpp`), `RRK_LOG`, `RRK_TRACE=1` (log every API
call with its arguments and result), `RRK_STATS=1` (speed), `RRK_WAVDUMP` (raw audio output in headless
runs). `ReaderRabbit --import <image>` imports a disc image without opening a window.

## How it works

```
src/
  cpu.cpp          32-bit x86 interpreter (i486 + x87)
  emu.cpp          guest memory, heap, API thunks           modules.cpp     PE loader for the EXE and its DLLs
  kernel32*.cpp    files, memory, time                      advapi32.cpp    registry; WINMM
  msvcrt*.cpp      the Visual C++ 6 runtime (MSVCRT.DLL)    win32_ext.cpp   the rest of what MFC42 imports,
  ole32.cpp        OLE structured storage (the .trl files)                  multimedia timers, CBT hook
  ui_user_core.cpp windows, messages, input                 ui_user32.cpp   the USER32 functions
  ui_gdi.cpp       DCs in 1/8/16/24/32 bpp, DIB sections    ui_font.cpp     fonts (FreeType)
  ui_menu.cpp      menus                                    ui_controls.cpp buttons, edits, list boxes
  ui_dialog.cpp    dialog templates, message boxes          extras.cpp      file mappings, printing stubs
  ddraw.cpp        DirectDraw (display mode, surfaces)      dsound.cpp      DirectSound buffers + mixer
  host_sdl.cpp     window, scaling, input, audio            importer.cpp    CD image (ISO 9660 + Joliet, .cue/.bin)
  welcome.cpp      first-run screen
```

The runtime comes from the [Clifford port](https://github.com/vanseters/Clifford) (interpreter from the
[Duck Hunter port](https://github.com/vanseters/DuckHunter), window manager from the
[Yukon Trail port](https://github.com/vanseters/YukonTrail)). For Reader Rabbit, the game's own `MFC42.DLL`
is loaded and run as a guest DLL, which needed most of `MSVCRT.DLL` natively, a WH_CBT hook (MFC attaches
its window objects from it) and a few dozen more USER32/GDI32/KERNEL32 functions. New are DirectSound, the
`timeSetEvent` multimedia timer (callbacks run at the game's next message poll), and a read-only OLE
compound-file reader behind `IStorage`/`IStream`, since all of the game's pictures, animation and sound live
in structured-storage libraries.

## Legal

This is an unofficial fan project, not affiliated with The Learning Company, Mattel, or their successors.
*Reader Rabbit* is a trademark of its owner; *Reader Rabbit's Kindergarten* is © 1998 The Learning Company.
The game's program, MFC library, art and sound come only from the user's own CD.

The port's source code is licensed under the GNU General Public License v3.0 (see `LICENSE`). SDL2 is used
under the zlib license and FreeType under the FreeType License. The fonts in `fonts/` are renamed subsets of
the Liberation fonts, under the SIL Open Font License 1.1.
