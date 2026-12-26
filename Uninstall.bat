@echo off
setlocal
title Win11 Liquid Glass Uninstaller

set "PS_SCRIPT=%~dp0scripts\Rollback-Windhawk.ps1"
if not exist "%PS_SCRIPT%" (
    echo ERROR: Could not find "%PS_SCRIPT%".
    pause
    exit /b 1
)

net session >nul 2>&1
if %errorlevel% equ 0 (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%PS_SCRIPT%" -RemoveStartup
    set "EXIT_CODE=%errorlevel%"
) else (
    echo Requesting Administrator privileges to remove the Windhawk bridge mod...
    powershell.exe -NoProfile -Command "$s = $env:PS_SCRIPT; $p = Start-Process powershell.exe -Verb RunAs -Wait -PassThru -ArgumentList @('-NoProfile','-ExecutionPolicy','Bypass','-File',('\"' + $s + '\"'),'-RemoveStartup'); exit $p.ExitCode"
    set "EXIT_CODE=%errorlevel%"
)

echo.
if %EXIT_CODE% equ 0 (
    echo Win11 Liquid Glass uninstalled and Windhawk settings restored.
) else (
    echo Uninstall failed with exit code %EXIT_CODE%. Check logs\rollback.log for details.
)
pause
exit /b %EXIT_CODE%
