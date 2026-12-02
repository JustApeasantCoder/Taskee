# Taskee 0.1.6 tray-hosted taskbar layout

## Change

Windows 11 build 26300.10075 (KB5132057) moved the system tray into
`TaskbarFrameRepeater` as its last item (a `Taskbar.TaskbarExtensionElement`).
Taskee reserved its stats region by adding the panel width to the repeater's
right margin. On the new layout that margin moved the tray along with Weather,
the panel followed the tray onto Weather, and validation hid the panel and
restored the original spacing a few seconds after every attachment.

When the tray's `SystemTray.SystemTrayFrame` is a descendant of the repeater,
Taskee now reserves the region with the left margin of the repeater item that
hosts it. The tray stays in place, Weather and app buttons move left, and the
panel occupies the gap. Older layouts keep the repeater right-margin
reservation. The tray item joins the watched controls, so its removal releases
the reservation. Restore returns the exact original margin of whichever element
was used. Session logs record the reservation mode (`tray-item-left` or
`repeater-right`) and the original margin.

## Validation

Validated on Windows 11 Pro 26H2 build 26300.10075 x64 on December 2, 2026:

- Native and managed Release builds pass with zero warnings or errors.
- Native CTest: all three suites pass. All 106 managed core checks pass.
- Before the fix, logs from both taskbars show the tray moving 261 DIP with
  the reservation (`weatherOverlap=1`, then `RESTORED`).
- With the fix, both taskbars attach in `tray-item-left` mode with an original
  tray-item left margin of 12 DIP. The trays stay at x=2372.8 and x=1972.8 DIP.
  Weather moves left by the reserved width. Both 252.8 DIP panels show with
  zero app, Weather or tray overlaps, and validation stays held.
- The per-user 0.1.5 installation was upgraded to 0.1.6 silently. All 494
  installed payload files match the prepared package by SHA-256. Profile and
  backup hashes and the Windows startup command are unchanged. Explorer kept
  PID 14784, and the installer reports no restart is needed.

`scripts/Test-Installer.ps1` was not run: it refuses to run on an account that
already has Taskee installed. The upgrade above covers install and payload
verification, but not repair or uninstall for this release. Third-monitor
rendering and the centered-taskbar layout remain untested.
