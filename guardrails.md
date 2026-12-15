# DimShift Guardrails
- Project lives at D:\Dimshift on Windows 11.
- Native C++20 / Win32 app compiled with MSVC x64 via GitHub Actions (.github\workflows\release.yml). Do not add external libraries or .NET dependencies.
- Keep existing resource files (src\DimShift.rc, src\DimShift.exe.manifest, src\DimShift.ico) intact.
- Save any .bat files as UTF-8 without BOM.
- Keep dimming via hardware DDC/CI plus click-through layered overlay (do not rely on GDI gamma alone for deep dimming).
- Always return multi-file updates as a single PowerShell patch script or downloadable zip so I do not have to copy-paste files manually.