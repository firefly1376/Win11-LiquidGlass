param(
    [Parameter(Mandatory=$true)]
    [ValidateSet('taskbar', 'start', 'control', 'notification', 'desktop')]
    [string]$Mode,
    [string]$OutDir = '',
    [string]$Tag = '',
    [int]$OpenDelayMs = 850,
    [switch]$NoKey
)

$ErrorActionPreference = 'Stop'
if ([string]::IsNullOrWhiteSpace($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) 'debug'
}
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

Add-Type -AssemblyName System.Drawing
Add-Type @"
using System;
using System.Runtime.InteropServices;
public class ScreenCapUtil {
    [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr v);
    [DllImport("user32.dll")] public static extern int GetSystemMetrics(int idx);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindowW(string cls, string title);
    [DllImport("user32.dll")] public static extern IntPtr SendMessageW(IntPtr h, uint msg, IntPtr wp, IntPtr lp);
    [DllImport("user32.dll")] public static extern void keybd_event(byte bVk, byte bScan, uint dwFlags, UIntPtr dwExtraInfo);

    public const uint KEYEVENTF_KEYUP = 0x0002;
    public const byte VK_LWIN = 0x5B;
    public const byte VK_A = 0x41;
    public const byte VK_N = 0x4E;
    public const byte VK_ESCAPE = 0x1B;
    public const uint WM_LGP_FREEZE_SNAP = 0x8000 + 200;
    public const uint WM_LGP_UNFREEZE_SNAP = 0x8000 + 201;

    public static IntPtr FindOverlay() {
        return FindWindowW("LiquidGlassPanelsGlassWnd", null);
    }
    public static void InitDpi() {
        SetProcessDpiAwarenessContext(new IntPtr(-4));
    }
    public static void TapKey(byte vk) {
        keybd_event(vk, 0, 0, UIntPtr.Zero);
        System.Threading.Thread.Sleep(40);
        keybd_event(vk, 0, KEYEVENTF_KEYUP, UIntPtr.Zero);
    }
    public static void WinCombo(byte vk) {
        keybd_event(VK_LWIN, 0, 0, UIntPtr.Zero);
        System.Threading.Thread.Sleep(40);
        keybd_event(vk, 0, 0, UIntPtr.Zero);
        System.Threading.Thread.Sleep(50);
        keybd_event(vk, 0, KEYEVENTF_KEYUP, UIntPtr.Zero);
        System.Threading.Thread.Sleep(40);
        keybd_event(VK_LWIN, 0, KEYEVENTF_KEYUP, UIntPtr.Zero);
    }
}
"@

[ScreenCapUtil]::InitDpi() | Out-Null
$w = [ScreenCapUtil]::GetSystemMetrics(0)
$h = [ScreenCapUtil]::GetSystemMetrics(1)

$prefix = if ($Tag) { "${Mode}_${Tag}" } else { $Mode }
$fullPath = Join-Path $OutDir "${prefix}_full.png"
$cropPath = Join-Path $OutDir "${prefix}_crop.png"

$overlay = [ScreenCapUtil]::FindOverlay()
Write-Host "Overlay HWND: 0x$($overlay.ToInt64().ToString('X'))"
$didOpen = $false
$didFreeze = $false

try {
    if (-not $NoKey -and $Mode -in @('start', 'control', 'notification')) {
        # Ensure clean starting state
        [ScreenCapUtil]::TapKey([ScreenCapUtil]::VK_ESCAPE)
        Start-Sleep -Milliseconds 300

        switch ($Mode) {
            'start'        { [ScreenCapUtil]::TapKey([ScreenCapUtil]::VK_LWIN) }
            'control'      { [ScreenCapUtil]::WinCombo([ScreenCapUtil]::VK_A) }
            'notification' { [ScreenCapUtil]::WinCombo([ScreenCapUtil]::VK_N) }
        }
        $didOpen = $true
        Start-Sleep -Milliseconds $OpenDelayMs

        $overlay = [ScreenCapUtil]::FindOverlay()
        if ($overlay -ne [IntPtr]::Zero) {
            $fr = [ScreenCapUtil]::SendMessageW($overlay, [ScreenCapUtil]::WM_LGP_FREEZE_SNAP, [IntPtr]::Zero, [IntPtr]::Zero)
            Write-Host "Freeze SendMessage result: $fr"
            $didFreeze = $true
            # Give bridge HeartbeatThread (80ms) + Composition render time to apply WDA_NONE
            Start-Sleep -Milliseconds 300
        } else {
            Write-Host "WARN: LiquidGlassPanelsGlassWnd not found!"
        }
    }

    $bmp = New-Object System.Drawing.Bitmap($w, $h)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.CopyFromScreen(0, 0, 0, 0, (New-Object System.Drawing.Size($w, $h)))
    $g.Dispose()
    $bmp.Save($fullPath, [System.Drawing.Imaging.ImageFormat]::Png)

    # Create zoomed crop matching target surface
    $cropRect = switch ($Mode) {
        'taskbar'      { New-Object System.Drawing.Rectangle(0, [Math]::Max(0, $h - 180), $w, [Math]::Min(180, $h)) }
        'start'        { New-Object System.Drawing.Rectangle([Math]::Max(0, [int]($w * 0.22)), 0, [Math]::Min([int]($w * 0.56), $w), $h) }
        'control'      { New-Object System.Drawing.Rectangle([Math]::Max(0, $w - 780), [Math]::Max(0, $h - 900), [Math]::Min(780, $w), [Math]::Min(900, $h)) }
        'notification' { New-Object System.Drawing.Rectangle([Math]::Max(0, $w - 780), 0, [Math]::Min(780, $w), $h) }
        default        { New-Object System.Drawing.Rectangle(0, 0, $w, $h) }
    }
    $crop = $bmp.Clone($cropRect, $bmp.PixelFormat)
    $crop.Save($cropPath, [System.Drawing.Imaging.ImageFormat]::Png)
    $crop.Dispose()
    $bmp.Dispose()

    Write-Host "Captured ${w}x${h}: $fullPath & $cropPath"
}
finally {
    if ($didFreeze -and $overlay -ne [IntPtr]::Zero) {
        [void][ScreenCapUtil]::SendMessageW($overlay, [ScreenCapUtil]::WM_LGP_UNFREEZE_SNAP, [IntPtr]::Zero, [IntPtr]::Zero)
    }
    if ($didOpen) {
        Start-Sleep -Milliseconds 100
        [ScreenCapUtil]::TapKey([ScreenCapUtil]::VK_ESCAPE)
        Start-Sleep -Milliseconds 250
    }
}
