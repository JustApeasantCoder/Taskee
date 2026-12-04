# Taskee 0.1.7 sensor sources and PawnIO install

## Change

Taskee keeps Libre Hardware Monitor and PawnIO, and makes more sensors work:

- The motherboard, memory, battery and PSU groups are on. Disk sensors and
  USB/serial fan controllers are opt-in on the Sensors page: SMART reads can
  wake a sleeping hard disk, and fan-controller detection writes probe bytes to
  every serial port.
- Every hardware metric has a source. CPU temperature adds an approximate ACPI
  thermal-zone mode. GPU temperature adds core, hotspot and memory. CPU power,
  GPU power, GPU usage and GPU memory can use a specific sensor. Older profiles
  keep their CPU temperature mode, because the JSON name stays `cpuSource`.
- Windows supplies GPU temperature, fan speed and power-limit use (D3DKMT), GPU
  usage and memory (GPU performance counters) and the ACPI thermal zones,
  without a driver. Libre Hardware Monitor keeps priority, then MSI Afterburner,
  then Windows. Automatic CPU temperature never uses an ACPI zone.
- Missing CPU values tell the user the next step.
- **Install PawnIO…** downloads the official installer from the
  `namazso/PawnIO.Setup` GitHub releases after confirmation, verifies its
  Authenticode signature, shows the signer and starts it through UAC after a
  second confirmation.

## Validation

Validated on Windows 11 Pro 26H2 build 26300 x64 on December 4, 2026:

- Native and managed Release builds pass with zero warnings or errors.
- Native CTest: all three suites pass. All 121 managed core checks pass.
- The UI test creates all four pages without exceptions.
- An unelevated sensor probe without PawnIO reads, from Windows, RTX 4090
  temperature, fan speed, power-limit use, usage and memory, and Intel UHD 770
  usage and memory. The native readings attach to the Libre Hardware Monitor
  RTX 4090 device. The only ACPI zone reports a fixed 27.85 °C. One sample
  takes 80 to 100 ms.
- The per-user 0.1.6 installation was upgraded to 0.1.7 silently after
  `Taskee.exe --exit`. All 494 installed payload files match the prepared
  package by SHA-256. Profile and backup hashes and the Windows startup command
  are unchanged. Explorer kept PID 12660, the installer reports no restart is
  needed, and Taskee attached to the taskbar again.

The PawnIO install flow was not run, because it installs a kernel driver. The
elevated helper with the motherboard and memory groups, disk sensors and fan
controllers remain untested.
