# Taskee 0.1.5 stall recovery and memory transport

## Behavior

Live taskbar snapshots and status messages use named shared memory with no
snapshot or status data files. The app creates a 1 MiB Windows paging-file-backed
mapping and a named mutex with access restricted to its user SID and SYSTEM.
The native worker opens them from a one-time bootstrap file in the unique DLL
session directory. All mutex acquisitions have a zero timeout: contention skips
an update and retains the last complete snapshot. Length limits and a protocol
version protect both ends, and snapshot length is committed after copying data.

The managed/native protocol has magic 0x5441534b and version 1 at bytes 0/4,
snapshot length/sequence at 64/72, and UTF-8 JSON starting at 96 (262144 bytes
maximum). Four status slots start at 327680 with an 8192-byte stride: HWND at 0,
UTF-8 length at 8, update tick at 16, and text at 32 (4096 bytes maximum).
Slot zero holds global status; the other slots independently serve up to three
taskbars. Replaced windows reuse the oldest slot. No mapped-channel operation
waits for a peer.

The native parser/cache worker and the bounded log writer run independently.
Status is published into shared memory; log writes cannot delay snapshot reads
or status. App logging also uses a bounded background queue. Persistent profile
saves and startup DLL/bootstrap creation still use disk.

The existing current-user-only sensor pipe is duplex. The app sends validated
refresh/Afterburner options before the first sample and after each frame. The
helper holds them in memory and never reads the profile on its sampling loop.
Configuration edits apply on the next sampling cycle without a helper restart.

After five seconds without a fresh taskbar snapshot, labels and reserved widths
stay in place and values become gray dashes. Old history popups close and their
tooltips explain that readings are unavailable. Fresh readings resume in the
same controls. Owner exit, display disable, invalid layout and removed taskbar
controls still release the reservation. This change does not promise to resolve
the separately observed system-wide pause.

## Validation

Validated on Windows 11 x64 on October 30, 2026. Release builds, three native
suites (29 policy, 16 session IO, 19 history/presentation checks), all 106 managed
core checks, all 16 isolated WPF history checks, and all four page renders pass.
Checks cover
cross-process managed/native UTF-8 snapshots and status, three independent monitor
slots, bounded frames, zero-wait contention, malformed-frame recovery, stopped
owners, continued snapshot publication while logs are blocked, and real XAML
controls retaining their target/width while stale and recovering hover ownership.

The --ipc-stall-test mode uses a temporary profile and intentionally pauses
snapshot publication for 8.5 seconds. It checks native stale status, unchanged
reservation widths, a continuing sensor pipe, and recovery after publication
resumes. It does not suspend Windows or manufacture a disk stall. The live test
passed on both taskbars: each reservation stayed at 259 DIP with zero overlaps
before, during, and after the pause. Eleven sensor frames arrived during the
test interval. Real-control checks verify that stale text becomes dashes and
that hover graphs close and recover with the original control target retained.

The per-user 0.1.4 installation was upgraded to 0.1.5 successfully. All 494
installed payload files match the prepared package by SHA-256 (temporary test
runtime sessions are excluded from payload verification). The running app uses
the actual saved three-row layout: both taskbars report connected, each 253 DIP
wide with zero overlaps. Twenty shared-memory snapshots over ten seconds have
a maximum age of 494 ms, with eight available readings. The new session creates
no panel.json or taskee-status*.txt data files and records no native rendering
or memory-worker failure.

Actual profile/backup hashes and the startup command are unchanged. Explorer
retained PID 51828 throughout the test and upgrade. The app is running in the
tray from its existing install directory. The installer reports no reboot is
needed. Native/managed test logs, UI captures, installer logs, profile backups,
stall reports and installed verification are under the Git-ignored
build/update-0.1.5-* directory. The installer and portable ZIP are in dist.

The update is local; no public release or remote push was requested. These
checks establish transport compatibility, stall handling, and short live
operation, not elimination of the original intermittent Windows-wide pause.
