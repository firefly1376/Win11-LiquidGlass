#requires -Version 5.1
param(
    [string]$WindhawkDir = '',
    [switch]$RebuildBridge,
    [switch]$RegisterStartup,
    [switch]$Launch,
    [switch]$EnableDiagLog,
    [switch]$CreateDesktopShortcut
)

$ErrorActionPreference = 'Stop'

$BridgeVersion = '3.1.15'
$BridgeDllName = "local@liquid-glass-panel-bridge_${BridgeVersion}_301015.dll"
$BaseDir = Split-Path -Parent $PSScriptRoot
$LogDir = Join-Path $BaseDir 'logs'
New-Item -ItemType Directory -Force -Path $LogDir | Out-Null
$LogFile = Join-Path $LogDir 'apply.log'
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
        throw 'Windhawk was not found. Please install Windhawk from https://windhawk.net/ first, or pass -WindhawkDir <path>.'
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

    $compilerRaw = if ($ini.ContainsKey('CompilerPath')) { $ini['CompilerPath'] } else { 'Compiler' }
    $compilerDir = Resolve-WindhawkPath $installDir $compilerRaw

    $engineDir = $null
    if ($ini.ContainsKey('EnginePath')) {
        $engineDir = Resolve-WindhawkPath $installDir $ini['EnginePath']
    } else {
        $engRoot = Join-Path $installDir 'Engine'
        if (Test-Path $engRoot) {
            $latest = Get-ChildItem -Path $engRoot -Directory -ErrorAction SilentlyContinue |
                Sort-Object Name -Descending | Select-Object -First 1
            if ($latest) { $engineDir = $latest.FullName }
        }
    }

    $regRaw = if ($ini.ContainsKey('RegistryKey')) { $ini['RegistryKey'] } else { 'HKLM\SOFTWARE\Windhawk' }
    $regExePath = $regRaw.TrimEnd('\')
    $regProviderPath = $regExePath -replace '^HKLM\\', 'HKLM:\' -replace '^HKCU\\', 'HKCU:\'

    return [PSCustomObject]@{
        InstallDir      = $installDir
        WindhawkExe     = Join-Path $installDir 'windhawk.exe'
        AppDataDir      = $appDataDir
        CompilerDir     = $compilerDir
        EngineDir       = $engineDir
        RegExePath      = $regExePath
        RegProviderPath = $regProviderPath
    }
}

function Set-RegVal($path, $name, $value, $kind = 'String') {
    if (-not (Test-Path $path)) { New-Item -Path $path -Force | Out-Null }
    if ($kind -eq 'DWord') {
        New-ItemProperty -Path $path -Name $name -Value ([int]$value) -PropertyType DWord -Force | Out-Null
    } else {
        New-ItemProperty -Path $path -Name $name -Value ([string]$value) -PropertyType String -Force | Out-Null
    }
}

function Copy-IfChanged($src, $dst) {
    if ((Test-Path $dst) -and ((Get-FileHash -Algorithm SHA256 $src).Hash -eq (Get-FileHash -Algorithm SHA256 $dst).Hash)) {
        Write-Host "Unchanged: $dst"
        return
    }
    Copy-Item -Path $src -Destination $dst -Force
}

