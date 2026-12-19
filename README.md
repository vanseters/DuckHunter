# Browning Duck Hunter for macOS and Windows 10/11

An unofficial port of **The Browning Duck Hunter** (Oquirrh Productions, 1998) to Apple Silicon Macs and
modern 64-bit Windows.

It isn't a remake. The app runs the game's own program, `DUCKHUNT.EXE` from your CD, unchanged, inside a
small purpose-built Windows 95 environment: an x86 interpreter plus native versions of the Windows,
DirectDraw, SciTech WinDirect and Miles Sound System functions the game uses. So the ducks, the dog, the
warden, the payouts and the timing all behave exactly as they did in 1998.

It also fixes the reason the game stopped working properly after Windows XP. The game draws in 256 colours
through DirectDraw, and from Windows 7 on, 256-colour palettes in fullscreen DirectDraw games come out
scrambled. Here the port keeps the palette itself and converts every frame to full colour, so the colours
are right on any screen.

![The hunting map of Browning Duck Hunter, running in the port on a Mac](docs/screenshot.jpg)

*The hunting map, running on a Mac. Game artwork © 1998 Oquirrh Productions.*

**Status:** complete and tested by playing on real machines: an Apple Silicon Mac (macOS) and Windows 10
and 11 PCs.

**You need your own CD.** Apart from the screenshot above, nothing from the game is included in this
repository or in the downloads. On first launch the app asks for an image of your disc and copies the game
files out of it.

## Download and install

Get the latest version from the [Releases page](https://github.com/vanseters/DuckHunter/releases/latest).
Each release lists what changed; the whole history is in [CHANGELOG.md](CHANGELOG.md).

* **Mac** (Apple Silicon, macOS 11 or later): `DuckHunter-Mac.dmg`. Open it, drag **Duck Hunter** into
  Applications. The first time, macOS can't verify the app: click **Done**, then **System Settings →
  Privacy & Security → Open Anyway**.
* **Windows 10/11** (64-bit): `DuckHunter-Windows.exe`. There's nothing to install; put it anywhere and
  double-click it. If "Windows protected your PC" appears, click **More info → Run anyway**.

The warnings appear because the builds aren't signed with a paid Apple or Microsoft developer certificate.

## First launch

Click **Choose CD image…** and pick your disc image:

* `DuckHunter.cue` (keep the matching `DuckHunter.bin` in the same folder), or
* an `.iso` of the disc.

You can also drag the file onto the window. The game files (about 28 MB) are copied in a few seconds, and
after that the disc image isn't needed any more; you can move or delete it.

The app has no artwork of its own. Once the files are imported, it uses the game's icon from your disc for its
window, the Dock and the taskbar. On the Mac it also gives **Duck Hunter.app** that icon in Finder.

Only the **Browning Duck Hunter** files are imported. The disc's bonus demos (*Shooting Gallery Mayhem* and
*The Hunting Game*) and its DirectX 5 installer aren't used.

## Playing

Everything is done with the mouse, as in the original.

| | |
|---|---|
| Full screen on/off | **Alt+Enter** or **F11** (Windows), **⌘F** or **F11** (Mac) |
| Quit | the hand on the map → **Yes**, or close the window / **⌘Q** |

The window keeps the game's 4:3 shape at any size; pixels are scaled sharply ("sharp bilinear"), with black
bars on wide screens in full screen.

Closing the window does what the game's own **Exit → Yes** does, so your hunters and bucks are saved. If
you close it in the middle of a hunt, the game's save routine is run before the app quits.

## Where your game is kept

The game files and your saved hunters (`OPTIONS.DAT`) live in a per-user folder:

* **Mac:** `~/Library/Application Support/Oquirrh/Browning Duck Hunter/`
* **Windows:** `%APPDATA%\Oquirrh\Browning Duck Hunter\`

Inside, `C/DUCKHUNT` holds the files from your CD plus `OPTIONS.DAT`. `C/OQUIRRH.TXT` is the game's own
diagnostic log, started fresh at each launch. To re-import the CD, quit and delete the `C` folder (copy
`OPTIONS.DAT` somewhere first if you want to keep your hunters).

## Faithfulness notes

* The game runs at its original 640×480 in 256 colours. It uses the 16-bit sound set, which is the game's
  default (its installer never turned on the 8-bit set).
* The disc's settings are recreated as Oquirrh's installer wrote them (`HKLM\SOFTWARE\Oquirrh\Settings`:
  DirectX on, WinDirect off, DirectSound on).
* SciTech MGL, which the game is built on, also probes for a VESA BIOS and WinDirect fullscreen
  drivers. Those don't exist here, so it takes its DirectDraw path, just as it would on a typical Windows 95
  PC.

## Reporting a problem

Please [open an issue](https://github.com/vanseters/DuckHunter/issues/new/choose). The form asks for
`duckhunter.log` from the data folder (see above), which records the port's version, which copy of the game
was loaded and anything the port didn't handle. Please don't attach game files or disc images.

## Building from source

You need CMake 3.20+ and a C++17 compiler (Xcode command line tools on the Mac, a recent Visual Studio on
Windows). SDL2 and FreeType are downloaded and built automatically.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

The same build works on Linux; CI builds it there too, as a check. To use system SDL2/FreeType instead of
downloading them, add `-DDH_FETCH_DEPS=OFF`.

For testing and bug-hunting there are a few environment variables: `DUCK_DATA` (use another data folder),
`DUCK_HEADLESS=1` (no window or sound), `DUCK_SCRIPT` (scripted mouse and keyboard input plus screenshots; the
commands are listed at the top of `src/main.cpp`), `DUCK_LOG` and `DUCK_TRACE=1` (log every Windows call the
game makes). `DuckHunter --import <image>` imports a disc image from the command line.

**Releasing:** CI builds every push to `main`. To publish a version, raise the version in `CMakeLists.txt`
and add its section to `CHANGELOG.md` in the same push. CI then builds the Mac and Windows downloads and
publishes them as release `vX.Y.Z`. Pushes that don't change the version publish nothing.

## How it works

```
src/
  cpu.cpp       32-bit x86 interpreter (i486 + x87)      emu.cpp      guest memory, heap, PE loader, API thunks
  kernel32.cpp  files, memory, strings                    user32.cpp   windows, messages, timers, input
  gdi32.cpp     8-bit DCs, DIB sections, palettes         advapi32.cpp the game's registry key; WINMM
  ddraw.cpp     DirectDraw 5 + palette → true colour      windirect.cpp SciTech WinDirect 6.2 and PM/Pro
  mss.cpp       Miles Sound System sample API + mixer     host_sdl.cpp window, scaling, input, audio
  importer.cpp  reads the CD image (ISO 9660, .cue/.bin)  welcome.cpp  first-run screen
  gameicon.cpp  the game's icon, read from DUCKHUNT.EXE   platform*    file dialog, macOS Finder icon
docs/REVERSE_ENGINEERING.md   what the game needs from Windows, and why
```

The interpreter and file system started life in the [Yukon Trail port](https://github.com/vanseters/YukonTrail).

## Legal

This is an unofficial fan project, not affiliated with Oquirrh Productions or Browning. *The Browning Duck
Hunter* is © 1998 Oquirrh Productions; Browning is a trademark of its owner. The game's program, art and
sound come only from the user's own CD; the one exception is the screenshot in `docs/`, shown to illustrate
the port.

The port's source code is licensed under the GNU General Public License v3.0 (see `LICENSE`). SDL2 is used
under the zlib license and FreeType under the FreeType License. The fonts in `fonts/` are renamed subsets of
the Liberation fonts, under the SIL Open Font License 1.1.
