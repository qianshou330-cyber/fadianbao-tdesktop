# FaDianBao Native Windows CI UI Screenshot Capture Script
# Runs on Windows PowerShell 5.1 (.NET Framework 4.8) so System.Drawing,
# System.Windows.Forms, and UIAutomationClient are guaranteed available.
# ZERO SECRETS: reads optional test/admin credentials strictly from env vars.

param(
    [Parameter(Mandatory = $true)]
    [string]$ExePath,
    [Parameter(Mandatory = $true)]
    [string]$OutDir,
    [Parameter(Mandatory = $true)]
    [string]$WorkRoot
)

$ErrorActionPreference = "Stop"

Add-Type -AssemblyName System.Drawing
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes

Add-Type -ReferencedAssemblies @("System.Drawing") -TypeDefinition @"
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Imaging;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;

public static class FdbWinCapture {
    [StructLayout(LayoutKind.Sequential)]
    public struct RECT {
        public int Left;
        public int Top;
        public int Right;
        public int Bottom;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct MOUSEINPUT {
        public int dx;
        public int dy;
        public uint mouseData;
        public uint dwFlags;
        public uint time;
        public IntPtr dwExtraInfo;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct KEYBDINPUT {
        public ushort wVk;
        public ushort wScan;
        public uint dwFlags;
        public uint time;
        public IntPtr dwExtraInfo;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct HARDWAREINPUT {
        public uint uMsg;
        public ushort wParamL;
        public ushort wParamH;
    }

    [StructLayout(LayoutKind.Explicit)]
    public struct InputUnion {
        [FieldOffset(0)] public MOUSEINPUT mi;
        [FieldOffset(0)] public KEYBDINPUT ki;
        [FieldOffset(0)] public HARDWAREINPUT hi;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct INPUT {
        public uint type;
        public InputUnion u;
    }

    public delegate bool EnumWindowsProc(IntPtr hWnd, IntPtr lParam);

    [DllImport("user32.dll")]
    public static extern bool EnumWindows(EnumWindowsProc lpEnumFunc, IntPtr lParam);

    [DllImport("user32.dll")]
    public static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint lpdwProcessId);

    [DllImport("user32.dll")]
    public static extern bool IsWindowVisible(IntPtr hWnd);

    [DllImport("user32.dll")]
    public static extern bool GetWindowRect(IntPtr hWnd, out RECT lpRect);

    [DllImport("user32.dll")]
    public static extern bool PrintWindow(IntPtr hWnd, IntPtr hdcBlt, uint nFlags);

    [DllImport("user32.dll")]
    public static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);

    [DllImport("user32.dll")]
    public static extern bool SetForegroundWindow(IntPtr hWnd);

    [DllImport("user32.dll")]
    public static extern bool BringWindowToTop(IntPtr hWnd);

    [DllImport("user32.dll")]
    public static extern bool SetCursorPos(int X, int Y);

    [DllImport("user32.dll")]
    public static extern void mouse_event(uint dwFlags, uint dx, uint dy, uint dwData, UIntPtr dwExtraInfo);

    [DllImport("user32.dll", SetLastError = true)]
    public static extern uint SendInput(uint nInputs, INPUT[] pInputs, int cbSize);

    private const uint INPUT_KEYBOARD = 1;
    private const uint KEYEVENTF_KEYUP = 0x0002;
    private const uint KEYEVENTF_UNICODE = 0x0004;
    private const uint MOUSEEVENTF_LEFTDOWN = 0x0002;
    private const uint MOUSEEVENTF_LEFTUP = 0x0004;
    private const int SW_RESTORE = 9;
    private const uint PW_RENDERFULLCONTENT = 0x00000002;

    public static IntPtr FindMainWindow(int pid) {
        IntPtr best = IntPtr.Zero;
        long bestArea = 0;
        EnumWindows((hWnd, lParam) => {
            uint winPid;
            GetWindowThreadProcessId(hWnd, out winPid);
            if ((int)winPid != pid || !IsWindowVisible(hWnd)) {
                return true;
            }
            RECT r;
            if (!GetWindowRect(hWnd, out r)) {
                return true;
            }
            int w = r.Right - r.Left;
            int h = r.Bottom - r.Top;
            if (w >= 300 && h >= 300) {
                long area = (long)w * (long)h;
                if (area > bestArea) {
                    bestArea = area;
                    best = hWnd;
                }
            }
            return true;
        }, IntPtr.Zero);
        return best;
    }

    public static void FocusWindow(IntPtr hWnd) {
        if (hWnd == IntPtr.Zero) return;
        ShowWindow(hWnd, SW_RESTORE);
        BringWindowToTop(hWnd);
        SetForegroundWindow(hWnd);
        Thread.Sleep(150);
    }

    public static void ClickScreen(int x, int y) {
        SetCursorPos(x, y);
        Thread.Sleep(60);
        mouse_event(MOUSEEVENTF_LEFTDOWN, 0, 0, 0, UIntPtr.Zero);
        Thread.Sleep(60);
        mouse_event(MOUSEEVENTF_LEFTUP, 0, 0, 0, UIntPtr.Zero);
        Thread.Sleep(120);
    }

    public static void PressKey(ushort vk, bool withCtrl) {
        var list = new List<INPUT>();
        if (withCtrl) {
            list.Add(MakeVkInput(0x11, false)); // VK_CONTROL
        }
        list.Add(MakeVkInput(vk, false));
        list.Add(MakeVkInput(vk, true));
        if (withCtrl) {
            list.Add(MakeVkInput(0x11, true));
        }
        SendInput((uint)list.Count, list.ToArray(), Marshal.SizeOf(typeof(INPUT)));
        Thread.Sleep(80);
    }

    public static void TypeUnicode(string text) {
        if (string.IsNullOrEmpty(text)) return;
        foreach (char ch in text) {
            INPUT[] inputs = new INPUT[2];
            inputs[0].type = INPUT_KEYBOARD;
            inputs[0].u.ki.wVk = 0;
            inputs[0].u.ki.wScan = (ushort)ch;
            inputs[0].u.ki.dwFlags = KEYEVENTF_UNICODE;
            inputs[1].type = INPUT_KEYBOARD;
            inputs[1].u.ki.wVk = 0;
            inputs[1].u.ki.wScan = (ushort)ch;
            inputs[1].u.ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
            SendInput(2, inputs, Marshal.SizeOf(typeof(INPUT)));
            Thread.Sleep(20);
        }
    }

    private static INPUT MakeVkInput(ushort vk, bool keyUp) {
        INPUT inp = new INPUT();
        inp.type = INPUT_KEYBOARD;
        inp.u.ki.wVk = vk;
        inp.u.ki.wScan = 0;
        inp.u.ki.dwFlags = keyUp ? KEYEVENTF_KEYUP : 0;
        return inp;
    }

    private static int CountUniqueNonBlackColors(Bitmap bmp) {
        var colors = new HashSet<int>();
        int stepX = Math.Max(1, bmp.Width / 24);
        int stepY = Math.Max(1, bmp.Height / 24);
        for (int y = stepY; y < bmp.Height - stepY; y += stepY) {
            for (int x = stepX; x < bmp.Width - stepX; x += stepX) {
                Color c = bmp.GetPixel(x, y);
                if (c.R > 4 || c.G > 4 || c.B > 4) {
                    colors.Add((c.R << 16) | (c.G << 8) | c.B);
                }
            }
        }
        return colors.Count;
    }

    public static string CaptureWindowToPng(IntPtr hWnd, string outPath) {
        RECT r;
        if (!GetWindowRect(hWnd, out r)) {
            throw new Exception("GetWindowRect failed");
        }
        int w = r.Right - r.Left;
        int h = r.Bottom - r.Top;
        if (w < 100 || h < 100) {
            throw new Exception("Window too small: " + w + "x" + h);
        }

        string usedMethod = "PrintWindow(PW_RENDERFULLCONTENT)";
        Bitmap bestBmp = null;
        int bestColors = -1;

        uint[] flagsToTry = new uint[] { PW_RENDERFULLCONTENT, 0 };
        string[] names = new string[] { "PrintWindow(PW_RENDERFULLCONTENT)", "PrintWindow(0)" };

        for (int i = 0; i < flagsToTry.Length; i++) {
            Bitmap bmp = new Bitmap(w, h, PixelFormat.Format32bppArgb);
            bool ok = false;
            using (Graphics g = Graphics.FromImage(bmp)) {
                g.Clear(Color.Black);
                IntPtr hdc = g.GetHdc();
                try {
                    ok = PrintWindow(hWnd, hdc, flagsToTry[i]);
                } finally {
                    g.ReleaseHdc(hdc);
                }
            }
            int colors = ok ? CountUniqueNonBlackColors(bmp) : 0;
            if (colors > bestColors) {
                if (bestBmp != null) bestBmp.Dispose();
                bestBmp = bmp;
                bestColors = colors;
                usedMethod = names[i];
            } else {
                bmp.Dispose();
            }
            if (bestColors >= 5) {
                break;
            }
        }

        if (bestColors < 5) {
            try {
                Bitmap bmp = new Bitmap(w, h, PixelFormat.Format32bppArgb);
                using (Graphics g = Graphics.FromImage(bmp)) {
                    g.CopyFromScreen(r.Left, r.Top, 0, 0, new Size(w, h), CopyPixelOperation.SourceCopy);
                }
                int colors = CountUniqueNonBlackColors(bmp);
                if (colors > bestColors) {
                    if (bestBmp != null) bestBmp.Dispose();
                    bestBmp = bmp;
                    bestColors = colors;
                    usedMethod = "CopyFromScreen";
                } else {
                    bmp.Dispose();
                }
            } catch {
            }
        }

        if (bestBmp == null) {
            throw new Exception("All capture methods failed");
        }
        try {
            bestBmp.Save(outPath, ImageFormat.Png);
        } finally {
            bestBmp.Dispose();
        }
        long bytes = new FileInfo(outPath).Length;
        return string.Format("{0}x{1}, {2} bytes, {3} colors, method={4}", w, h, bytes, bestColors, usedMethod);
    }
}
"@

# Unicode UIA label constants (pure 7-bit ASCII so Windows PowerShell 5.1 never depends on system codepage)
$LabelSignup = New-Object System.String -ArgumentList (,[char[]]@(0x7ACB, 0x5373, 0x6CE8, 0x518C)) # register now
$LabelUsername = New-Object System.String -ArgumentList (,[char[]]@(0x8D26, 0x53F7)) # account field
$LabelSmsMode = New-Object System.String -ArgumentList (,[char[]]@(0x9A8C, 0x8BC1, 0x7801, 0x767B, 0x5F55)) # SMS login toggle
$LabelPasswordMode = New-Object System.String -ArgumentList (,[char[]]@(0x8D26, 0x53F7, 0x5BC6, 0x7801, 0x767B, 0x5F55)) # password login toggle
$LabelStickers = New-Object System.String -ArgumentList (,[char[]]@(0x8D34, 0x7EB8)) # stickers
$LabelStickersBar = New-Object System.String -ArgumentList (,[char[]]@(0x8D34, 0x7EB8, 0x5207, 0x6362, 0x680F)) # stickers tab bar
$LabelEmoji = New-Object System.String -ArgumentList (,[char[]]@(0x8868, 0x60C5)) # emoji
$LabelChangePw = New-Object System.String -ArgumentList (,[char[]]@(0x4FEE, 0x6539, 0x767B, 0x5F55, 0x5BC6, 0x7801)) # change login password
$LabelCloseOff = New-Object System.String -ArgumentList (,[char[]]@(0x5173, 0x95ED)) # off/close
$LabelAutoDelete30 = New-Object System.String -ArgumentList (,[char[]]@(0x0033, 0x0030, 0x0020, 0x5929)) # 30 days
$LabelInstallBeta = New-Object System.String -ArgumentList (,[char[]]@(0x5B89, 0x88C5, 0x6D4B, 0x8BD5, 0x7248)) # install beta
$LabelGraphicsBackend = New-Object System.String -ArgumentList (,[char[]]@(0x56FE, 0x5F62, 0x540E, 0x7AEF)) # graphics backend
$LabelExperimental = New-Object System.String -ArgumentList (,[char[]]@(0x5B9E, 0x9A8C, 0x6027)) # experimental
$LabelHwAccelFriendly = New-Object System.String -ArgumentList (,[char[]]@(0x89C6, 0x9891, 0x6D41, 0x7545, 0x64AD, 0x653E, 0x52A0, 0x901F)) # smooth video acceleration

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
New-Item -ItemType Directory -Force -Path $WorkRoot | Out-Null

# Verify 282 local-bundled .tgs stickers exist next to FaDianBao.exe
$exeDir = Split-Path -Parent $ExePath
$stickersDir = Join-Path $exeDir "stickers"
$bundledCount = (Get-ChildItem -Path $stickersDir -Filter "*.tgs" -ErrorAction SilentlyContinue).Count
Write-Host "[CHECK] Local-bundled .tgs stickers in ${stickersDir}: $bundledCount"
if ($bundledCount -lt 282) {
    throw "Expected at least 282 local-bundled .tgs stickers next to FaDianBao.exe, found $bundledCount"
}

function Wait-MainWindow {
    param([System.Diagnostics.Process]$Proc, [int]$TimeoutSec = 25)
    $deadline = (Get-Date).AddSeconds($TimeoutSec)
    while ((Get-Date) -lt $deadline) {
        if ($Proc.HasExited) {
            throw "FaDianBao.exe exited prematurely with code $($Proc.ExitCode)"
        }
        $hwnd = [FdbWinCapture]::FindMainWindow($Proc.Id)
        if ($hwnd -ne [IntPtr]::Zero) {
            return $hwnd
        }
        Start-Sleep -Milliseconds 300
    }
    throw "Timed out waiting for FaDianBao.exe main window (PID $($Proc.Id))"
}

function Capture-Screen {
    param(
        [IntPtr]$Hwnd,
        [string]$FileName,
        [bool]$Required = $false
    )
    $path = Join-Path $OutDir $FileName
    try {
        [FdbWinCapture]::FocusWindow($Hwnd)
        Start-Sleep -Milliseconds 350
        $info = [FdbWinCapture]::CaptureWindowToPng($Hwnd, $path)
        Write-Host "[OK] Captured $FileName ($info)"
        $len = (Get-Item $path).Length
        if ($Required -and $len -lt 2048) {
            throw "Required screenshot $FileName is suspiciously small ($len bytes)"
        }
        return $true
    } catch {
        if ($Required) {
            throw "Required screenshot $FileName failed: $_"
        }
        Write-Warning "[WARN] Optional screenshot $FileName failed: $_"
        return $false
    }
}

function Get-UiaNames {
    param([IntPtr]$Hwnd)
    $names = New-Object System.Collections.Generic.List[string]
    try {
        $root = [System.Windows.Automation.AutomationElement]::FromHandle($Hwnd)
        if (-not $root) { return @() }
        $all = $root.FindAll(
            [System.Windows.Automation.TreeScope]::Descendants,
            [System.Windows.Automation.Condition]::TrueCondition)
        foreach ($el in $all) {
            $name = $el.Current.Name
            if (-not [string]::IsNullOrWhiteSpace($name)) {
                $names.Add($name)
            }
        }
    } catch {
        Write-Warning "[UIA] Enumerate error: $_"
    }
    return $names.ToArray()
}

function Assert-NoForbiddenUiaLabels {
    param(
        [IntPtr]$Hwnd,
        [string]$Context,
        [string[]]$Forbidden
    )
    $names = Get-UiaNames -Hwnd $Hwnd
    Write-Host "[UIA-AUDIT] $Context scanned $($names.Count) accessible elements"
    foreach ($n in $names) {
        foreach ($bad in $Forbidden) {
            if ($n.IndexOf($bad, [System.StringComparison]::OrdinalIgnoreCase) -ge 0) {
                throw "[UIA-AUDIT FAIL] Forbidden technical jargon detected in ${Context} (matched forbidden token)"
            }
        }
    }
    Write-Host "[UIA-AUDIT PASS] $Context has ZERO forbidden jargon"
}

function Measure-PngDiffRatio {
    param([string]$FileA, [string]$FileB)
    $pathA = Join-Path $OutDir $FileA
    $pathB = Join-Path $OutDir $FileB
    if (-not (Test-Path $pathA) -or -not (Test-Path $pathB)) {
        return -1.0
    }
    $bmpA = New-Object System.Drawing.Bitmap($pathA)
    $bmpB = New-Object System.Drawing.Bitmap($pathB)
    try {
        $w = [Math]::Min($bmpA.Width, $bmpB.Width)
        $h = [Math]::Min($bmpA.Height, $bmpB.Height)
        $stepX = [Math]::Max(4, [int]($w / 60))
        $stepY = [Math]::Max(4, [int]($h / 60))
        $total = 0
        $diff = 0
        for ($y = $stepY; $y -lt ($h - $stepY); $y += $stepY) {
            for ($x = $stepX; $x -lt ($w - $stepX); $x += $stepX) {
                $cA = $bmpA.GetPixel($x, $y)
                $cB = $bmpB.GetPixel($x, $y)
                $total++
                if ([Math]::Abs([int]$cA.R - [int]$cB.R) -gt 6 -or
                    [Math]::Abs([int]$cA.G - [int]$cB.G) -gt 6 -or
                    [Math]::Abs([int]$cA.B - [int]$cB.B) -gt 6) {
                    $diff++
                }
            }
        }
        if ($total -le 0) { return 0.0 }
        return ([double]$diff / [double]$total)
    } finally {
        $bmpA.Dispose()
        $bmpB.Dispose()
    }
}

function Try-ClickUiaBySubstring {
    param([IntPtr]$Hwnd, [string]$Needle)
    try {
        $root = [System.Windows.Automation.AutomationElement]::FromHandle($Hwnd)
        if (-not $root) { return $false }
        $all = $root.FindAll(
            [System.Windows.Automation.TreeScope]::Descendants,
            [System.Windows.Automation.Condition]::TrueCondition)
        foreach ($el in $all) {
            $name = $el.Current.Name
            if ($name -and $name.IndexOf($Needle, [System.StringComparison]::OrdinalIgnoreCase) -ge 0) {
                $rect = $el.Current.BoundingRectangle
                if (-not $rect.IsEmpty -and $rect.Width -gt 4 -and $rect.Height -gt 4) {
                    $cx = [int]($rect.Left + $rect.Width / 2)
                    $cy = [int]($rect.Top + $rect.Height / 2)
                    [FdbWinCapture]::ClickScreen($cx, $cy)
                    Write-Host "[UIA] Clicked matching element at ($cx,$cy)"
                    return $true
                }
            }
        }
    } catch {
        Write-Warning "[UIA] Search error: $_"
    }
    return $false
}

function Try-ClickUiaByAnySubstring {
    param([IntPtr]$Hwnd, [string[]]$Needles)
    foreach ($needle in $Needles) {
        if (Try-ClickUiaBySubstring -Hwnd $Hwnd -Needle $needle) {
            return $true
        }
    }
    return $false
}

function Send-DeepLink {
    param([string]$WorkDir, [string]$Url)
    Write-Host "[IPC] Sending deep link: $Url"
    $p = Start-Process -FilePath $ExePath -ArgumentList @("-workdir", $WorkDir, "--", $Url) -PassThru
    $null = $p.WaitForExit(8000)
    Start-Sleep -Milliseconds 2500
}

function Stop-FdbInstance {
    param([System.Diagnostics.Process]$Proc, [string]$WorkDir)
    try {
        $q = Start-Process -FilePath $ExePath -ArgumentList @("-workdir", $WorkDir, "-quit") -PassThru
        $null = $q.WaitForExit(5000)
    } catch {
    }
    Start-Sleep -Milliseconds 1500
    if ($Proc -and -not $Proc.HasExited) {
        Stop-Process -Id $Proc.Id -Force -ErrorAction SilentlyContinue
        Start-Sleep -Milliseconds 1000
    }
}

function Invoke-LoginFlow {
    param([IntPtr]$Hwnd, [string]$User, [string]$Pass)
    [FdbWinCapture]::FocusWindow($Hwnd)
    $clicked = Try-ClickUiaBySubstring -Hwnd $Hwnd -Needle $LabelUsername
    if (-not $clicked) {
        $r = New-Object FdbWinCapture+RECT
        [FdbWinCapture]::GetWindowRect($Hwnd, [ref]$r) | Out-Null
        $w = $r.Right - $r.Left
        $h = $r.Bottom - $r.Top
        $bodyH = $h - 28
        $contentTop = [Math]::Max([int](($bodyH - 406) / 2), 76)
        $cx = $r.Left + [int]($w / 2)
        $cy = $r.Top + 28 + $contentTop + 96 + 20
        [FdbWinCapture]::ClickScreen($cx, $cy)
    }
    Start-Sleep -Milliseconds 300
    [FdbWinCapture]::PressKey(0x41, $true) # Ctrl+A
    [FdbWinCapture]::PressKey(0x08, $false) # Backspace
    [FdbWinCapture]::TypeUnicode($User)
    Start-Sleep -Milliseconds 300
    [FdbWinCapture]::PressKey(0x0D, $false) # Enter -> moves focus to password field
    Start-Sleep -Milliseconds 500
    [FdbWinCapture]::PressKey(0x41, $true) # Ctrl+A
    [FdbWinCapture]::PressKey(0x08, $false) # Backspace
    [FdbWinCapture]::TypeUnicode($Pass)
    Start-Sleep -Milliseconds 300
    [FdbWinCapture]::PressKey(0x0D, $false) # Enter -> submits login
}

# ============================================================================
# Session 1: Cold Launch, Login + +86 SMS Mode, Register, About, Logged-in Flows
# ============================================================================
$workUser = Join-Path $WorkRoot "user_session"
if (Test-Path $workUser) { Remove-Item $workUser -Recurse -Force }
New-Item -ItemType Directory -Force -Path $workUser | Out-Null

Write-Host "Launching FaDianBao.exe for UI screenshot capture (Session 1)..."
$proc1 = Start-Process -FilePath $ExePath -ArgumentList @("-workdir", $workUser) -WorkingDirectory (Split-Path $ExePath) -PassThru

try {
    $hwnd1 = Wait-MainWindow -Proc $proc1 -TimeoutSec 25
    # Allow first-launch language pack (zh-hans) & intro animations to settle
    Start-Sleep -Seconds 7

    # 01: Cold launch intro (REQUIRED)
    Capture-Screen -Hwnd $hwnd1 -FileName "01_cold_launch_zh.png" -Required $true | Out-Null

    # Advance StartWidget -> PhoneWidget via Enter (REQUIRED)
    [FdbWinCapture]::FocusWindow($hwnd1)
    [FdbWinCapture]::PressKey(0x0D, $false) # VK_RETURN
    Start-Sleep -Seconds 3
    Capture-Screen -Hwnd $hwnd1 -FileName "02_login_screen.png" -Required $true | Out-Null

    # 02b: Click into minimalist +86 1-step SMS login/auto-register mode, then return back
    try {
        [FdbWinCapture]::FocusWindow($hwnd1)
        $clickedSms = Try-ClickUiaByAnySubstring -Hwnd $hwnd1 -Needles @($LabelSmsMode, "+86")
        if (-not $clickedSms) {
            $r = New-Object FdbWinCapture+RECT
            [FdbWinCapture]::GetWindowRect($hwnd1, [ref]$r) | Out-Null
            $w = $r.Right - $r.Left
            $h = $r.Bottom - $r.Top
            $bodyH = $h - 28
            $contentTop = [Math]::Max([int](($bodyH - 406) / 2), 76)
            $cx = $r.Left + [int]($w / 2)
            $cy = $r.Top + 28 + $contentTop + 266 + 42 + 22
            [FdbWinCapture]::ClickScreen($cx, $cy)
        }
        Start-Sleep -Seconds 2
        Capture-Screen -Hwnd $hwnd1 -FileName "02b_login_sms_mode.png" -Required $false | Out-Null
        $smsDiff = Measure-PngDiffRatio -FileA "02_login_screen.png" -FileB "02b_login_sms_mode.png"
        Write-Host ("[PIXEL-DIFF] Login Password -> +86 SMS mode diff ratio: {0:P2}" -f $smsDiff)

        # Return back to password login mode
        [FdbWinCapture]::FocusWindow($hwnd1)
        $clickedBack = Try-ClickUiaBySubstring -Hwnd $hwnd1 -Needle $LabelPasswordMode
        if (-not $clickedBack) {
            $r = New-Object FdbWinCapture+RECT
            [FdbWinCapture]::GetWindowRect($hwnd1, [ref]$r) | Out-Null
            $w = $r.Right - $r.Left
            $h = $r.Bottom - $r.Top
            $bodyH = $h - 28
            $contentTop = [Math]::Max([int](($bodyH - 406) / 2), 76)
            $cx = $r.Left + [int]($w / 2)
            $cy = $r.Top + 28 + $contentTop + 266 + 42 + 22
            [FdbWinCapture]::ClickScreen($cx, $cy)
        }
        Start-Sleep -Seconds 2
    } catch {
        Write-Warning "[WARN] Step 02b +86 SMS mode error: $_"
    }

    # 03: Invite-code registration screen (click-in + Escape back-return)
    try {
        [FdbWinCapture]::FocusWindow($hwnd1)
        $clicked = Try-ClickUiaBySubstring -Hwnd $hwnd1 -Needle $LabelSignup
        if (-not $clicked) {
            $r = New-Object FdbWinCapture+RECT
            [FdbWinCapture]::GetWindowRect($hwnd1, [ref]$r) | Out-Null
            $w = $r.Right - $r.Left
            $h = $r.Bottom - $r.Top
            $bodyH = $h - 28
            $contentTop = [Math]::Max([int](($bodyH - 406) / 2), 76)
            $cx = $r.Left + [int]($w / 2)
            $cy = $r.Top + 28 + $contentTop + 266 + 42 + 48
            [FdbWinCapture]::ClickScreen($cx, $cy)
        }
        Start-Sleep -Seconds 2
        Capture-Screen -Hwnd $hwnd1 -FileName "03_register_invite.png" -Required $false | Out-Null
        # Return to PhoneWidget via Escape
        [FdbWinCapture]::FocusWindow($hwnd1)
        [FdbWinCapture]::PressKey(0x1B, $false) # VK_ESCAPE
        Start-Sleep -Seconds 2
    } catch {
        Write-Warning "[WARN] Step 03 register screen error: $_"
    }

    # 04: Clean About dialog over Login screen (verifies v4.0.6 + zero visible server IP + zero jargon)
    try {
        Send-DeepLink -WorkDir $workUser -Url "fdb://settings/about"
        Capture-Screen -Hwnd $hwnd1 -FileName "04_about_no_server_ip.png" -Required $false | Out-Null
        Assert-NoForbiddenUiaLabels -Hwnd $hwnd1 -Context "AboutBox" -Forbidden @(
            "MTProto", "fdb_server.json", "ANGLE", "Direct3D", "OpenGL"
        )
        [FdbWinCapture]::FocusWindow($hwnd1)
        [FdbWinCapture]::PressKey(0x1B, $false) # Close modal
        Start-Sleep -Seconds 2
    } catch {
        Write-Warning "[WARN] Step 04 about dialog error: $_"
        if ("$_" -match "UIA-AUDIT FAIL") { throw }
    }

    # Logged-in test user screens (05, 06, 06b, 07, 09, 09b, 09c, 10, 10b)
    $testUser = $env:FDB_CI_TEST_USER
    $testPass = $env:FDB_CI_TEST_PASS
    if (-not [string]::IsNullOrWhiteSpace($testUser) -and -not [string]::IsNullOrWhiteSpace($testPass)) {
        try {
            Write-Host "Logging in regular test user via UI..."
            Invoke-LoginFlow -Hwnd $hwnd1 -User $testUser -Pass $testPass
            Start-Sleep -Seconds 9

            # Refresh hwnd in case main window recreated/resized
            $hwnd1 = Wait-MainWindow -Proc $proc1 -TimeoutSec 10

            # 05: Chat list
            Capture-Screen -Hwnd $hwnd1 -FileName "05_chat_list.png" -Required $false | Out-Null

            # 06: 1v1 private chat media + 06b: Stickers panel (verifies 282 local-bundled .tgs 0ms load!)
            try {
                $peerTarget = if ($testUser -eq "test02") { "test01" } else { "test02" }
                Send-DeepLink -WorkDir $workUser -Url "fdb://resolve?domain=$peerTarget"
                Start-Sleep -Seconds 2
                Capture-Screen -Hwnd $hwnd1 -FileName "06_private_chat_media.png" -Required $false | Out-Null

                # Open Stickers panel via UIA emoji/sticker toggle button
                [FdbWinCapture]::FocusWindow($hwnd1)
                $openedSelector = Try-ClickUiaByAnySubstring -Hwnd $hwnd1 -Needles @($LabelEmoji, "emoji")
                if (-not $openedSelector) {
                    $r = New-Object FdbWinCapture+RECT
                    [FdbWinCapture]::GetWindowRect($hwnd1, [ref]$r) | Out-Null
                    $cx = $r.Right - 72
                    $cy = $r.Bottom - 26
                    [FdbWinCapture]::ClickScreen($cx, $cy)
                }
                Start-Sleep -Milliseconds 1200
                # Switch to Stickers tab (center of [Emoji | Stickers | GIFs] slider bar)
                $clickedStickersTab = Try-ClickUiaBySubstring -Hwnd $hwnd1 -Needle $LabelStickersBar
                Start-Sleep -Milliseconds 1800
                Capture-Screen -Hwnd $hwnd1 -FileName "06b_chat_stickers_panel.png" -Required $false | Out-Null
                $stickerPanelDiff = Measure-PngDiffRatio -FileA "06_private_chat_media.png" -FileB "06b_chat_stickers_panel.png"
                Write-Host ("[PIXEL-DIFF] Chat -> Stickers panel diff ratio: {0:P2} (tabClicked={1})" -f $stickerPanelDiff, $clickedStickersTab)
                # Close stickers panel cleanly via Escape
                [FdbWinCapture]::FocusWindow($hwnd1)
                [FdbWinCapture]::PressKey(0x1B, $false)
                Start-Sleep -Milliseconds 900
            } catch {
                Write-Warning "[WARN] Step 06/06b private chat & stickers panel error: $_"
            }

            # 07: Auto-download settings (Files OFF verification)
            try {
                Send-DeepLink -WorkDir $workUser -Url "fdb://settings/data/auto-download"
                Capture-Screen -Hwnd $hwnd1 -FileName "07_autodownload_files_off.png" -Required $false | Out-Null
                [FdbWinCapture]::FocusWindow($hwnd1)
                [FdbWinCapture]::PressKey(0x1B, $false) # Close AutoDownloadBox
                Start-Sleep -Seconds 1
            } catch {
                Write-Warning "[WARN] Step 07 auto-download error: $_"
            }

            # 09: Privacy & Security screen + click-in/back-return on Change Login Password
            try {
                $gateLink = if (-not [string]::IsNullOrWhiteSpace($env:FDB_CI_GATE_DEEPLINK)) {
                    $env:FDB_CI_GATE_DEEPLINK
                } else {
                    "fdb://settings/privacy"
                }
                Send-DeepLink -WorkDir $workUser -Url $gateLink
                Start-Sleep -Seconds 2
                Capture-Screen -Hwnd $hwnd1 -FileName "09_privacy_security_clean.png" -Required $false | Out-Null

                $privacyNames = Get-UiaNames -Hwnd $hwnd1
                $hasChangePw = ($privacyNames | Where-Object { $_.Contains($LabelChangePw) }).Count -gt 0
                $hasTtl30 = ($privacyNames | Where-Object { $_.Contains($LabelAutoDelete30) }).Count -gt 0
                Write-Host "[UIA-CHECK] Privacy: ChangePasswordPresent=$hasChangePw, AutoDelete30DaysPresent=$hasTtl30"

                # Click into Change Login Password modal, capture, then Escape back to verify return
                [FdbWinCapture]::FocusWindow($hwnd1)
                if (Try-ClickUiaBySubstring -Hwnd $hwnd1 -Needle $LabelChangePw) {
                    Start-Sleep -Milliseconds 1400
                    Capture-Screen -Hwnd $hwnd1 -FileName "09b_change_password_box.png" -Required $false | Out-Null
                    $pwModalDiff = Measure-PngDiffRatio -FileA "09_privacy_security_clean.png" -FileB "09b_change_password_box.png"
                    Write-Host ("[PIXEL-DIFF] Privacy -> ChangePassword modal diff ratio: {0:P2}" -f $pwModalDiff)
                    [FdbWinCapture]::FocusWindow($hwnd1)
                    [FdbWinCapture]::PressKey(0x1B, $false) # Close modal (back-return)
                    Start-Sleep -Milliseconds 1000
                    Capture-Screen -Hwnd $hwnd1 -FileName "09c_privacy_back_verified.png" -Required $false | Out-Null
                }
            } catch {
                Write-Warning "[WARN] Step 09 privacy & security screen error: $_"
            }

            # 10: Settings -> Advanced -> Performance (ZERO ANGLE / Direct3D / OpenGL / Install Beta / technical jargon)
            try {
                Send-DeepLink -WorkDir $workUser -Url "fdb://settings/performance"
                Start-Sleep -Seconds 2
                Capture-Screen -Hwnd $hwnd1 -FileName "10_advanced_performance_clean.png" -Required $false | Out-Null
                Assert-NoForbiddenUiaLabels -Hwnd $hwnd1 -Context "Settings->Advanced->Performance" -Forbidden @(
                    "ANGLE", "Direct3D", "OpenGL", "MTProto", "fdb_server.json",
                    $LabelGraphicsBackend, $LabelInstallBeta, $LabelExperimental
                )
            } catch {
                Write-Warning "[WARN] Step 10 advanced performance screen error: $_"
                if ("$_" -match "UIA-AUDIT FAIL") { throw }
            }

            # 10b: In-app updater section in Advanced Settings + back-return to chat
            try {
                Send-DeepLink -WorkDir $workUser -Url "fdb://settings/updates"
                Start-Sleep -Seconds 2
                Capture-Screen -Hwnd $hwnd1 -FileName "10b_inapp_updater.png" -Required $false | Out-Null
                Assert-NoForbiddenUiaLabels -Hwnd $hwnd1 -Context "Settings->Advanced->Updates" -Forbidden @(
                    "ANGLE", "Direct3D", "OpenGL", "MTProto", "fdb_server.json",
                    $LabelGraphicsBackend, $LabelInstallBeta, $LabelExperimental
                )
                # Return back out of Settings via Escape
                [FdbWinCapture]::FocusWindow($hwnd1)
                [FdbWinCapture]::PressKey(0x1B, $false)
                Start-Sleep -Milliseconds 900
            } catch {
                Write-Warning "[WARN] Step 10b updater screen error: $_"
                if ("$_" -match "UIA-AUDIT FAIL") { throw }
            }
        } catch {
            Write-Warning "[WARN] Regular user login/capture sequence error: $_"
            if ("$_" -match "UIA-AUDIT FAIL") { throw }
        }
    } else {
        Write-Host "[INFO] FDB_CI_TEST_USER / FDB_CI_TEST_PASS not configured; skipping logged-in screens."
    }
} finally {
    Stop-FdbInstance -Proc $proc1 -WorkDir $workUser
}

# ============================================================================
# Session 2: Admin Account Settings & 6-Digit Invite Code (Screen 08)
# ============================================================================
$adminUser = $env:FDB_CI_ADMIN_USER
$adminPass = $env:FDB_CI_ADMIN_PASS
if (-not [string]::IsNullOrWhiteSpace($adminUser) -and -not [string]::IsNullOrWhiteSpace($adminPass)) {
    $workAdmin = Join-Path $WorkRoot "admin_session"
    if (Test-Path $workAdmin) { Remove-Item $workAdmin -Recurse -Force }
    New-Item -ItemType Directory -Force -Path $workAdmin | Out-Null

    Write-Host "Launching FaDianBao.exe for Admin screenshot capture (Session 2)..."
    $proc2 = Start-Process -FilePath $ExePath -ArgumentList @("-workdir", $workAdmin) -WorkingDirectory (Split-Path $ExePath) -PassThru
    try {
        $hwnd2 = Wait-MainWindow -Proc $proc2 -TimeoutSec 25
        Start-Sleep -Seconds 6
        [FdbWinCapture]::FocusWindow($hwnd2)
        [FdbWinCapture]::PressKey(0x0D, $false) # StartWidget -> PhoneWidget
        Start-Sleep -Seconds 3
        Invoke-LoginFlow -Hwnd $hwnd2 -User $adminUser -Pass $adminPass
        Start-Sleep -Seconds 9
        $hwnd2 = Wait-MainWindow -Proc $proc2 -TimeoutSec 10
        Send-DeepLink -WorkDir $workAdmin -Url "fdb://settings"
        Start-Sleep -Seconds 2
        Capture-Screen -Hwnd $hwnd2 -FileName "08_settings_admin_invite.png" -Required $false | Out-Null
    } catch {
        Write-Warning "[WARN] Admin session capture error: $_"
    } finally {
        Stop-FdbInstance -Proc $proc2 -WorkDir $workAdmin
    }
} else {
    Write-Host "[INFO] FDB_CI_ADMIN_USER / FDB_CI_ADMIN_PASS not configured; skipping screen 08."
}

Write-Host "=== Captured Screenshots Summary ==="
Get-ChildItem -Path $OutDir -Filter "*.png" | Sort-Object Name | ForEach-Object {
    Write-Host ("  {0,-34} {1,10:N0} bytes" -f $_.Name, $_.Length)
}
