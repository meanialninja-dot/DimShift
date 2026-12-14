@echo off
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0create_shortcut.ps1"
if %ERRORLEVEL% NEQ 0 (
    echo Failed to create desktop shortcut.
    pause
)
