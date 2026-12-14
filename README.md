# DimShift

A lightweight, native C++20/Win32 multi-monitor brightness, deep dimming, and Night Warmth utility for Windows 10 and Windows 11. Zero .NET, Electron, or external runtime dependencies.

## Features
https://github.com/user-attachments/assets/e5b10acc-a783-48c8-895f-1c91e0f3d770

- **Multi-Monitor Hardware DDC/CI + Deep Dimming:** Controls hardware monitor brightness via DDC/CI and seamlessly transitions into a 3-stage deep dim (gamma ramp + up to 88% click-through black overlay) so your screen can go far dimmer than hardware 0% at night.
- **Rec. 709 Luminance-Matched Night Warmth:** Smoothly warms color temperature without crushing perceived brightness.
- **Fullscreen Game Gamma Watchdog:** Automatically defends your gamma and warmth settings against fullscreen games that try to reset display gamma.
- **Zero Bloat & Offline:** Single native Win32 binary using standard Windows system DLLs only, with optional Start with Windows and Close-to-Tray support.

## Download & Install

1. Download the latest `DimShift-v1.0.0-win64.zip` from [GitHub Releases](https://github.com/meanialninja-dot/dimshift/releases).
2. Extract the folder anywhere permanent (for example, `C:\Tools\DimShift`).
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
