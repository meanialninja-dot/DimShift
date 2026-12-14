$ErrorActionPreference = "Stop"

$exePath = Join-Path $PSScriptRoot "DimShift.exe"
if (-not (Test-Path -LiteralPath $exePath)) {
    throw "DimShift.exe not found in $PSScriptRoot"
}

$desktop = [Environment]::GetFolderPath("Desktop")
$lnkPath = Join-Path $desktop "DimShift.lnk"

$shell = New-Object -ComObject WScript.Shell
$shortcut = $shell.CreateShortcut($lnkPath)
$shortcut.TargetPath = $exePath
$shortcut.WorkingDirectory = $PSScriptRoot
$shortcut.IconLocation = "$exePath,0"
$shortcut.Description = "DimShift Multi-Monitor Brightness & Night Warmth Utility"
$shortcut.Save()

Write-Host "Desktop shortcut created: $lnkPath"
