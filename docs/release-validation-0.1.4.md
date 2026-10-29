# Taskee 0.1.4 taskbar responsiveness

## Change

Taskbar snapshot file reads and JSON parsing, controller-file initialization,
and native log/status writes now run on one MTA worker per DLL session, shared
by all monitors. Explorer's dispatchers read a cached immutable snapshot through
a try-lock mailbox; a busy mailbox retains the dispatcher's previous snapshot.
Disk operations never hold the mailbox lock. Shutdown signals the worker without
joining a blocked disk operation. Queued diagnostics are bounded to 256 lines;
status updates coalesce by filename. Controller handles and cached JSON are
released when the worker finishes, even though the inactive DLL remains loaded.

Windows documents JsonObject as agile with threading model Both:
[Microsoft JsonObject reference](https://learn.microsoft.com/en-us/uwp/api/windows.data.json.jsonobject).
Parsed objects are never mutated after publication. Layout and XAML operations
remain on each taskbar's owning dispatcher. Unchanged cached snapshots skip
repeated text measurement; tray geometry and overlap checks still run every tick.

The options app serializes its configuration on its own dispatcher, then publishes
the snapshot and reads native status on a worker. Its existing update guard
prevents overlapping publications. Profiles, sampling settings, hardware
providers, and the five-second stale-snapshot cutoff are unchanged.

Native logs now include PANEL_HIDE/PANEL_SHOW reasons and monitor HWNDs,
SNAPSHOT_STALE ages/read errors, IO_SLOW operations of at least 250 ms,
UI_SAMPLE_SLOW renders of at least 100 ms (limited to once per five seconds per
taskbar), UI_TICK_GAP intervals over two seconds, and snapshot read/recovery
errors. Timestamp precision includes milliseconds. These observations help
distinguish a slow Taskee render from its reaction to another interrupted thread
or app. They do not establish the original cause of the October 29 freeze.

## Validation

Validated on Windows 11 x64 on October 29, 2026:

- Native and managed Release builds pass without warnings or errors.
- Native CTest: all three suites pass (29 policy checks, 14 session IO checks,
  and 16 real-control history-tooltip checks).
- All 97 managed core checks and all 16 isolated WPF history checks pass.
  All four options pages render successfully.
- The new session IO suite deliberately blocks reads and diagnostic writes
  while exercising cached reads, bounded output, coalescing, and nonjoining
  shutdown. Both 2,000-operation consumer loops completed within the 250 ms
  responsiveness bound while the worker stayed blocked. This is a regression
  threshold, not a high-resolution performance benchmark.
  It also checks worker-created JSON consumed from another apartment, malformed
  and oversized snapshot recovery, timestamp validation, and stop-event cleanup.
- Installer upgrade from 0.1.3 to 0.1.4 succeeds with exit code zero. All 494
  installed payload files match the prepared package by SHA-256. The installed
  app is running from the existing per-user install location.
- The primary and secondary taskbars reconnect, each with zero app, weather,
  or tray overlaps. Twenty snapshot observations over ten seconds have a maximum
  age of 509 ms. No rendering or IO-worker failures appear in the new session.
  Transient file-sharing and replacement races recover on the next worker poll
  from the retained snapshot, with no stale-data hide or render-tick warning.
- The actual Windows user's profile and backup hashes, Windows startup command,
  and both pre-existing Explorer process identities are unchanged.

The Codex process's AppData view contained a separate redirected profile. The
update and profile verification ran from an Explorer-parented native helper so
the real running app's three-row layout and settings were preserved. Temporary
QA scripts, profile backups, installer logs, hashes, captures, and installed
results are under the Git-ignored build/update-0.1.4-* directory.

No public release or remote push is part of this local update. The original
intermittent system-wide freeze has not been reproduced or conclusively
attributed. These checks establish worker isolation and a successful short live
run; they do not establish long-session system stability or manual hover feel.
