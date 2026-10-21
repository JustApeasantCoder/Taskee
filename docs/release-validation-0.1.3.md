# Taskee 0.1.3 release validation

Validated on Windows 11 x64 on 2026-10-21.

## Changes and final review

- Hover history now retains one hour. A fixed logarithmic age scale expands
  recent seconds and gradually compresses older records. From right to left,
  labels read Now, −5s, −30s, −5m, and −1h. Both graph renderers use the same
  serialized time positions and retain Taskee's existing appearance.
- The review reproduced a downsampling defect: a missing sample inside a
  compressed bucket discarded extrema from before the gap. Buckets now keep
  their first/last values and extrema, with explicit breaks across missing
  readings. Highly interrupted histories use wider buckets to remain within
  the existing 240-point native limit.
- Card averages and rolling peaks/minima retain their configured windows.
  The longer graph history does not extend those windows or reset session peaks.
- Older snapshots without time positions keep their original linear axis.
  The portable user guide and version references now describe this release.

## Validation

- Native and managed Release builds succeed without warnings or errors.
- Managed core: 97 checks pass, including second-scale positions, hour retention
  at the fastest sampling interval, extrema on both sides of multiple gaps,
  heavily interrupted histories, live endpoints, and 32-card snapshot limits.
- Native policy and tooltip CTest suites pass. The tooltip suite has 16 checks
  using actual Windows controls in a private hidden XAML host.
- WPF history: 16 checks pass, including stable hover targets, shared compressed
  axis positions, gap rendering, alert thresholds, and legacy snapshots.
- The portable ZIP contains 494 files beneath one Taskee directory and excludes
  profiles, runtime state, source files, debug symbols, and logs.
- Installer install, same-version repair, and uninstall pass. All 494 installed
  files match the package by SHA-256. Four settings pages and the history graph
  examples render successfully. Settings, backups, Windows startup, and Explorer
  process identities remain unchanged throughout installer QA.
- A diagnostic with 32 cards and 7,201 samples per card measured 20 graph updates:
  approximately 33 ms average and 48 ms maximum, within the 500 ms refresh interval.
  This measures graph generation rather than sustained interactive performance.

Installer logs, hash comparisons, captures, and diagnostic artifacts are kept
under the Git-ignored build and docs/evidence directories. Published downloads
include a Windows x64 installer, a self-contained portable ZIP, and SHA-256 sums.

## Live validation boundaries

Earlier development builds attached to the primary and secondary taskbars.
The isolated renderer checks do not prove actual pointer delivery or popup
placement inside Explorer. Third-monitor rendering, hotplug, and taskbar-control
recreation have not been exercised in this release review.
