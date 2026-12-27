#requires -Version 5.1
param(
    [string]$WindhawkDir = '',
    [string]$Version = '1.2.2',
    [switch]$RegenerateIcon,
    [switch]$SelfTest,
    [switch]$Package
)

$ErrorActionPreference = 'Stop'

$BridgeVersion = '3.1.15'
$BridgeDllName = "local@liquid-glass-panel-bridge_${BridgeVersion}_301015.dll"
$BaseDir = Split-Path -Parent $PSScriptRoot
$BuildDir = Join-Path $BaseDir 'build'
$BinDir = Join-Path $BaseDir 'bin'
$AssetsDir = Join-Path $BaseDir 'assets'
$DistDir = Join-Path $BaseDir 'dist'

New-Item -ItemType Directory -Force -Path $BuildDir, $BinDir, $AssetsDir | Out-Null

function Resolve-WindhawkPath([string]$installDir, [string]$rawPath) {
    $expanded = [Environment]::ExpandEnvironmentVariables($rawPath.Trim())
    if ([System.IO.Path]::IsPathRooted($expanded)) { return $expanded }
    return (Join-Path $installDir $expanded)
}

function Find-WindhawkToolchain([string]$overrideDir) {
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
        throw 'Windhawk toolchain not found. Install Windhawk or pass -WindhawkDir <path>.'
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

    $clangExe = Join-Path $compilerDir 'bin\clang++.exe'
    $whLib = if ($engineDir) { Join-Path $engineDir '64\windhawk.lib' } else { '' }
    if (-not (Test-Path $clangExe)) { throw "clang++.exe not found: $clangExe" }
    if (-not (Test-Path $whLib)) { throw "windhawk.lib not found: $whLib" }

    return [PSCustomObject]@{
        InstallDir = $installDir
        ClangExe   = $clangExe
        WhLib      = $whLib
    }
}

$tc = Find-WindhawkToolchain $WindhawkDir
Write-Host "Using Windhawk toolchain: $($tc.InstallDir)"
Write-Host "  Compiler: $($tc.ClangExe)"
Write-Host "  Library:  $($tc.WhLib)"

# 1. Generate icon if missing or requested
$icoPath = Join-Path $AssetsDir 'liquid_glass.ico'
$iconScript = Join-Path $PSScriptRoot 'Build-IconAndEmbed.ps1'
if ($RegenerateIcon -or -not (Test-Path $icoPath)) {
    Write-Host 'Generating custom Liquid Glass icon...'
    & $iconScript -GenerateIcon
} else {
    Write-Host "Using existing icon: $icoPath"
}

# 2. Compile bridge mod DLL
$bridgeSrc = Join-Path $BaseDir 'mods\local@liquid-glass-panel-bridge.wh.cpp'
$bridgeOut = Join-Path $BuildDir $BridgeDllName
$bridgeRsp = Join-Path $BuildDir 'compile_bridge_release.rsp'
$bridgeLines = @(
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
    ($tc.WhLib -replace '\\', '/'),
    '-x',
    'c++',
    ($bridgeSrc -replace '\\', '/'),
    '-include',
    'windhawk_api.h',
    '-target',
    'x86_64-w64-mingw32',
    '-Wl,--export-all-symbols',
    '-o',
    ($bridgeOut -replace '\\', '/'),
    '-lole32',
    '-loleaut32',
    '-lruntimeobject',
    '-lwindowsapp',
    '-luuid',
    '-luser32',
    '-ldwmapi'
)
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
[System.IO.File]::WriteAllLines($bridgeRsp, $bridgeLines, $utf8NoBom)
Write-Host "Compiling bridge mod v$BridgeVersion -> $bridgeOut"
& $tc.ClangExe "@$bridgeRsp"
if ($LASTEXITCODE -ne 0 -or -not (Test-Path $bridgeOut)) {
    throw "Bridge mod compilation failed (exit=$LASTEXITCODE)"
}

# 3. Compile renderer EXE
$rendererSrc = Join-Path $BaseDir 'src\main.cpp'
$rendererOut = Join-Path $BinDir 'LiquidGlassPanels.exe'
$rendererRsp = Join-Path $BuildDir 'compile_renderer_release.rsp'
$srcDirFwd = (Join-Path $BaseDir 'src') -replace '\\', '/'
$rendererLines = @(
    '-std=c++23',
    '-O2',
    '-mwindows',
    '-municode',
    '-DUNICODE',
    '-D_UNICODE',
    '-DWINVER=0x0A00',
    '-D_WIN32_WINNT=0x0A00',
    '-D_WIN32_IE=0x0A00',
    '-DNTDDI_VERSION=0x0A000008',
    '-D__USE_MINGW_ANSI_STDIO=0',
    '-target',
    'x86_64-w64-mingw32',
    "-I$srcDirFwd",
    ($rendererSrc -replace '\\', '/'),
    '-o',
    ($rendererOut -replace '\\', '/'),
    '-Wl,-Bstatic',
    '-lc++',
    '-lc++abi',
    '-lunwind',
    '-lwinpthread',
    '-Wl,-Bdynamic',
    '-ld3d11',
    '-ld3dcompiler',
    '-ldxgi',
    '-ldcomp',
    '-ldwmapi',
    '-lwindowsapp',
    '-lole32',
    '-loleaut32',
    '-lruntimeobject',
    '-luuid',
    '-luser32',
    '-lgdi32',
    '-lshell32',
    '-ladvapi32',
    '-lwinmm'
)
[System.IO.File]::WriteAllLines($rendererRsp, $rendererLines, $utf8NoBom)
Write-Host "Compiling renderer -> $rendererOut"
& $tc.ClangExe "@$rendererRsp"
if ($LASTEXITCODE -ne 0 -or -not (Test-Path $rendererOut)) {
    throw "Renderer compilation failed (exit=$LASTEXITCODE)"
}

