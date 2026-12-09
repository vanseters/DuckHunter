# What Browning Duck Hunter needs from Windows

Notes from taking the 1998 CD apart, for anyone maintaining the port. Addresses are for the shipped
`DUCKHUNT.EXE` (633,344 bytes, linked 1998-03-21), which the importer checks for.

## The disc

| Folder | Contents | Used by the port |
|---|---|---|
| `DuckHunt/` | `duckhunt.exe` and its data (45 files, 27.7 MB) | yes, copied on first launch |
| `DLLs/` | `MSS32.DLL` (Miles 3.x), `WDIR62F.DLL` + `PMPRO62F.DLL` (SciTech WinDirect 6.2 / PM/Pro), their 16-bit halves, `MGLFX30.DLL` | no, reimplemented |
| `HuntDemo/`, `Mayhem/` | demos of *The Hunting Game* and *Shooting Gallery Mayhem* on the same engine | no |
| `Setup/` | installer (`autorun.exe`) and DirectX 5 redistributable | no |

## The program

`duckhunt.exe` is a 32-bit Windows 95 program (MSVC 5 runtime, statically linked). Its graphics library is
**SciTech MGL 3.0** (1996), also statically linked. It imports only a small API set: KERNEL32 (63
functions), USER32 (28), GDI32 (17), ADVAPI32 (3), WINMM (`timeGetTime`) and `mss32.dll` (23 `AIL_`
functions). Everything else is found with `LoadLibrary`/`GetProcAddress`:

* `ddraw.dll`: `DirectDrawCreate`; then COM calls on IDirectDraw, IDirectDrawSurface and IDirectDrawPalette.
  MGL first checks that `<system>\ddraw.dll` exists with `FindFirstFileA`.
* `WDIR62F.DLL` and `PMPRO62F.DLL`: MGL refuses to start without them, and resolves about 45 exports.
* `wing32.dll` and `gdi32.dll!CreateDIBSection` are probed for MGL's windowed drivers. They aren't used.

### Start-up path

1. `HKLM\SOFTWARE\Oquirrh\Settings` is read: `CDROM` (data comes from `<CDROM>DuckHunt\`), `BDHPath`,
   `DirectSound`, `DirectX`, `WinDirect`, `8bitSound`, `Debug`. If DirectX and WinDirect are both 0, DirectX is
   forced on. The port supplies the values Oquirrh's installer writes, with the data at `C:\DuckHunt\`.
2. `options.dat` (in the current directory) holds the hunters. Format: a 32-byte signature
   `"Browning Duck Hunter Options"`, a dword version `0x1050`, a byte with the selected hunter, then 0x348
   bytes of hunter records (name, bucks, inventory). It's written at exit by `0x40fd22`.
3. MGL registers only its 8-bit drivers: `SVGA8`, `LINEAR8` and `ACCEL8` when WinDirect is on, `DDRAW8` when
   DirectX is on. It calls `PM_getBIOSSelector` and `PM_allocRealSeg` (a real-mode transfer buffer) and probes
   the VESA BIOS through `PM_int86`. With no BIOS there, it uses DirectDraw.
4. DirectDraw: `SetCooperativeLevel(EXCLUSIVE | FULLSCREEN)`, `SetDisplayMode(640, 480, 8)`, one primary
   surface **without** back buffers (MGL draws straight into the locked primary), and a 256-entry palette
   attached to it. Palette fades (dawn, dusk, screen transitions) are `IDirectDrawPalette::SetEntries`.
5. Miles: `AIL_startup`, `AIL_waveOutOpen`, 16 sample handles. Sounds are RIFF/PCM images in memory, passed
   to `AIL_set_sample_file`; end-of-sample callbacks drive speech and music sequencing.

### Why it broke after Windows XP

The game only knows 8-bit palettized display modes. On Windows 7 and later, an exclusive-mode 8-bit
DirectDraw surface is emulated by the desktop compositor, and the palette is applied inconsistently, which
gives the scrambled colours. The port never shows an 8-bit mode to the host: `ddraw.cpp` keeps the
palette and converts the primary surface to 32-bit colour for every frame it presents.

## Input

MGL contains its own copy of WinDirect's message pump (around `0x414c00`). It calls `PeekMessage`, turns
`WM_MOUSEMOVE`, button and key messages into 36-byte MGL events, calls `TranslateMessage`, then removes the
`WM_CHAR` that follows to get the ASCII code. So the port has to match Windows in three details:

* `MSG.pt` must hold the cursor position. Event positions come from it, not from `lParam`.
* `TranslateMessage` must queue `WM_CHAR` immediately after the key message, and use the key state as of
  that message. `GetKeyState` is updated as messages are *retrieved*, not when keys are pressed; otherwise
  fast typing loses capitals.
* MGL's window class has `CS_DBLCLKS`, so second clicks within 500 ms arrive as `WM_LBUTTONDBLCLK`.

`lParam` carries the PC/AT scan code (bits 16–23), which MGL copies into the event.

## WinDirect and PM/Pro

`WDIR62F.DLL` is mostly ordinary Win32 code: a 100-entry event queue of 36-byte records
`{which, what, when, x, y, message, modifiers, next, prev}`, mouse-move coalescing, positions scaled from
desktop to mode coordinates, a timer tick in 18.2 Hz units (×54.925 ms), and a fullscreen popup window with
Alt-Tab suspend handling. Only the GDI shutdown/restore goes through 16-bit thunks. `windirect.cpp`
reimplements the exports with the same behaviour. PM/Pro is emulated over a fake first megabyte of PC memory
with real selectors in the CPU, and real-mode interrupts return "unsupported".

## Exit

The map's hand button asks "Exit Browning Duck Hunter?". **Yes** fades out and sets the dword at `0x483abc`,
which ends the main loop (`0x403427`); `GameExit` runs and `options.dat` is saved. The port's window close
sets the same flag, and if the game hasn't exited within 3 seconds (for example in a hunt), it calls `0x40fd22`
to save before quitting.

## Data formats

* `*.256`: graphics, in a container that starts with `"GFX "` and an image count, followed by palette
  data and the 8-bit images.
* `*.16b` / `*.8b`: sound banks (a dword count and an offset table, then packed sound records). The game
  unpacks a sound in memory into a RIFF WAVE image before passing it to `AIL_set_sample_file`: 22,050 Hz
  16-bit mono for the `.16b` set. `8bitSound` in the registry picks the `.8b` set instead. `mainmenu`,
  `credits` and `gameover` are plain WAV files.
* `FONTS.DAT`: four fonts in a dword-count + offset-table container.
* `C:\OQUIRRH.TXT`: the game's own diagnostic log (`0x44d844`), opened and appended on every call.