try {
    $isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
        [Security.Principal.WindowsBuiltInRole]::Administrator)
    if (-not $isAdmin) {
        throw 'Apply-Windhawk.ps1 must be run as Administrator.'
    }

    $wh = Find-WindhawkInfo $WindhawkDir
    Write-Host "Detected Windhawk: $($wh.InstallDir)"
    Write-Host "Windhawk AppData:  $($wh.AppDataDir)"
    Write-Host "Windhawk Registry: $($wh.RegExePath)"

    $nowEpoch = [int64][DateTimeOffset]::UtcNow.ToUnixTimeSeconds()
    $ts = Get-Date -Format 'yyyyMMdd-HHmmss'

    # 1. Preserve original backup (never overwrite an existing backup)
    $backupDir = Join-Path $BaseDir 'backup'
    New-Item -ItemType Directory -Force -Path $backupDir | Out-Null
    $existingBackups = Get-ChildItem -Path $backupDir -Filter 'windhawk-mods-backup-*.reg' -ErrorAction SilentlyContinue
    $modsRegExe = "$($wh.RegExePath)\Engine\Mods"
    if (-not $existingBackups) {
        $regBackup = Join-Path $backupDir "windhawk-mods-backup-$ts.reg"
        Write-Host "Backing up $modsRegExe -> $regBackup"
        & reg.exe export $modsRegExe $regBackup /y
        if ($LASTEXITCODE -ne 0) {
            Write-Host "NOTE: reg export returned $LASTEXITCODE (key may not exist yet on a fresh Windhawk install)."
        }
    } else {
        Write-Host "Original backup already preserved: $($existingBackups[0].FullName)"
    }

    # 2. Locate or compile bridge mod DLL
    $bridgeSrc = Join-Path $BaseDir 'mods\local@liquid-glass-panel-bridge.wh.cpp'
    if (-not (Test-Path $bridgeSrc)) { throw "Bridge source not found: $bridgeSrc" }

    $dllCandidates = @(
        (Join-Path $BaseDir "mods\$BridgeDllName"),
        (Join-Path $BaseDir "build\$BridgeDllName")
    )
    $bridgeDllSrc = $null
    if (-not $RebuildBridge) {
        foreach ($cand in $dllCandidates) {
            if (Test-Path $cand) { $bridgeDllSrc = $cand; break }
        }
    }

    if (-not $bridgeDllSrc) {
        $clangExe = Join-Path $wh.CompilerDir 'bin\clang++.exe'
        $whLib = if ($wh.EngineDir) { Join-Path $wh.EngineDir '64\windhawk.lib' } else { '' }
        if (-not (Test-Path $clangExe) -or -not (Test-Path $whLib)) {
            throw "Prebuilt $BridgeDllName not found and Windhawk compiler/lib missing ($clangExe / $whLib)."
        }
        $buildDir = Join-Path $BaseDir 'build'
        New-Item -ItemType Directory -Force -Path $buildDir | Out-Null
        $bridgeDllSrc = Join-Path $buildDir $BridgeDllName
        $rspPath = Join-Path $buildDir 'compile_bridge_deploy.rsp'
        $rspLines = @(
            '-std=c++23',
            '-O2',
            '-shared',
            '-DUNICODE',
            '-D_UNICODE',
            '-DWINVER=0x0A00',
            '-D_WIN32_WINNT=0x0A00',
            '-D_WIN32_IE=0x0A00',
            '-DNTDDI_VERSION=0x0A000008',
            '-D__USE_MINGW_ANSI_STDIO=0',
            '-DWH_MOD',
            '-DWH_MOD_ID=L\"local@liquid-glass-panel-bridge\"',
            "-DWH_MOD_VERSION=L\`"$BridgeVersion\`"",
            ($whLib -replace '\\', '/'),
            '-x',
            'c++',
            ($bridgeSrc -replace '\\', '/'),
            '-include',
            'windhawk_api.h',
            '-target',
            'x86_64-w64-mingw32',
            '-Wl,--export-all-symbols',
            '-o',
            ($bridgeDllSrc -replace '\\', '/'),
            '-lole32',
            '-loleaut32',
            '-lruntimeobject',
            '-lwindowsapp',
            '-luuid',
            '-luser32',
            '-ldwmapi'
        )
        [System.IO.File]::WriteAllLines($rspPath, $rspLines, (New-Object System.Text.UTF8Encoding($false)))
        Write-Host "Compiling bridge mod v$BridgeVersion via $clangExe..."
        & $clangExe "@$rspPath"
        if ($LASTEXITCODE -ne 0 -or -not (Test-Path $bridgeDllSrc)) {
            throw "Failed to compile $BridgeDllName (exit=$LASTEXITCODE)"
        }
    } else {
        Write-Host "Using prebuilt bridge DLL: $bridgeDllSrc"
    }

    # 3. Copy bridge mod into Windhawk AppData
    $modsSourceDir = Join-Path $wh.AppDataDir 'ModsSource'
    $modsBinDir = Join-Path $wh.AppDataDir 'Engine\Mods\64'
    New-Item -ItemType Directory -Force -Path $modsSourceDir, $modsBinDir | Out-Null

    Get-ChildItem -Path $modsBinDir -Filter 'local@liquid-glass-panel-bridge_*.dll' -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -ne $BridgeDllName } |
        ForEach-Object { Remove-Item -Path $_.FullName -Force -ErrorAction SilentlyContinue }

    Copy-IfChanged $bridgeSrc (Join-Path $modsSourceDir 'local@liquid-glass-panel-bridge.wh.cpp')
    Copy-IfChanged $bridgeDllSrc (Join-Path $modsBinDir $BridgeDllName)
    Write-Host "Installed local@liquid-glass-panel-bridge v$BridgeVersion."

    # 4. Disable conflicting stylers so bridge is the sole XAML Diagnostics consumer
    $modsRegBase = "$($wh.RegProviderPath)\Engine\Mods"
    foreach ($mod in @(
        'windows-11-taskbar-styler',
        'windows-11-start-menu-styler',
        'windows-11-notification-center-styler',
        'local@taskbar-liquid-glass-islands'
    )) {
        $p = "$modsRegBase\$mod"
        if (Test-Path $p) {
            Set-RegVal $p 'Disabled' 1 'DWord'
            Set-RegVal $p 'SettingsChangeTime' $nowEpoch 'DWord'
            Write-Host "Disabled $mod (kept intact for rollback)."
        }
    }

    # 5. Configure local@liquid-glass-panel-bridge
    $brPath = "$modsRegBase\local@liquid-glass-panel-bridge"
    $brSet = "$brPath\Settings"
    Set-RegVal $brPath 'LibraryFileName' $BridgeDllName 'String'
    Set-RegVal $brPath 'Disabled' 0 'DWord'
    Set-RegVal $brPath 'Include' 'explorer.exe|StartMenuExperienceHost.exe|ShellHost.exe|ShellExperienceHost.exe' 'String'
    Set-RegVal $brPath 'Exclude' '' 'String'
    Set-RegVal $brPath 'Architecture' 'x86-64' 'String'
    Set-RegVal $brPath 'Version' $BridgeVersion 'String'
    Set-RegVal $brPath 'SettingsChangeTime' $nowEpoch 'DWord'
    Set-RegVal $brSet 'excludePanelFromCapture' 1 'DWord'
    Set-RegVal $brSet 'disableControlCenterExclude' 0 'DWord'
    Set-RegVal $brSet 'enableDiagLog' $(if ($EnableDiagLog) { 1 } else { 0 }) 'DWord'
    Write-Host "Configured local@liquid-glass-panel-bridge v$BridgeVersion (explorer + StartMenu + ShellHost + ShellExperienceHost)."

    # 6. Restart Windhawk cleanly (injects into running explorer.exe without closing open folders)
    Write-Host 'Restarting Windhawk (-restart -tray-only)...'
    & $wh.WindhawkExe -restart -tray-only
    Start-Sleep -Seconds 3

    # 7. Restart the 3 lightweight shell popup hosts for fresh uncontested XAML slots
    foreach ($procName in @('StartMenuExperienceHost', 'ShellExperienceHost', 'ShellHost')) {
        Get-Process -Name $procName -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
        Write-Host "Restarted $procName"
    }
    Start-Sleep -Seconds 2

    # 8. Optional startup registration & detached launch
    $rendererExe = Join-Path $BaseDir 'bin\LiquidGlassPanels.exe'
    if ($RegisterStartup) {
        if (-not (Test-Path $rendererExe)) {
            Write-Host "WARN: Renderer EXE not found for startup registration: $rendererExe"
        } else {
            New-ItemProperty -Path 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run' `
                -Name 'LiquidGlassPanels' -Value "`"$rendererExe`"" -PropertyType String -Force | Out-Null
            Write-Host "Registered startup entry: `"$rendererExe`""
        }
    }

    if ($CreateDesktopShortcut) {
        if (-not (Test-Path $rendererExe)) {
            Write-Host "WARN: Renderer EXE not found for Desktop shortcut: $rendererExe"
        } else {
            $desktopDir = [Environment]::GetFolderPath('Desktop')
            if ($desktopDir -and (Test-Path $desktopDir)) {
                $shortcutPath = Join-Path $desktopDir 'Win11 Liquid Glass.lnk'
                $iconPath = Join-Path $BaseDir 'assets\liquid_glass.ico'
                $wsh = New-Object -ComObject WScript.Shell
                $sc = $wsh.CreateShortcut($shortcutPath)
                $sc.TargetPath = $rendererExe
                $sc.WorkingDirectory = Split-Path -Parent $rendererExe
                $sc.IconLocation = if (Test-Path $iconPath) { "$iconPath,0" } else { "$rendererExe,0" }
                $sc.Description = 'Launch Win11 Liquid Glass'
                $sc.Save()
                Write-Host "Created Desktop shortcut: $shortcutPath"
            } else {
                Write-Host "WARN: Desktop directory could not be resolved."
            }
        }
    }

    if ($Launch) {
        if (-not (Test-Path $rendererExe)) {
            throw "Renderer EXE not found: $rendererExe"
        }
        $existing = Get-Process -Name 'LiquidGlassPanels' -ErrorAction SilentlyContinue
        if (-not $existing) {
            $binDir = Split-Path -Parent $rendererExe
            $res = Invoke-CimMethod -ClassName Win32_Process -MethodName Create -Arguments @{
                CommandLine      = "`"$rendererExe`""
                CurrentDirectory = $binDir
            }
            Write-Host "Launched LiquidGlassPanels.exe (ReturnValue=$($res.ReturnValue), PID=$($res.ProcessId))"
        } else {
            Write-Host "LiquidGlassPanels.exe is already running (PID=$($existing[0].Id))."
        }
    }

    Write-Host "APPLY V$BridgeVersion COMPLETED SUCCESSFULLY."
}
catch {
    Write-Host "ERROR: $_" -ForegroundColor Red
    exit 1
}
finally {
    Stop-Transcript | Out-Null
}
