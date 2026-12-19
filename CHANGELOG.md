# Changelog

## 1.0.3 (2026-12-18)
- Repository tidy-up: development-only test tools and unused code removed. The game plays the same.
- The Windows `.exe` shows its real version in Properties (it said 1.0.0).

## 1.0.2 (2026-12-18)
- The first launch asks you to choose your disc image. It no longer searches your Downloads, Desktop and
  Documents folders and imports what it finds.
- The game's own icon, read from your disc, is used for the window, the Dock and the taskbar, and on the Mac
  for the app in Finder.

## 1.0.1 (2026-12-08)
- Fixed a crash at start-up ("call to unimplemented mss32.dll!_AIL_register_EOS_callback@8") with another
  build of the game. The port now provides the complete Miles sound sample API.
- Each launch writes `duckhunter.log` in the data folder, to help with problem reports.
- Closing the window saves your hunters through the game's own save routine only for the exact game build
  that routine was checked against; other builds just quit.

## 1.0.0 (2026-12-08)
- First release.
