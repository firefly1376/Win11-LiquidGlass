@echo off
setlocal
title Win11 Liquid Glass Uninstaller

set "BASE_DIR=%~dp0"
set "PS_SCRIPT=%~dp0scripts\Rollback-Windhawk.ps1"
if not exist "%PS_SCRIPT%" (
    echo ERROR: Could not find "%PS_SCRIPT%".
    pause
    exit /b 1
)

net session >nul 2>&1
if %errorlevel% equ 0 goto :elevated
echo Requesting Administrator privileges to remove the Windhawk bridge mod...
powershell.exe -NoProfile -Command "$s = $env:PS_SCRIPT; $p = Start-Process powershell.exe -Verb RunAs -Wait -PassThru -ArgumentList @('-NoProfile','-ExecutionPolicy','Bypass','-File',('\"' + $s + '\"'),'-RemoveStartup'); exit $p.ExitCode"
set "EXIT_CODE=%errorlevel%"
goto :after_rollback

:elevated
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%PS_SCRIPT%" -RemoveStartup
set "EXIT_CODE=%errorlevel%"

:after_rollback
echo.
if not "%EXIT_CODE%"=="0" (
    echo Uninstall failed with exit code %EXIT_CODE%. Check logs\rollback.log for details.
    pause
    exit /b %EXIT_CODE%
)
powershell.exe -NoProfile -ExecutionPolicy Bypass -Command "$base = $env:BASE_DIR.TrimEnd('\'); $exe = Join-Path $base 'bin\LiquidGlassPanels.exe'; $desk = [Environment]::GetFolderPath('Desktop'); if ($desk -and (Test-Path $desk)) { $lnk = Join-Path $desk 'Win11 Liquid Glass.lnk'; if (Test-Path $lnk) { $ws = New-Object -ComObject WScript.Shell; $s = $ws.CreateShortcut($lnk); if ($s.TargetPath -and [string]::Equals($s.TargetPath, $exe, [StringComparison]::OrdinalIgnoreCase)) { Remove-Item -Path $lnk -Force; Write-Host ('Removed Desktop shortcut: ' + $lnk) } } }"
echo Win11 Liquid Glass uninstalled and Windhawk settings restored.
pause
exit /b 0