# 4. Embed custom icon
Write-Host "Embedding icon into $rendererOut..."
& $iconScript -EmbedExe $rendererOut

# 5. Optional self-test
if ($SelfTest) {
    Write-Host 'Running LiquidGlassPanels.exe --self-test...'
    $p = Start-Process -FilePath $rendererOut -ArgumentList '--self-test' -Wait -PassThru
    Write-Host "SELFTEST_EXIT=$($p.ExitCode)"
    if ($p.ExitCode -ne 0) {
        throw "Self-test failed with exit code $($p.ExitCode)"
    }
    $logPath = Join-Path $BaseDir 'logs\renderer.log'
    if (Test-Path $logPath) {
        Get-Content -Path $logPath -Tail 12 | ForEach-Object { Write-Host $_ }
    }
}

# 6. Optional distributable ZIP packaging
if ($Package) {
    New-Item -ItemType Directory -Force -Path $DistDir | Out-Null
    $pkgName = "Win11-LiquidGlass-v$Version-x64"
    $stageDir = Join-Path $DistDir $pkgName
    $zipPath = Join-Path $DistDir "$pkgName.zip"
    $sumsPath = Join-Path $DistDir 'SHA256SUMS.txt'

    if (Test-Path $stageDir) { Remove-Item -Path $stageDir -Recurse -Force }
    if (Test-Path $zipPath) { Remove-Item -Path $zipPath -Force }

    New-Item -ItemType Directory -Force -Path `
        (Join-Path $stageDir 'bin'),
        (Join-Path $stageDir 'assets'),
        (Join-Path $stageDir 'mods'),
        (Join-Path $stageDir 'scripts') | Out-Null

    $copyMap = @{
        'Install.bat'                                    = 'Install.bat'
        'Uninstall.bat'                                  = 'Uninstall.bat'
        'README.md'                                      = 'README.md'
        'LICENSE'                                        = 'LICENSE'
        'config.json'                                    = 'config.json'
        'bin\LiquidGlassPanels.exe'                      = 'bin\LiquidGlassPanels.exe'
        'assets\liquid_glass.ico'                        = 'assets\liquid_glass.ico'
        'assets\liquid_glass_256.png'                    = 'assets\liquid_glass_256.png'
        'mods\local@liquid-glass-panel-bridge.wh.cpp'    = 'mods\local@liquid-glass-panel-bridge.wh.cpp'
        "build\$BridgeDllName"                           = "mods\$BridgeDllName"
        'scripts\Apply-Windhawk.ps1'                     = 'scripts\Apply-Windhawk.ps1'
        'scripts\Rollback-Windhawk.ps1'                  = 'scripts\Rollback-Windhawk.ps1'
        'scripts\Build.ps1'                              = 'scripts\Build.ps1'
        'scripts\Build-IconAndEmbed.ps1'                 = 'scripts\Build-IconAndEmbed.ps1'
    }
    foreach ($kv in $copyMap.GetEnumerator()) {
        $src = Join-Path $BaseDir $kv.Key
        $dst = Join-Path $stageDir $kv.Value
        if (-not (Test-Path $src)) {
            throw "Required package file missing: $src"
        }
        Copy-Item -Path $src -Destination $dst -Force
    }

    Write-Host "Compressing $stageDir -> $zipPath"
    Compress-Archive -Path $stageDir -DestinationPath $zipPath -CompressionLevel Optimal -Force

    $hash = (Get-FileHash -Algorithm SHA256 -Path $zipPath).Hash.ToLowerInvariant()
    [System.IO.File]::WriteAllText($sumsPath, "$hash  $pkgName.zip`n", $utf8NoBom)

    # Remove only the temporary staging folder created above
    Remove-Item -Path $stageDir -Recurse -Force

    Write-Host "PACKAGE_OK: $zipPath ($((Get-Item $zipPath).Length) bytes)"
    Write-Host "SHA256: $hash"
}

Write-Host 'BUILD COMPLETED SUCCESSFULLY.'
