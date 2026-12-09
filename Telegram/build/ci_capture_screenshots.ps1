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
$LabelSignup = New-Object System.String -ArgumentList (,[char[]]@(0x7ACB, 0x5373, 0x6CE8, 0x518C)) # Signup link (register now)
$LabelServer = New-Object System.String -ArgumentList (,[char[]]@(0x79C1, 0x6709, 0x670D, 0x52A1, 0x5668, 0x8BBE, 0x7F6E)) # Private server settings link
$LabelUsername = New-Object System.String -ArgumentList (,[char[]]@(0x8D26, 0x53F7)) # Username field

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
New-Item -ItemType Directory -Force -Path $WorkRoot | Out-Null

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
            if ($name -and $name.Contains($Needle)) {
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
# Session 1: Cold Launch, Login, Register, Server Switch, Regular Test User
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

    # 03: Invite-code registration screen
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
            $cy = $r.Top + 28 + $contentTop + 266 + 42 + 24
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

    # 04: Private Server Switch Dialog via fdb://settings/server (also verifies C-P0-4!)
    try {
        Send-DeepLink -WorkDir $workUser -Url "fdb://settings/server"
        Capture-Screen -Hwnd $hwnd1 -FileName "04_server_switch_dialog.png" -Required $false | Out-Null
        [FdbWinCapture]::FocusWindow($hwnd1)
        [FdbWinCapture]::PressKey(0x1B, $false) # Close modal
        Start-Sleep -Seconds 2
    } catch {
        Write-Warning "[WARN] Step 04 server switch dialog error: $_"
    }

    # Logged-in test user screens (05, 06, 07, 09, 10)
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

            # 06: 1v1 private chat media
            try {
                $peerTarget = if ($testUser -eq "test02") { "test01" } else { "test02" }
                Send-DeepLink -WorkDir $workUser -Url "fdb://resolve?domain=$peerTarget"
                Start-Sleep -Seconds 2
                Capture-Screen -Hwnd $hwnd1 -FileName "06_private_chat_media.png" -Required $false | Out-Null
            } catch {
                Write-Warning "[WARN] Step 06 private chat error: $_"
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

            # 09: Feature gate / Privacy & Security cleanliness view
            try {
                $gateLink = if (-not [string]::IsNullOrWhiteSpace($env:FDB_CI_GATE_DEEPLINK)) {
                    $env:FDB_CI_GATE_DEEPLINK
                } else {
                    "fdb://settings/privacy"
                }
                Send-DeepLink -WorkDir $workUser -Url $gateLink
                Capture-Screen -Hwnd $hwnd1 -FileName "09_feature_gate_blocked.png" -Required $false | Out-Null
            } catch {
                Write-Warning "[WARN] Step 09 feature gate screen error: $_"
            }

            # 10: In-app updater section in Advanced Settings
            try {
                Send-DeepLink -WorkDir $workUser -Url "fdb://settings/updates"
                Capture-Screen -Hwnd $hwnd1 -FileName "10_inapp_updater.png" -Required $false | Out-Null
            } catch {
                Write-Warning "[WARN] Step 10 updater screen error: $_"
            }
        } catch {
            Write-Warning "[WARN] Regular user login/capture sequence error: $_"
        }
    } else {
        Write-Host "[INFO] FDB_CI_TEST_USER / FDB_CI_TEST_PASS not configured; skipping screens 05/06/07/09/10."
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
    Write-Host ("  {0,-32} {1,10:N0} bytes" -f $_.Name, $_.Length)
}
