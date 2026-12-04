# Taskee 0.1.8 automatic elevated CPU access

## Change

**Start elevated CPU access automatically at sign-in** on the Sensors page
removes the UAC prompt at every sign-in. Turning it on asks for administrator
permission once. The elevated step copies the app to
`C:\Program Files\Taskee\SensorHelper` and registers the scheduled task
`Taskee elevated sensor helper` with the highest run level. SYSTEM and
administrators control the task; the user can only read and start it.

At start-up Taskee starts the helper through the task and passes the pipe name
and owner process as `$(Arg0)` and `$(Arg1)`. The task never points at the
per-user install folder, because the user can write there: a task in that
folder would let any program gain administrator access without a prompt. After
an upgrade the protected copy is older than the app, and Taskee asks once to
refresh it. Turning the option off, or uninstalling Taskee, removes the task and
the copy. The uninstaller asks for UAC only when they exist.

## Validation

Validated on Windows 11 Pro 26H2 build 26300 x64 on December 5, 2026:

- Native and managed Release builds pass with zero warnings or errors.
- Native CTest: all three suites pass. All 121 managed core checks pass.
- The UI test creates all four pages without exceptions.
- Without administrator access, `--remove-elevation` returns 0 without a
  prompt when nothing is set up, and `--install-elevation` refuses with exit
  code 5.
- The per-user 0.1.7 installation was upgraded to 0.1.8 silently after
  `Taskee.exe --exit`. All 494 installed payload files match the prepared
  package by SHA-256. Profile and backup hashes are unchanged, Explorer kept
  its process, and Taskee attached to the taskbar again.

Turning the option on needs the user's approval of a UAC prompt, so the task
registration, the elevated helper start through the task and the start-up
after a Windows restart are not yet validated.
