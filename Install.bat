@echo off
setlocal
title Win11 Liquid Glass Installer

set "BASE_DIR=%~dp0"
set "PS_SCRIPT=%~dp0scripts\Apply-Windhawk.ps1"
if not exist "%PS_SCRIPT%" (
    echo ERROR: Could not find "%PS_SCRIPT%".
    pause
    exit /b 1
)

net session >nul 2>&1
if %errorlevel% equ 0 goto :elevated
echo Requesting Administrator privileges to install the Windhawk bridge mod...
powershell.exe -NoProfile -Command "$s = $env:PS_SCRIPT; $p = Start-Process powershell.exe -Verb RunAs -Wait -PassThru -ArgumentList @('-NoProfile','-ExecutionPolicy','Bypass','-File',('\"' + $s + '\"'),'-RegisterStartup','-Launch'); exit $p.ExitCode"
set "EXIT_CODE=%errorlevel%"
goto :after_apply

:elevated
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%PS_SCRIPT%" -RegisterStartup -Launch
set "EXIT_CODE=%errorlevel%"

:after_apply

echo.
if not "%EXIT_CODE%"=="0" (
    echo Installation failed with exit code %EXIT_CODE%. Check logs\apply.log for details.
    pause
    exit /b %EXIT_CODE%
)

echo Win11 Liquid Glass installed and started successfully!
echo.
choice /c YN /n /m "Create a Desktop shortcut to launch Win11 Liquid Glass? [Y/N]: "
if errorlevel 2 goto :done
if not errorlevel 1 goto :done
powershell.exe -NoProfile -ExecutionPolicy Bypass -Command "$base = $env:BASE_DIR.TrimEnd('\'); $exe = Join-Path $base 'bin\LiquidGlassPanels.exe'; $ico = Join-Path $base 'assets\liquid_glass.ico'; $desk = [Environment]::GetFolderPath('Desktop'); if (-not (Test-Path $exe)) { Write-Host ('WARN: Renderer EXE not found: ' + $exe); exit 0 }; if (-not $desk -or -not (Test-Path $desk)) { Write-Host 'WARN: Desktop folder not found.'; exit 0 }; $lnk = Join-Path $desk 'Win11 Liquid Glass.lnk'; $ws = New-Object -ComObject WScript.Shell; $s = $ws.CreateShortcut($lnk); $s.TargetPath = $exe; $s.WorkingDirectory = (Split-Path -Parent $exe); $s.IconLocation = if (Test-Path $ico) { ($ico + ',0') } else { ($exe + ',0') }; $s.Description = 'Launch Win11 Liquid Glass'; $s.Save(); Write-Host ('Desktop shortcut created: ' + $lnk)"

:done
echo.
pause
exit /b 0
