DimShift
========
Lightweight native C++20 multi-monitor brightness, 3-stage deep dimming, and
Night Warmth utility for Windows 10 and Windows 11.

Quick Start:
1. Extract this folder anywhere permanent (for example, D:\Tools\DimShift).
2. Run DimShift.exe.
3. Optional: Double-click Create_Desktop_Shortcut.bat to add a Desktop shortcut.

Features:
- Hardware-first DDC/CI backlight control (with VCP 0x10 fallback and retries)
- 3-stage deep dimming: hardware backlight -> GPU gamma LUT -> ultra-dark overlay
- Per-monitor DDC / SW mode badges
- Sticky brightness & fullscreen game gamma/overlay watchdog
- Compact dark HUD with Night Warmth, Link All, Startup, and Close-to-Tray
- 100% offline, zero telemetry, standard Windows system DLLs only

Source & Releases: https://github.com/meanialninja-dot/dimshift
Support (optional): https://ko-fi.com/meanialninjadot
