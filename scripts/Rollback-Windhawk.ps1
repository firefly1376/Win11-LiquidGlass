#requires -Version 5.1
param(
    [string]$WindhawkDir = '',
    [switch]$RemoveStartup,
    [switch]$RemoveDesktopShortcut
)

$ErrorActionPreference = 'Stop'

$BaseDir = Split-Path -Parent $PSScriptRoot
$LogDir = Join-Path $BaseDir 'logs'
New-Item -ItemType Directory -Force -Path $LogDir | Out-Null
$LogFile = Join-Path $LogDir 'rollback.log'
Start-Transcript -Path $LogFile -Force | Out-Null

function Resolve-WindhawkPath([string]$installDir, [string]$rawPath) {
    $expanded = [Environment]::ExpandEnvironmentVariables($rawPath.Trim())
    if ([System.IO.Path]::IsPathRooted($expanded)) { return $expanded }
    return (Join-Path $installDir $expanded)
}

function Find-WindhawkInfo([string]$overrideDir) {
    $candidates = New-Object System.Collections.Generic.List[string]
    if (-not [string]::IsNullOrWhiteSpace($overrideDir)) {
        $candidates.Add($overrideDir)
    } else {
        $uninstallRoots = @(
            'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\*',
            'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\*',
            'HKCU:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\*'
        )
        foreach ($root in $uninstallRoots) {
            $entries = Get-ItemProperty -Path $root -ErrorAction SilentlyContinue |
                Where-Object { $_.DisplayName -like '*Windhawk*' }
            foreach ($e in $entries) {
                if (-not [string]::IsNullOrWhiteSpace($e.InstallLocation)) {
                    $candidates.Add($e.InstallLocation.Trim('"'))
                } elseif (-not [string]::IsNullOrWhiteSpace($e.DisplayIcon)) {
                    $iconDir = Split-Path -Parent ($e.DisplayIcon.Trim('"') -replace ',.*$', '')
                    if ($iconDir) { $candidates.Add($iconDir) }
                }
            }
        }
        $candidates.Add('C:\Program Files\Windhawk')
        $candidates.Add('C:\Program Files (x86)\Windhawk')
        $candidates.Add('D:\Windhawk')
        $candidates.Add('E:\Windhawk')
        if ($env:LOCALAPPDATA) {
            $candidates.Add((Join-Path $env:LOCALAPPDATA 'Programs\Windhawk'))
        }
    }

    $installDir = $null
    foreach ($c in $candidates) {
        if ($c -and (Test-Path (Join-Path $c 'windhawk.exe'))) {
            $installDir = (Resolve-Path $c).Path
            break
        }
    }
    if (-not $installDir) {
        throw 'Windhawk was not found. Please pass -WindhawkDir <path>.'
    }

    $ini = @{}
    $iniPath = Join-Path $installDir 'windhawk.ini'
    if (Test-Path $iniPath) {
        foreach ($line in (Get-Content -Path $iniPath -ErrorAction SilentlyContinue)) {
            $t = $line.Trim()
            if ($t -match '^([^=;#]+?)\s*=\s*(.+)$') {
                $ini[$matches[1].Trim()] = $matches[2].Trim()
            }
        }
    }

    $appDataRaw = if ($ini.ContainsKey('AppDataPath')) { $ini['AppDataPath'] } else { '%ProgramData%\Windhawk' }
    $appDataDir = Resolve-WindhawkPath $installDir $appDataRaw

    $regRaw = if ($ini.ContainsKey('RegistryKey')) { $ini['RegistryKey'] } else { 'HKLM\SOFTWARE\Windhawk' }
    $regExePath = $regRaw.TrimEnd('\')
    $regProviderPath = $regExePath -replace '^HKLM\\', 'HKLM:\' -replace '^HKCU\\', 'HKCU:\'

    return [PSCustomObject]@{
        InstallDir      = $installDir
        WindhawkExe     = Join-Path $installDir 'windhawk.exe'
        AppDataDir      = $appDataDir
        RegExePath      = $regExePath
        RegProviderPath = $regProviderPath
    }
}

try {
    $isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
        [Security.Principal.WindowsBuiltInRole]::Administrator)
    if (-not $isAdmin) {
        throw 'Rollback-Windhawk.ps1 must be run as Administrator.'
    }

    $wh = Find-WindhawkInfo $WindhawkDir
    Write-Host "Detected Windhawk: $($wh.InstallDir)"
    Write-Host "Windhawk AppData:  $($wh.AppDataDir)"

    # 1. Stop LiquidGlassPanels.exe if running
    Get-Process -Name 'LiquidGlassPanels' -ErrorAction SilentlyContinue | Stop-Process -Force
    Write-Host 'Stopped LiquidGlassPanels.exe (if running).'

    # 2. Remove startup entry if requested
    if ($RemoveStartup) {
        $runPath = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
        if (Get-ItemProperty -Path $runPath -Name 'LiquidGlassPanels' -ErrorAction SilentlyContinue) {
            Remove-ItemProperty -Path $runPath -Name 'LiquidGlassPanels' -Force
            Write-Host 'Removed HKCU Run startup entry: LiquidGlassPanels'
        }
    }

    if ($RemoveStartup -or $RemoveDesktopShortcut) {
        $desktopDir = [Environment]::GetFolderPath('Desktop')
        if ($desktopDir -and (Test-Path $desktopDir)) {
            $shortcutPath = Join-Path $desktopDir 'Win11 Liquid Glass.lnk'
            if (Test-Path $shortcutPath) {
                $expectedExe = Join-Path $BaseDir 'bin\LiquidGlassPanels.exe'
                $wsh = New-Object -ComObject WScript.Shell
                $sc = $wsh.CreateShortcut($shortcutPath)
                if ($sc.TargetPath -and [string]::Equals($sc.TargetPath, $expectedExe, [StringComparison]::OrdinalIgnoreCase)) {
                    Remove-Item -Path $shortcutPath -Force
                    Write-Host "Removed Desktop shortcut: $shortcutPath"
                } else {
                    Write-Host "Kept unrelated Desktop shortcut (target=$($sc.TargetPath)): $shortcutPath"
                }
            }
        }
    }

    # 3. Remove custom mod registry keys
    $modsRegBase = "$($wh.RegProviderPath)\Engine\Mods"
    foreach ($mod in @('local@taskbar-liquid-glass-islands', 'local@liquid-glass-panel-bridge')) {
        $regPath = "$modsRegBase\$mod"
        if (Test-Path $regPath) {
            Remove-Item -Path $regPath -Recurse -Force
            Write-Host "Removed registry key $regPath"
        }
    }

    # 4. Remove copied mod files from Windhawk AppData
    $modsSourceDir = Join-Path $wh.AppDataDir 'ModsSource'
    $modsBinDir = Join-Path $wh.AppDataDir 'Engine\Mods\64'
    foreach ($srcFile in @(
        (Join-Path $modsSourceDir 'local@liquid-glass-panel-bridge.wh.cpp'),
        (Join-Path $modsSourceDir 'local@taskbar-liquid-glass-islands.wh.cpp')
    )) {
        if (Test-Path $srcFile) {
            Remove-Item -Path $srcFile -Force -ErrorAction SilentlyContinue
            Write-Host "Removed $srcFile"
        }
    }
    foreach ($pattern in @('local@liquid-glass-panel-bridge_*.dll', 'local@taskbar-liquid-glass-islands_*.dll')) {
        Get-ChildItem -Path $modsBinDir -Filter $pattern -ErrorAction SilentlyContinue | ForEach-Object {
            Remove-Item -Path $_.FullName -Force -ErrorAction SilentlyContinue
            Write-Host "Removed $($_.FullName)"
        }
    }

    # 5. Restore latest backup registry export
    $backupDir = Join-Path $BaseDir 'backup'
    $latest = Get-ChildItem -Path $backupDir -Filter 'windhawk-mods-backup-*.reg' -ErrorAction SilentlyContinue |
              Sort-Object LastWriteTime -Descending | Select-Object -First 1
    if ($latest) {
        foreach ($styler in @('windows-11-start-menu-styler', 'windows-11-notification-center-styler')) {
            $sKey = "$modsRegBase\$styler\Settings"
            if (Test-Path $sKey) {
                Remove-Item -Path $sKey -Recurse -Force
            }
        }
        Write-Host "Importing backup: $($latest.FullName)"
        & reg.exe import $latest.FullName
        if ($LASTEXITCODE -ne 0) {
            throw "reg import failed with exit code $LASTEXITCODE"
        }
    } else {
        Write-Host 'NOTE: No backup .reg found; re-enabling windows-11-taskbar-styler if installed.'
        $tbPath = "$modsRegBase\windows-11-taskbar-styler"
        if (Test-Path $tbPath) {
            New-ItemProperty -Path $tbPath -Name 'Disabled' -Value 0 -PropertyType DWord -Force | Out-Null
        }
    }

    # 6. Restart Windhawk cleanly
    Write-Host 'Restarting Windhawk (-restart -tray-only)...'
    & $wh.WindhawkExe -restart -tray-only
    Start-Sleep -Seconds 3
    Write-Host 'ROLLBACK COMPLETED SUCCESSFULLY.'
}
catch {
    Write-Host "ERROR: $_" -ForegroundColor Red
    exit 1
}
finally {
    Stop-Transcript | Out-Null
}
