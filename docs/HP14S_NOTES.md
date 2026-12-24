# HP 14s-dq5xxx Patch Notes (v0.9.2-hp14s.2)

Branches: hp14s-0.9.0 and main (based on b00t0x/WhateverXe 0.9.0).
Target: HP Laptop 14s-dq5xxx, Intel UHD Graphics 8086:46b3 rev 0x0c (Alder Lake-U 64 EU), AUO eDP 6 bpc panel, macOS Sonoma 14.8.9 (23J631).

## Changes in v0.9.2-hp14s.2 (on top of v0.9.2-hp14s and BLSmoother)

- kern_tgl_hangfix.hpp: converted sIecpStat, sSemStats, and engine counters (kicks, cleared, detected) to __atomic_* operations to remove races between thread_call and IORegistry reads; guarded forcewake release in iecpTimerCallback and semKickTimerCallback on actual acquisition / non-0xFFFFFFFF ack (safe on GPU D3 transition); aborted wrapCheckForProgress 50x2 ms loop immediately when sleep flags set.
- kern_display13_dither.hpp: added null-guard on IORegistryEntry::getRegistryRoot(). Read-only telemetry by default; enables 6-bit eDP spatial dithering (PIPE_MISC_A bit 0x10, type 00b) only when boot-arg -wex-d13-dither is present on active Combo DDI A/B 6 bpc eDP.

## Live verification (internal EFI, 2026-12-24)

```text
WhateverXe 0.9.2 (REL-092-2026-12-23)
TGLHangFixGate = Yes
WEXDisplay13DitherEnabled = Yes
WEXDisplay13DitherLive: curPipeMisc = 0x1800050 (bit 0x10 = 1, active before & after sleep/wake)
IntelAccelerator recoveryCount = 0 after Metal 2 / OpenGL 4.1 / IOSurface / VideoToolbox stress
```

Active boot-args: -allow3d -disablegfxfirmware -igfxdvmt -nodisplaysleepDC6 dc6config=0 -wex-d13-sleep-wells -wex-d13-dither
Binary SHA-256: 388f3c633e714e8c4bf72389187e10aef1538f8bf58a40ae0ee61e98d600ddc1
Info.plist SHA-256: e468a9a6e885c9fe88a9a76dcf111c09b30cfef58f243c42a5df77ddec1376b2

## Notes for future sessions

- Keep -nodisplaysleepDC6 dc6config=0 on Alder Lake to prevent EL-null panics during DC6 transitions.
- WEXScanlineKickReady = No on certain offsets is expected when Tiger Lake offsets do not match Alder Lake-U.
- Do not re-add -wex-noccs (keeping EnableMultiContext = 1 prevents RCS darkwake exit hangs).
