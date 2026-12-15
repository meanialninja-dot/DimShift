# DimShift

A lightweight, native C++20/Win32 multi-monitor brightness, deep dimming, and Night Warmth utility for Windows 10 and Windows 11. Zero .NET, Electron, or external runtime dependencies.

## Features

- **Hardware-First DDC/CI + 3-Stage Deep Dimming:** Directly controls your monitor's physical backlight via DDC/CI (with low-level VCP `0x10` fallback and retry handling) from `0%` down to `-50%` with zero overlay filter, then transitions smoothly into GPU gamma LUT dimming (`-50%` to `-75%`) and an ultra-dark click-through overlay (`-75%` to `-100%`) so screens can go far dimmer than hardware `0%` at night.
- **Clear DDC / SW Indicators:** Each display card shows a live `DDC` or `SW` badge so you can immediately tell whether hardware backlight control is active or if DDC/CI needs to be enabled in your monitor's OSD menu.
- **Sticky Brightness & Fullscreen Watchdog:** Tracks hardware baselines across restarts, force-commits DDC writes on slider release, and watches foreground window changes plus display gamma so brightness and Night Warmth stick reliably alongside borderless and fullscreen games.
- **Compact Dark HUD & Night Warmth:** Slim, DPI-aware dark UI with a Night Warmth blue-light slider, Link All toggle, Start with Windows, and Close-to-Tray support.

## Download & Install

1. Download the latest `DimShift-v1.0.0-win64.zip` from [GitHub Releases](https://github.com/meanialninja-dot/dimshift/releases).
2. Extract the folder anywhere permanent (for example, `D:\Tools\DimShift`).
3. Run `DimShift.exe` (optional: double-click `Create_Desktop_Shortcut.bat` for a Desktop shortcut).

> **Note on Windows SmartScreen:** DimShift is an independent, unsigned open-source app. On first launch, Windows SmartScreen may show "Windows protected your PC." You can verify the binary against `SHA256SUMS.txt` or inspect the public GitHub Actions MSVC build log, then click **More info -> Run anyway**.

## Build From Source (Windows MSVC)

Open an **x64 Native Tools Command Prompt for Visual Studio** in the repo root and run:

```bat
mkdir build
rc /nologo /i src /fo build\DimShift.res src\DimShift.rc
cl /nologo /std:c++20 /O2 /EHsc /W3 /MT /utf-8 /D_CRT_SECURE_NO_WARNINGS /DUNICODE /D_UNICODE /DWINVER=0x0A00 /D_WIN32_WINNT=0x0A00 src\dimshift.cpp build\DimShift.res /Fe:build\DimShift.exe /link /SUBSYSTEM:WINDOWS /ENTRY:wWinMainCRTStartup user32.lib gdi32.lib shell32.lib advapi32.lib dxva2.lib
```

## Support Development

DimShift is free to use. If it saves your eyes during late-night sessions and you want to support future updates (or help fund a signed Microsoft Store release), you can leave a tip on [Ko-fi](https://ko-fi.com/meanialninjadot).
