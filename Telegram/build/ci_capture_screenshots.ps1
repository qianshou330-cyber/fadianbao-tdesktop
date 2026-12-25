# FaDianBao Native Windows CI UI Screenshot Capture Script (Round 7 - 50+ Shots across G1-G10 + R7 Welcome Option-A & Consecutive Voice checks)
# Runs on Windows PowerShell 5.1 (.NET Framework 4.8) so System.Drawing,
# System.Windows.Forms, and UIAutomationClient are guaranteed available.
# PURE 7-BIT ASCII: all Chinese UIA labels use Unicode char arrays to avoid codepage issues.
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
    public static extern int GetWindowLong(IntPtr hWnd, int nIndex);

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
    private const uint MOUSEEVENTF_RIGHTDOWN = 0x0008;
    private const uint MOUSEEVENTF_RIGHTUP = 0x0010;
    private const uint MOUSEEVENTF_WHEEL = 0x0800;
    private const int SW_RESTORE = 9;
    private const uint PW_RENDERFULLCONTENT = 0x00000002;
    private const int GWL_EXSTYLE = -20;
    private const int WS_EX_LAYERED = 0x00080000;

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

    public static IntPtr[] FindProcessWindows(int pid) {
        var list = new List<IntPtr>();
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
            if ((r.Right - r.Left) >= 40 && (r.Bottom - r.Top) >= 24) {
                list.Add(hWnd);
            }
            return true;
        }, IntPtr.Zero);
        return list.ToArray();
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

    public static void RightClickScreen(int x, int y) {
        SetCursorPos(x, y);
        Thread.Sleep(60);
        mouse_event(MOUSEEVENTF_RIGHTDOWN, 0, 0, 0, UIntPtr.Zero);
        Thread.Sleep(60);
        mouse_event(MOUSEEVENTF_RIGHTUP, 0, 0, 0, UIntPtr.Zero);
        Thread.Sleep(180);
    }

    public static void MouseWheelAt(int x, int y, int delta) {
        SetCursorPos(x, y);
        Thread.Sleep(40);
        mouse_event(MOUSEEVENTF_WHEEL, 0, 0, unchecked((uint)delta), UIntPtr.Zero);
        Thread.Sleep(160);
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

    private static void StripLayeredPrintWindowBlackMargin(Bitmap pb) {
        int w = pb.Width;
        int h = pb.Height;
        if (w < 4 || h < 4) return;
        int blackCorners = 0;
        int[,] corners = new int[,] { { 0, 0 }, { w - 1, 0 }, { 0, h - 1 }, { w - 1, h - 1 } };
        for (int i = 0; i < 4; i++) {
            Color c = pb.GetPixel(corners[i, 0], corners[i, 1]);
            if (c.R <= 4 && c.G <= 4 && c.B <= 4) {
                blackCorners++;
            }
        }
        if (blackCorners < 2) return;

        var rect = new Rectangle(0, 0, w, h);
        var data = pb.LockBits(rect, ImageLockMode.ReadWrite, PixelFormat.Format32bppArgb);
        try {
            int stride = data.Stride;
            byte[] buf = new byte[stride * h];
            Marshal.Copy(data.Scan0, buf, 0, buf.Length);
            bool[] visited = new bool[w * h];
            var queue = new Queue<int>();

            Action<int, int> trySeed = (sx, sy) => {
                int idx = sy * w + sx;
                if (visited[idx]) return;
                int off = sy * stride + sx * 4;
                if (buf[off] <= 8 && buf[off + 1] <= 8 && buf[off + 2] <= 8) {
                    visited[idx] = true;
                    queue.Enqueue(idx);
                }
            };

            for (int x = 0; x < w; x++) {
                trySeed(x, 0);
                trySeed(x, h - 1);
            }
            for (int y = 0; y < h; y++) {
                trySeed(0, y);
                trySeed(w - 1, y);
            }

            while (queue.Count > 0) {
                int cur = queue.Dequeue();
                int cx = cur % w;
                int cy = cur / w;
                int off = cy * stride + cx * 4;
                buf[off] = 0;
                buf[off + 1] = 0;
                buf[off + 2] = 0;
                buf[off + 3] = 0;

                if (cx > 0) trySeed(cx - 1, cy);
                if (cx + 1 < w) trySeed(cx + 1, cy);
                if (cy > 0) trySeed(cx, cy - 1);
                if (cy + 1 < h) trySeed(cx, cy + 1);
            }
            Marshal.Copy(buf, 0, data.Scan0, buf.Length);
        } finally {
            pb.UnlockBits(data);
        }
    }

    private static void CompositeChildPopups(IntPtr mainHwnd, RECT mainRect, Bitmap targetBmp) {
        uint mainPid;
        GetWindowThreadProcessId(mainHwnd, out mainPid);
        int w = mainRect.Right - mainRect.Left;
        int h = mainRect.Bottom - mainRect.Top;
        var popups = new List<IntPtr>();
        EnumWindows((pw, lp) => {
            if (pw == mainHwnd || !IsWindowVisible(pw)) return true;
            uint p;
            GetWindowThreadProcessId(pw, out p);
            if (p != mainPid) return true;
            RECT pr;
            if (!GetWindowRect(pw, out pr)) return true;
            int pwW = pr.Right - pr.Left;
            int pwH = pr.Bottom - pr.Top;
            if (pwW >= 40 && pwH >= 24 && pwW <= w && pwH <= h) {
                popups.Add(pw);
            }
            return true;
        }, IntPtr.Zero);
        popups.Reverse();
        foreach (IntPtr pw in popups) {
            RECT pr;
            if (!GetWindowRect(pw, out pr)) continue;
            int pwW = pr.Right - pr.Left;
            int pwH = pr.Bottom - pr.Top;
            bool isLayered = (GetWindowLong(pw, GWL_EXSTYLE) & WS_EX_LAYERED) != 0;

            using (Bitmap pb = new Bitmap(pwW, pwH, PixelFormat.Format32bppArgb)) {
                bool ok = false;
                using (Graphics pg = Graphics.FromImage(pb)) {
                    pg.Clear(Color.Transparent);
                    IntPtr hdc = pg.GetHdc();
                    try {
                        ok = PrintWindow(pw, hdc, PW_RENDERFULLCONTENT);
                        if (!ok) ok = PrintWindow(pw, hdc, 0);
                    } finally {
                        pg.ReleaseHdc(hdc);
                    }
                }
                if (ok && CountUniqueNonBlackColors(pb) >= 2) {
                    bool drewFromScreen = false;
                    if (isLayered) {
                        try {
                            using (Bitmap screenPb = new Bitmap(pwW, pwH, PixelFormat.Format32bppArgb)) {
                                using (Graphics sg = Graphics.FromImage(screenPb)) {
                                    sg.CopyFromScreen(pr.Left, pr.Top, 0, 0, new Size(pwW, pwH), CopyPixelOperation.SourceCopy);
                                }
                                if (CountUniqueNonBlackColors(screenPb) >= 2) {
                                    using (Graphics mg = Graphics.FromImage(targetBmp)) {
                                        mg.DrawImage(screenPb, pr.Left - mainRect.Left, pr.Top - mainRect.Top);
                                    }
                                    drewFromScreen = true;
                                }
                            }
                        } catch {
                        }
                    }
                    if (!drewFromScreen) {
                        if (isLayered) {
                            StripLayeredPrintWindowBlackMargin(pb);
                        }
                        using (Graphics mg = Graphics.FromImage(targetBmp)) {
                            mg.DrawImage(pb, pr.Left - mainRect.Left, pr.Top - mainRect.Top);
                        }
                    }
                }
            }
        }
    }

    public static string CaptureWindowToPng(IntPtr hWnd, string outPath, bool includePopups) {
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
            if (includePopups && usedMethod != "CopyFromScreen") {
                CompositeChildPopups(hWnd, r, bestBmp);
            }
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
$LabelUsernameField = New-Object System.String -ArgumentList (,[char[]]@(0x8D26, 0x53F7, 0x0020, 0x002F, 0x0020, 0x7528, 0x6237, 0x540D)) # account / username input
$LabelPasswordExact = New-Object System.String -ArgumentList (,[char[]]@(0x5BC6, 0x7801)) # exact password input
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
$LabelMainMenu = New-Object System.String -ArgumentList (,[char[]]@(0x4E3B, 0x83DC, 0x5355)) # main menu
$LabelChatMenu = New-Object System.String -ArgumentList (,[char[]]@(0x5BF9, 0x8BDD, 0x83DC, 0x5355)) # chat menu
$LabelDisableSharing = New-Object System.String -ArgumentList (,[char[]]@(0x7981, 0x6B62, 0x5206, 0x4EAB)) # disable sharing
$LabelEnableSharing = New-Object System.String -ArgumentList (,[char[]]@(0x5141, 0x8BB8, 0x5206, 0x4EAB)) # enable sharing
$LabelLockedHint = New-Object System.String -ArgumentList (,[char[]]@(0x5DF2, 0x9501, 0x5B9A, 0x4E0D, 0x53EF, 0x4FEE, 0x6539)) # locked cannot edit
$LabelSave = New-Object System.String -ArgumentList (,[char[]]@(0x4FDD, 0x5B58)) # save
$LabelRemark = New-Object System.String -ArgumentList (,[char[]]@(0x6559, 0x4E3B)) # remark keyword 1
$LabelNoteKeyword = New-Object System.String -ArgumentList (,[char[]]@(0x5C0F, 0x732A)) # remark keyword 2
$LabelBrandLogo = New-Object System.String -ArgumentList (,[char[]]@(0x53D1, 0x7535, 0x62A5, 0x54C1, 0x724C, 0x5FBD, 0x6807)) # fadianbao brand logo
$LabelCalls = New-Object System.String -ArgumentList (,[char[]]@(0x901A, 0x8BDD)) # calls
$LabelCallShort = New-Object System.String -ArgumentList (,[char[]]@(0x547C, 0x53EB)) # call short
$LabelVoiceCall = New-Object System.String -ArgumentList (,[char[]]@(0x8BED, 0x97F3, 0x901A, 0x8BDD)) # voice call
$LabelVideoChat = New-Object System.String -ArgumentList (,[char[]]@(0x89C6, 0x9891, 0x804A, 0x5929)) # video chat
$LabelGeChar = [string][char]0x4E2A # ge measure word
$LabelMonthChar = [string][char]0x6708 # month char
$LabelOneMonth = New-Object System.String -ArgumentList (,[char[]]@(0x0031, 0x6708)) # 1 month
$LabelOneGeMonth = New-Object System.String -ArgumentList (,[char[]]@(0x0031, 0x4E2A, 0x6708)) # 1 ge month
$LabelServiceNotif = New-Object System.String -ArgumentList (,[char[]]@(0x901A, 0x77E5)) # notifications
$LabelMiniApp = New-Object System.String -ArgumentList (,[char[]]@(0x5C0F, 0x7A0B, 0x5E8F)) # mini app
$LabelAppCenter = New-Object System.String -ArgumentList (,[char[]]@(0x5E94, 0x7528)) # app
$LabelCheckUpdate = New-Object System.String -ArgumentList (,[char[]]@(0x68C0, 0x67E5, 0x66F4, 0x65B0)) # check for updates
$LabelUpdateFailed = New-Object System.String -ArgumentList (,[char[]]@(0x68C0, 0x67E5, 0x66F4, 0x65B0, 0x5931, 0x8D25)) # update check failed
$LabelLatestInstalled = New-Object System.String -ArgumentList (,[char[]]@(0x5DF2, 0x662F, 0x6700, 0x65B0, 0x7248, 0x672C)) # latest version installed
$LabelMyStory = New-Object System.String -ArgumentList (,[char[]]@(0x6211, 0x7684, 0x52A8, 0x6001)) # my story
$LabelAddStory = New-Object System.String -ArgumentList (,[char[]]@(0x6DFB, 0x52A0, 0x52A8, 0x6001)) # add story
$LabelPostStory = New-Object System.String -ArgumentList (,[char[]]@(0x53D1, 0x5E03, 0x52A8, 0x6001)) # post story
$LabelExportData = New-Object System.String -ArgumentList (,[char[]]@(0x5BFC, 0x51FA, 0x6570, 0x636E)) # export data
$LabelClearPayment = New-Object System.String -ArgumentList (,[char[]]@(0x6E05, 0x9664, 0x4ED8, 0x6B3E)) # clear payment info
$LabelEmojiToggle = New-Object System.String -ArgumentList (,[char[]]@(0x9009, 0x62E9, 0x8868, 0x60C5, 0x7B26, 0x53F7)) # choose emoji/sticker/gif toggle
$LabelMessageInput = New-Object System.String -ArgumentList (,[char[]]@(0x8F93, 0x5165, 0x6D88, 0x606F)) # write a message input
$LabelNightMode = New-Object System.String -ArgumentList (,[char[]]@(0x591C, 0x95F4, 0x6A21, 0x5F0F)) # night mode toggle
$LabelAutoNightKeyword = New-Object System.String -ArgumentList (,[char[]]@(0x81EA, 0x52A8, 0x591C, 0x95F4)) # auto-night warning keyword
$LabelDisableBtn = New-Object System.String -ArgumentList (,[char[]]@(0x5173, 0x95ED)) # disable button
$LabelExportChat = New-Object System.String -ArgumentList (,[char[]]@(0x5BFC, 0x51FA, 0x804A, 0x5929, 0x8BB0, 0x5F55)) # export chat history
$LabelCurrentPwHint = New-Object System.String -ArgumentList (,[char[]]@(0x8BF7, 0x8F93, 0x5165, 0x5F53, 0x524D, 0x5BC6, 0x7801)) # please enter current password
$LabelCheckingUpdate = New-Object System.String -ArgumentList (,[char[]]@(0x6B63, 0x5728, 0x68C0, 0x67E5, 0x66F4, 0x65B0)) # checking for updates
$LabelUpdateReady = New-Object System.String -ArgumentList (,[char[]]@(0x65B0, 0x7248, 0x672C, 0x5DF2, 0x5C31, 0x7EEA)) # new version ready
$LabelDownloading = New-Object System.String -ArgumentList (,[char[]]@(0x6B63, 0x5728, 0x4E0B, 0x8F7D)) # downloading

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
        [bool]$Required = $false,
        [bool]$IncludePopups = $false,
        [bool]$FocusFirst = $true
    )
    $path = Join-Path $OutDir $FileName
    try {
        if ($FocusFirst) {
            [FdbWinCapture]::FocusWindow($Hwnd)
            Start-Sleep -Milliseconds 300
        }
        $info = [FdbWinCapture]::CaptureWindowToPng($Hwnd, $path, $IncludePopups)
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
                throw "[UIA-AUDIT FAIL] Forbidden token detected in ${Context}"
            }
        }
    }
    Write-Host "[UIA-AUDIT PASS] $Context has ZERO forbidden tokens"
}

function Get-VisibleUiaNames {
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
            if ([string]::IsNullOrWhiteSpace($name)) { continue }
            $rect = $el.Current.BoundingRectangle
            if (-not $rect.IsEmpty -and $rect.Width -gt 2 -and $rect.Height -gt 2) {
                $names.Add($name)
            }
        }
    } catch {
        Write-Warning "[UIA] Visible enumerate error: $_"
    }
    return $names.ToArray()
}

function Assert-NoVisibleUiaExact {
    param(
        [IntPtr]$Hwnd,
        [string]$Context,
        [string[]]$ForbiddenExact
    )
    $names = Get-VisibleUiaNames -Hwnd $Hwnd
    Write-Host "[UIA-AUDIT] $Context scanned $($names.Count) visible accessible elements"
    foreach ($n in $names) {
        $trimmed = $n.Trim()
        foreach ($bad in $ForbiddenExact) {
            if ([string]::Equals($trimmed, $bad, [System.StringComparison]::OrdinalIgnoreCase)) {
                throw "[UIA-AUDIT FAIL] Forbidden visible UI element detected in ${Context}"
            }
        }
    }
    Write-Host "[UIA-AUDIT PASS] $Context has ZERO forbidden visible call elements"
}

function Assert-NoZeroMonthTtl {
    param(
        [IntPtr]$Hwnd,
        [string]$Context
    )
    $names = Get-UiaNames -Hwnd $Hwnd
    $pattern = '(?<!\d)0\s*' + $LabelGeChar + '?' + $LabelMonthChar
    foreach ($n in $names) {
        if ([regex]::IsMatch($n, $pattern)) {
            throw "[UIA-AUDIT FAIL] Detected 0-month TTL display bug in ${Context}"
        }
    }
    Write-Host "[UIA-AUDIT PASS] $Context has ZERO 0-month TTL strings"
}

function Get-UiaElementSize {
    param([IntPtr]$Hwnd, [string]$ExactName)
    try {
        $root = [System.Windows.Automation.AutomationElement]::FromHandle($Hwnd)
        if (-not $root) { return @{ Found = $false; Width = 0; Height = 0 } }
        $all = $root.FindAll(
            [System.Windows.Automation.TreeScope]::Descendants,
            [System.Windows.Automation.Condition]::TrueCondition)
        foreach ($el in $all) {
            if ($el.Current.Name -eq $ExactName) {
                $rect = $el.Current.BoundingRectangle
                if (-not $rect.IsEmpty -and $rect.Width -gt 0 -and $rect.Height -gt 0) {
                    return @{ Found = $true; Width = [int]$rect.Width; Height = [int]$rect.Height }
                }
            }
        }
    } catch {
        Write-Warning "[UIA] Element size lookup error: $_"
    }
    return @{ Found = $false; Width = 0; Height = 0 }
}

function Get-UiaElementRect {
    param([IntPtr]$Hwnd, [string[]]$Needles)
    try {
        $root = [System.Windows.Automation.AutomationElement]::FromHandle($Hwnd)
        if (-not $root) { return @{ Found = $false; Left = 0; Top = 0; Right = 0; Bottom = 0; Width = 0; Height = 0 } }
        $all = $root.FindAll(
            [System.Windows.Automation.TreeScope]::Descendants,
            [System.Windows.Automation.Condition]::TrueCondition)
        foreach ($needle in $Needles) {
            if ([string]::IsNullOrWhiteSpace($needle)) { continue }
            foreach ($el in $all) {
                $name = $el.Current.Name
                if ($name -and $name.IndexOf($needle, [System.StringComparison]::OrdinalIgnoreCase) -ge 0) {
                    $rect = $el.Current.BoundingRectangle
                    if (-not $rect.IsEmpty -and $rect.Width -gt 4 -and $rect.Height -gt 4) {
                        return @{
                            Found  = $true
                            Left   = [int]$rect.Left
                            Top    = [int]$rect.Top
                            Right  = [int]($rect.Left + $rect.Width)
                            Bottom = [int]($rect.Top + $rect.Height)
                            Width  = [int]$rect.Width
                            Height = [int]$rect.Height
                        }
                    }
                }
            }
        }
    } catch {
        Write-Warning "[UIA] Element rect lookup error: $_"
    }
    return @{ Found = $false; Left = 0; Top = 0; Right = 0; Bottom = 0; Width = 0; Height = 0 }
}

function Test-VisibleUiaSubstring {
    param([IntPtr]$Hwnd, [string]$Needle)
    $vis = Get-VisibleUiaNames -Hwnd $Hwnd
    foreach ($n in $vis) {
        if ($n.IndexOf($Needle, [System.StringComparison]::OrdinalIgnoreCase) -ge 0) {
            return $true
        }
    }
    return $false
}

function Find-OverlayWindow {
    param([int]$PidVal, [IntPtr]$MainHwnd)
    $best = [IntPtr]::Zero
    $bestArea = [long]0
    $wins = [FdbWinCapture]::FindProcessWindows($PidVal)
    foreach ($w in $wins) {
        if ($w -eq $MainHwnd) { continue }
        $wr = New-Object FdbWinCapture+RECT
        if (-not [FdbWinCapture]::GetWindowRect($w, [ref]$wr)) { continue }
        $ww = $wr.Right - $wr.Left
        $wh = $wr.Bottom - $wr.Top
        if ($ww -ge 300 -and $wh -ge 300) {
            $area = [long]$ww * [long]$wh
            if ($area -gt $bestArea) {
                $bestArea = $area
                $best = $w
            }
        }
    }
    return $best
}

function Try-ClickUiaSegment {
    param([IntPtr]$Hwnd, [string]$Needle, [double]$FractionX = 0.5)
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
                    $cx = [int]($rect.Left + $rect.Width * $FractionX)
                    $cy = [int]($rect.Top + $rect.Height / 2)
                    [FdbWinCapture]::ClickScreen($cx, $cy)
                    Write-Host "[UIA] Clicked segment (fx=$FractionX) at ($cx,$cy)"
                    return $true
                }
            }
        }
    } catch {
        Write-Warning "[UIA] Segment click error: $_"
    }
    return $false
}

function New-TestAnimatedGif {
    param([string]$Path)
    $b64 = "R0lGODlhQABAAIEAABiQ/wAAAAAAAAAAACH/C05FVFNDQVBFMi4wAwEAAAAh+QQAFAAAACwAAAAAQABAAAAIaQABCBxIsKDBgwgTKlzIsKHDhxAjSpxIsaLFixgzatzIsaPHjyBDihxJsqTJkyhTqlzJsqXLlzBjypxJs6bNmzhz6tzJs6fPn0CDCh1KtKjRo0iTKl3KtKnTp1CjSp1KtarVq1izagUQEAAh+QQBFAABACwAAAAAQABAAIEixV4AAAAAAAAAAAAIaQABCBxIsKDBgwgTKlzIsKHDhxAjSpxIsaLFixgzatzIsaPHjyBDihxJsqTJkyhTqlzJsqXLlzBjypxJs6bNmzhz6tzJs6fPn0CDCh1KtKjRo0iTKl3KtKnTp1CjSp1KtarVq1izagUQEAAh+QQBFAABACwAAAAAQABAAIH5cxYAAAAAAAAAAAAIaQABCBxIsKDBgwgTKlzIsKHDhxAjSpxIsaLFixgzatzIsaPHjyBDihxJsqTJkyhTqlzJsqXLlzBjypxJs6bNmzhz6tzJs6fPn0CDCh1KtKjRo0iTKl3KtKnTp1CjSp1KtarVq1izagUQEAAh+QQBFAABACwAAAAAQABAAIGoVfcAAAAAAAAAAAAIaQABCBxIsKDBgwgTKlzIsKHDhxAjSpxIsaLFixgzatzIsaPHjyBDihxJsqTJkyhTqlzJsqXLlzBjypxJs6bNmzhz6tzJs6fPn0CDCh1KtKjRo0iTKl3KtKnTp1CjSp1KtarVq1izagUQEAA7"
    $bytes = [System.Convert]::FromBase64String($b64)
    [System.IO.File]::WriteAllBytes($Path, $bytes)
}

function New-TestVoiceOgg {
    param([string]$Path)
    $b64 = "T2dnUwACAAAAAAAAAAAHQkRGAAAAAOrX+dsBE09wdXNIZWFkAQE4AYC7AAAAAABPZ2dTAAAAAAAAAAAAAAdCREYBAAAAwEm8CgEZT3B1c1RhZ3MJAAAARmFEaWFuQmFvAAAAAE9nZ1MAAACWAAAAAAAAB0JERgIAAADpe+HJKDEwLi4nLCgjKSspJCMhHx4eISIZGzAnKSkoJRscFxYTFhkWGBMWFxlIgAvaVAkck8P7YTVM3Rxx0C4OjyhQsT7fX3MJ6HUkSigLAobAwLe6iUoGJHRyOuxPSJzhvxgwsBptSNt1UfoH/BykvEKAg+1FHmC+i5YDxPF4Tz2VO1tlwZpN48o/u9OASJy8L2K3jXc94UDjmjN5tCCl/dOXnmV5lOR2/ie3wwJPRAnQ/Ba0EnvQYZ2bTkihQidLfom1fzM3rkcoC+KI+DftKICRC8Uc6UwGU9BWK7szAYwLzRy7Kxq/FcBIoop5eFyIMEVEzrgtlbLfPVlybcIir5ahxcxIabdtwLVyZV4ZoHxIooqHS36JQrzcOaDmAYjbYe3Cxw6ny+KQdYRlQ5/tqGDsNjJNpjrIqIdqCkij0tl4XIhXIaG8hP7/hzt0n0vZCqWD9VqfrVBts4zdjf3lSpkWLTFIo9LZeFyMFHmiDD46l6He2urJboWxUzT7LHlaowPpsgaseEij0tl4XIH+Lp/nml3WWTp5+N7yWByfXcH4FknHMzFzC7v8lXFvU26MSKQ5vnOmTgW6NSNPMCArLtwEjGsO5Mt9FcCpYyfv9n7bnmSTmoHwWpgrhkilG0dLfolCvcoH7bSPnhaoqB8DkHHF+fxqgutcjfbwKKF2xSYeveIiSKUbOXhcgjh5LBuOvL7OXjMGnh5MphqLZe/iZGBpa/M/ixHVSKUbOXhcjBR5Zxcierh7uV41YXsXXu2J+or+DxUHKFivwXhIpmOZeFyIVzVbNC0e4rT20jW85FBBAWQStrDl3hw7aqJIpmOZeFyIMESTHHCv3RiVdJa3/+R3zZ+Fs1XDCKecSKZj5Ui6EMSaP020idE32ubuhUkyXsecRlYxHaS2SKmOVgDdjPYJhxszaGh5tZ3rpoJ/bYN88scx02wQSKmOVgDdmgIswDh1Ii9FefVl6JMR3XgH+ZsGgCWQanKASKmOumA9T1Nqbd+ab6vRnqFd6f8EwhJd60Imr8IURJ0grUis89YA3ZTbuf2ITlrkpZNV2y4+yiZaMsBIrPQ6YD3TyknLBUM9/6UGrVyBrnu8H9FYurhIry0tC3nfDz7HnErdFHqU1Pour/SCODVH/Wty9ws/3+RvgbPypiiUalswImo7VERIsPWfNa5BsDM3/AamjN8hzUWtUl0cCcdIEYLktpwJ5w2PX6nf0OBIsYUBgO66agSJdlQyRD2tEmsf48s/FGsrYcz6u+k4iYzz5lgms5alQEiwTwy3vmJY2OxgUv90GjcztYKgZFHwfHNsLtFeQYuaTvfODPwIMD3uSLD1eI/nCrPlKvoZ7yLlapgXODTWJ4Duiej3VS31fwrFlvTJvkEW8EiwTwy3vmJWA2xQTmURSGakCUpeFMP30v4CDkHwQYHAXzlO3EBIsxe8ga/EFO2fNfMVVVz5k6MVybl4YZNK6/hIsqfK12kCjosohnFrbWT1b7itQRayTdNcNoRASLBPDLe+YlkINX3RihvtQEiT4wUBn4BIsNY0IWqMJxukoIWjAlGRvk//raJgSLBPDLe+YlkINXs22y1fOXDwVkiw9XiP5wqz5Sr5xTnRewjfk9saQN1ItLcmtkpJdsgb7FZh4ZAg2FmXCWJrlwmASLS9ntMgqYkikFtYuLKV44I/4FCvKEizOm1liVi1J8G5tjQ+gN+wr3/Xs1RtcEixhQGA7rpp1TApfJfahGZEveBIsxo6MDW3jI2tVEuAu4mTpm9HOFTYSD7ODgNU4kW6Jg4o37Ep9vwBqrJXg0BIPs4OA1Tc1exiQ6Fd2zAI/4+/mfVbPXKAT2dnUwAEACwBAAAAAAAHQkRGAwAAAFV+nPMoGBcYFxscFxcaGBYZFxgWGRYYGBoXGRoWGhkYFRcYGBQXFRYXFRYZEkg+zg4DVOVP27weaD0R/STN94oCezLDTkg+zg4DVOVvoaa3tK2UDFOkiTbBPhhQSD7ODgNU4kbtLaUSkYJk/aHipeGiWCf1SD7ODgNU3Ov6QbkszAw+mh8t0eT3/4BIPs4OA1TlaYAySZda0/BWI/GFSQmHgRoUzUBIPs4OA1TcynfOBrQNiFNTnltmQa/U4X8loq+gSD7ODgNU4nNh8LRxrkUuKfLrxtBGuWBIPs4OA1TiReBwrk0oVXUZ8A4Qe8WVlEg+zg4DVNyqAdBUzYzIFag5c+hDQ1vzck89SD7ODgNU5WmAD5FwnV9hp5+lT6ddjtK5SD7ODgNU3Lxg6X+o2ipnyQIczTPZvkg+zg4DVOJzcPIblKBHdyY8QzN91yRH1qBIPs4OA1TiRdzL7qWuSJmo8g6NJ+xeiEg+zg4DVOUyKOIwa+zFKdL+MUtNuVKhwEg+zg4DVN+ELIl+U44ntl6vaROH+mBIPs4OA1TlZyvlduLUULY6zDEYVndtjFN0SD7ODgNU5XPSXNPyohipRvoFWJv6IEg+zg4DVOViKxbxLOO/76213afW13W28Eg+zg4DVNypUmjs8xeS+mkARdOvb5dneEg+zg4DVN+xXAUmTMG9qhUFg4XudOPQMWLaSD7ODgNU3Ny3Yl48O3OS0K3u43CBN/JIPs4OA1TldI9S+pixBSwAFPC8Cmu6XYlgSD7ODgNU5Wk9MTgTOcyGSHGMgp3lcmBetGZIPs4OA1TlXlymPxTxnktN985IVJAWSD7ODgNU5Wl9TOL5SAS82KIVFurqLmDvpUxIPs4OA1TlU7KXVympGDuitaJV8CvX1VYESD7ODgNU3LlGSWm/vMay76wtwNrH62SASD7ODgNU4kXWgB65Fay/e+hJN8S4SD7ODgNU5THk6K0hJliHgk+ZKw0d0n5IPs4OA1Tc1XMdenTeQjGBpr3IBqSb9mBIPs4OA1Tc3NcYYgq7MT49qXY+lTsQ/+xIPs4OA1Tlb6F5f/QjKsRDjahTk0g+zg4DVOJHHUcskdlJkygjO1LKfxJYSD7ODgNU4lNqX1P0k7cEBrcNcia6SD7ODgNU34PS8+/J3XLIy/G+2OjjLkg+zg4DVNzzeGBOel1BOPKgch9yAuBASD7ODgNU5Uzzjo8mMVwidvrNfepgSD69imeIu7YehkoXFGYqiTLKAlphTEg+AwMeoXXciYzr5w78ZYr05DHGVKgVknBIBh9j8nSP8lQYTljIRk1QS7k="
    $bytes = [System.Convert]::FromBase64String($b64)
    [System.IO.File]::WriteAllBytes($Path, $bytes)
}

function Set-ClipboardFileDrop {
    param([string]$FilePath)
    $action = {
        $files = New-Object System.Collections.Specialized.StringCollection
        [void]$files.Add($FilePath)
        [System.Windows.Forms.Clipboard]::SetFileDropList($files)
    }
    if ([System.Threading.Thread]::CurrentThread.ApartmentState -eq [System.Threading.ApartmentState]::STA) {
        & $action
    } else {
        $err = $null
        $t = New-Object System.Threading.Thread([System.Threading.ThreadStart]{
            try {
                $files = New-Object System.Collections.Specialized.StringCollection
                [void]$files.Add($FilePath)
                [System.Windows.Forms.Clipboard]::SetFileDropList($files)
            } catch {
                $err = $_
            }
        })
        $t.SetApartmentState([System.Threading.ApartmentState]::STA)
        $t.Start()
        $t.Join()
        if ($err) { throw $err }
    }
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

function Measure-PngMeanLuminance {
    param([string]$FileName)
    $path = Join-Path $OutDir $FileName
    if (-not (Test-Path $path)) {
        return -1.0
    }
    $bmp = New-Object System.Drawing.Bitmap($path)
    try {
        $w = $bmp.Width
        $h = $bmp.Height
        $stepX = [Math]::Max(4, [int]($w / 60))
        $stepY = [Math]::Max(4, [int]($h / 60))
        $total = 0
        $sum = 0.0
        for ($y = $stepY; $y -lt ($h - $stepY); $y += $stepY) {
            for ($x = $stepX; $x -lt ($w - $stepX); $x += $stepX) {
                $c = $bmp.GetPixel($x, $y)
                $sum += (0.299 * [double]$c.R + 0.587 * [double]$c.G + 0.114 * [double]$c.B)
                $total++
            }
        }
        if ($total -le 0) { return -1.0 }
        return ($sum / [double]$total)
    } finally {
        $bmp.Dispose()
    }
}

function Try-ClickUiaInBody {
    param([IntPtr]$Hwnd, [string[]]$Needles)
    try {
        $wr = New-Object FdbWinCapture+RECT
        if (-not [FdbWinCapture]::GetWindowRect($Hwnd, [ref]$wr)) { return $false }
        $root = [System.Windows.Automation.AutomationElement]::FromHandle($Hwnd)
        if (-not $root) { return $false }
        $all = $root.FindAll(
            [System.Windows.Automation.TreeScope]::Descendants,
            [System.Windows.Automation.Condition]::TrueCondition)
        foreach ($needle in $Needles) {
            foreach ($el in $all) {
                $name = $el.Current.Name
                if ($name -and $name.IndexOf($needle, [System.StringComparison]::OrdinalIgnoreCase) -ge 0) {
                    $rect = $el.Current.BoundingRectangle
                    if (-not $rect.IsEmpty -and $rect.Width -gt 4 -and $rect.Height -gt 4) {
                        $cx = [int]($rect.Left + $rect.Width / 2)
                        $cy = [int]($rect.Top + $rect.Height / 2)
                        # Strictly exclude top window titlebar buttons (e.g. Close).
                        if ($cy -gt ($wr.Top + 80) -and $cx -lt ($wr.Right - 40)) {
                            [FdbWinCapture]::ClickScreen($cx, $cy)
                            Write-Host "[UIA] Clicked body element '$name' at ($cx,$cy)"
                            return $true
                        }
                    }
                }
            }
        }
    } catch {
        Write-Warning "[UIA] Body click search error: $_"
    }
    return $false
}

function Resolve-LiveStoryDeepLink {
    param([string]$User, [string]$Pass)
    if (-not [string]::IsNullOrWhiteSpace($env:FDB_CI_STORY_DEEPLINK)) {
        return @{ Url = $env:FDB_CI_STORY_DEEPLINK.Trim(); CreatedStoryId = $null; NewlyCreated = $false }
    }
    if ([string]::IsNullOrWhiteSpace($User) -or [string]::IsNullOrWhiteSpace($Pass)) {
        return @{ Url = $null; CreatedStoryId = $null; NewlyCreated = $false }
    }
    $apiBase = if (-not [string]::IsNullOrWhiteSpace($env:FDB_CI_API_BASE)) {
        $env:FDB_CI_API_BASE.TrimEnd('/')
    } else {
        "https://aiwl2027.com"
    }
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    $jwt = $null
    $headers = @{}
    try {
        $loginBody = @{
            login = $User
            password = $Pass
            device_name = "CI-StoryProbe"
            platform = "desktop"
        } | ConvertTo-Json -Compress
        $loginResp = Invoke-RestMethod -Method Post -Uri "$apiBase/api/v1/auth/login" -ContentType "application/json" -Body $loginBody -TimeoutSec 20
        $jwt = $loginResp.token
        if ([string]::IsNullOrWhiteSpace($jwt)) {
            Write-Warning "[R25-STORY] Login succeeded without JWT token"
            return @{ Url = $null; CreatedStoryId = $null; NewlyCreated = $false }
        }
        $headers = @{ Authorization = "Bearer $jwt" }
        $myUsername = if ($loginResp.user -and -not [string]::IsNullOrWhiteSpace($loginResp.user.username)) {
            $loginResp.user.username
        } else {
            $User
        }

        # 1) Prefer an existing active story from the live feed
        try {
            $feedResp = Invoke-RestMethod -Method Get -Uri "$apiBase/api/v1/stories/feed" -Headers $headers -TimeoutSec 20
            if ($feedResp -and $feedResp.stories) {
                foreach ($st in $feedResp.stories) {
                    if ($st.story_int_id -and ([int]$st.story_int_id -gt 0) -and (-not $st.is_expired)) {
                        $owner = if (-not [string]::IsNullOrWhiteSpace($st.username)) { $st.username } else { $myUsername }
                        $url = "https://aiwl2027.com/u/$owner/s/$($st.story_int_id)"
                        Write-Host "[R25-STORY] Found active feed story: $url"
                        return @{ Url = $url; CreatedStoryId = $null; NewlyCreated = $false }
                    }
                }
            }
        } catch {
            Write-Warning "[R25-STORY] Feed query error: $_"
        }

        # 2) Check own stories archive (covers pinned or active stories)
        try {
            $archResp = Invoke-RestMethod -Method Get -Uri "$apiBase/api/v1/stories/archive" -Headers $headers -TimeoutSec 20
            if ($archResp -and $archResp.stories) {
                foreach ($st in $archResp.stories) {
                    if ($st.story_int_id -and ([int]$st.story_int_id -gt 0) -and ((-not $st.is_expired) -or $st.is_pinned)) {
                        $owner = if (-not [string]::IsNullOrWhiteSpace($st.username)) { $st.username } else { $myUsername }
                        $url = "https://aiwl2027.com/u/$owner/s/$($st.story_int_id)"
                        Write-Host "[R25-STORY] Found active/pinned archive story: $url"
                        return @{ Url = $url; CreatedStoryId = $null; NewlyCreated = $false }
                    }
                }
            }
        } catch {
            Write-Warning "[R25-STORY] Archive query error: $_"
        }

        # 3) Publish a fresh ephemeral active story via REST media upload + stories endpoint
        $tmpPng = Join-Path $env:TEMP ("ci_story_" + [Guid]::NewGuid().ToString("N") + ".png")
        try {
            $bmp = New-Object System.Drawing.Bitmap(320, 320)
            $g = [System.Drawing.Graphics]::FromImage($bmp)
            try {
                $g.Clear([System.Drawing.Color]::FromArgb(255, 28, 72, 138))
            } finally {
                $g.Dispose()
            }
            $bmp.Save($tmpPng, [System.Drawing.Imaging.ImageFormat]::Png)
            $bmp.Dispose()

            Add-Type -AssemblyName System.Net.Http
            $client = New-Object System.Net.Http.HttpClient
            $client.Timeout = [TimeSpan]::FromSeconds(30)
            $client.DefaultRequestHeaders.Authorization = New-Object System.Net.Http.Headers.AuthenticationHeaderValue("Bearer", $jwt)
            try {
                $form = New-Object System.Net.Http.MultipartFormDataContent
                $bytes = [System.IO.File]::ReadAllBytes($tmpPng)
                $fileContent = New-Object System.Net.Http.ByteArrayContent -ArgumentList (,$bytes)
                $fileContent.Headers.ContentType = [System.Net.Http.Headers.MediaTypeHeaderValue]::Parse("image/png")
                $form.Add($fileContent, "file", "ci_story.png")
                $kindContent = New-Object System.Net.Http.StringContent("photo")
                $form.Add($kindContent, "kind")
                $upResp = $client.PostAsync("$apiBase/api/v1/media/upload", $form).GetAwaiter().GetResult()
                $upText = $upResp.Content.ReadAsStringAsync().GetAwaiter().GetResult()
                if (-not $upResp.IsSuccessStatusCode) {
                    throw "Media upload failed HTTP $([int]$upResp.StatusCode): $upText"
                }
                $upJson = $upText | ConvertFrom-Json
                $fileId = if ($upJson.file) { $upJson.file.file_id } else { $null }
                if ([string]::IsNullOrWhiteSpace($fileId)) {
                    throw "Media upload response missing file.file_id"
                }
            } finally {
                $client.Dispose()
            }

            $createBody = @{
                media_file_id = $fileId
                media_type = "photo"
                caption = "CI Story Viewer Verification"
                privacy = "everybody"
                ttl_hours = 24
            } | ConvertTo-Json -Compress
            $createResp = Invoke-RestMethod -Method Post -Uri "$apiBase/api/v1/stories" -Headers $headers -ContentType "application/json" -Body $createBody -TimeoutSec 20
            if ($createResp -and $createResp.story -and ([int]$createResp.story.story_int_id -gt 0)) {
                $created = $createResp.story
                $owner = if (-not [string]::IsNullOrWhiteSpace($created.username)) { $created.username } else { $myUsername }
                $url = "https://aiwl2027.com/u/$owner/s/$($created.story_int_id)"
                Write-Host "[R25-STORY] Published fresh active CI story: $url (id=$($created.story_id))"
                return @{ Url = $url; CreatedStoryId = $created.story_id; NewlyCreated = $true }
            }
        } finally {
            if (Test-Path $tmpPng) { Remove-Item $tmpPng -Force -ErrorAction SilentlyContinue }
        }
    } catch {
        Write-Warning "[R25-STORY] Failed to resolve/publish live story: $_"
    } finally {
        if (-not [string]::IsNullOrWhiteSpace($jwt)) {
            try {
                Invoke-RestMethod -Method Post -Uri "$apiBase/api/v1/auth/logout" -Headers $headers -TimeoutSec 10 | Out-Null
            } catch {}
        }
    }
    return @{ Url = $null; CreatedStoryId = $null; NewlyCreated = $false }
}

function Remove-EphemeralStory {
    param([string]$User, [string]$Pass, [string]$StoryId)
    if ([string]::IsNullOrWhiteSpace($StoryId) -or [string]::IsNullOrWhiteSpace($User) -or [string]::IsNullOrWhiteSpace($Pass)) {
        return
    }
    $apiBase = if (-not [string]::IsNullOrWhiteSpace($env:FDB_CI_API_BASE)) {
        $env:FDB_CI_API_BASE.TrimEnd('/')
    } else {
        "https://aiwl2027.com"
    }
    $jwt = $null
    $headers = @{}
    try {
        $loginBody = @{
            username = $User
            password = $Pass
            device_name = "CI-StoryCleanup"
            platform = "desktop"
        } | ConvertTo-Json -Compress
        $loginResp = Invoke-RestMethod -Method Post -Uri "$apiBase/api/v1/auth/login" -ContentType "application/json" -Body $loginBody -TimeoutSec 15
        $jwt = $loginResp.token
        if (-not [string]::IsNullOrWhiteSpace($jwt)) {
            $headers = @{ Authorization = "Bearer $jwt" }
            Invoke-RestMethod -Method Delete -Uri "$apiBase/api/v1/stories/$StoryId" -Headers $headers -TimeoutSec 15 | Out-Null
            Write-Host "[R25-STORY] Cleaned up ephemeral CI story: $StoryId"
        }
    } catch {
        Write-Warning "[R25-STORY] Ephemeral story cleanup warning: $_"
    } finally {
        if (-not [string]::IsNullOrWhiteSpace($jwt)) {
            try {
                Invoke-RestMethod -Method Post -Uri "$apiBase/api/v1/auth/logout" -Headers $headers -TimeoutSec 10 | Out-Null
            } catch {}
        }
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

function Try-ClickUiaInProcess {
    param([int]$PidVal, [string]$Needle)
    $wins = [FdbWinCapture]::FindProcessWindows($PidVal)
    foreach ($w in $wins) {
        if (Try-ClickUiaBySubstring -Hwnd $w -Needle $Needle) {
            return $true
        }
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

function Try-ClickSettingsRow {
    param(
        [IntPtr]$Hwnd,
        [string[]]$Needles,
        [bool]$TryInvokeFallback = $true
    )
    try {
        [FdbWinCapture]::FocusWindow($Hwnd)
        $wr = New-Object FdbWinCapture+RECT
        if (-not [FdbWinCapture]::GetWindowRect($Hwnd, [ref]$wr)) { return $false }
        $midX = [int](($wr.Left + $wr.Right) / 2)
        $midY = [int](($wr.Top + $wr.Bottom) / 2)
        $minY = $wr.Top + 72
        $maxY = $wr.Bottom - 20

        $findMatch = {
            $root = [System.Windows.Automation.AutomationElement]::FromHandle($Hwnd)
            if (-not $root) { return $null }
            $all = $root.FindAll(
                [System.Windows.Automation.TreeScope]::Descendants,
                [System.Windows.Automation.Condition]::TrueCondition)
            $bestVisible = $null
            $bestAny = $null
            foreach ($el in $all) {
                $name = $el.Current.Name
                if ([string]::IsNullOrWhiteSpace($name)) { continue }
                $matched = $false
                foreach ($needle in $Needles) {
                    if ($name.IndexOf($needle, [System.StringComparison]::OrdinalIgnoreCase) -ge 0) {
                        $matched = $true
                        break
                    }
                }
                if (-not $matched) { continue }
                $rect = $el.Current.BoundingRectangle
                if ($rect.IsEmpty -or $rect.Width -le 4 -or $rect.Height -le 4) { continue }
                $bestAny = $el
                $cy = [int]($rect.Top + $rect.Height / 2)
                $cx = [int]($rect.Left + $rect.Width / 2)
                if ((-not $el.Current.IsOffscreen) -and $cy -ge $minY -and $cy -le $maxY -and $cx -ge ($wr.Left + 20) -and $cx -le ($wr.Right - 20)) {
                    $bestVisible = $el
                }
            }
            if ($bestVisible) { return $bestVisible }
            return $bestAny
        }

        $target = & $findMatch
        if (-not $target) { return $false }

        $rect = $target.Current.BoundingRectangle
        $cy = [int]($rect.Top + $rect.Height / 2)
        if ($target.Current.IsOffscreen -or $cy -lt $minY -or $cy -gt $maxY) {
            $scrollPat = $null
            if ($target.TryGetCurrentPattern([System.Windows.Automation.ScrollItemPattern]::Pattern, [ref]$scrollPat)) {
                try {
                    $scrollPat.ScrollIntoView()
                    Start-Sleep -Milliseconds 300
                } catch {}
            }
            $target = & $findMatch
            if ($target) {
                $rect = $target.Current.BoundingRectangle
                $cy = [int]($rect.Top + $rect.Height / 2)
            }
            for ($step = 0; $step -lt 5 -and $target -and ($target.Current.IsOffscreen -or $cy -lt $minY -or $cy -gt $maxY); $step++) {
                $delta = if ($cy -gt $maxY) { -240 } else { 240 }
                [FdbWinCapture]::MouseWheelAt($midX, $midY, $delta)
                Start-Sleep -Milliseconds 200
                $target = & $findMatch
                if ($target) {
                    $rect = $target.Current.BoundingRectangle
                    $cy = [int]($rect.Top + $rect.Height / 2)
                }
            }
        }

        if (-not $target) { return $false }
        $rect = $target.Current.BoundingRectangle
        $cx = [int]($rect.Left + $rect.Width / 2)
        $cy = [int]($rect.Top + $rect.Height / 2)
        if ($cy -ge $minY -and $cy -le $maxY -and $cx -ge ($wr.Left + 20) -and $cx -le ($wr.Right - 20)) {
            [FdbWinCapture]::FocusWindow($Hwnd)
            [FdbWinCapture]::ClickScreen($cx, $cy)
            Write-Host "[UIA] Clicked visible settings row at ($cx,$cy)"
            return $true
        }
        if ($TryInvokeFallback) {
            $invokePat = $null
            if ($target.TryGetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern, [ref]$invokePat)) {
                $invokePat.Invoke()
                Write-Host "[UIA] Invoked settings row via InvokePattern"
                return $true
            }
        }
    } catch {
        Write-Warning "[UIA] Try-ClickSettingsRow error: $_"
    }
    return $false
}

function Send-DeepLink {
    param([string]$WorkDir, [string]$Url, [int]$WaitMs = 2200)
    Write-Host "[IPC] Sending deep link: $Url"
    $p = Start-Process -FilePath $ExePath -ArgumentList @("-workdir", $WorkDir, "--", $Url) -PassThru
    $null = $p.WaitForExit(8000)
    Start-Sleep -Milliseconds $WaitMs
}

function Press-Escape {
    param([IntPtr]$Hwnd, [int]$Times = 1, [int]$DelayMs = 700)
    [FdbWinCapture]::FocusWindow($Hwnd)
    for ($i = 0; $i -lt $Times; $i++) {
        [FdbWinCapture]::PressKey(0x1B, $false) # VK_ESCAPE
        Start-Sleep -Milliseconds $DelayMs
    }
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

function Try-ClickUiaExact {
    param([IntPtr]$Hwnd, [string]$ExactName)
    try {
        $root = [System.Windows.Automation.AutomationElement]::FromHandle($Hwnd)
        if (-not $root) { return $false }
        $all = $root.FindAll(
            [System.Windows.Automation.TreeScope]::Descendants,
            [System.Windows.Automation.Condition]::TrueCondition)
        foreach ($el in $all) {
            if ($el.Current.Name -eq $ExactName) {
                $rect = $el.Current.BoundingRectangle
                if (-not $rect.IsEmpty -and $rect.Width -gt 4 -and $rect.Height -gt 4) {
                    $cx = [int]($rect.Left + $rect.Width / 2)
                    $cy = [int]($rect.Top + $rect.Height / 2)
                    [FdbWinCapture]::ClickScreen($cx, $cy)
                    Write-Host "[UIA] Clicked exact element at ($cx,$cy)"
                    return $true
                }
            }
        }
    } catch {
        Write-Warning "[UIA] Exact search error: $_"
    }
    return $false
}

function Invoke-LoginFlow {
    param([IntPtr]$Hwnd, [string]$User, [string]$Pass)
    [FdbWinCapture]::FocusWindow($Hwnd)
    $clicked = Try-ClickUiaByAnySubstring -Hwnd $Hwnd -Needles @($LabelUsernameField, $LabelUsername)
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
    $clickedPw = Try-ClickUiaExact -Hwnd $Hwnd -ExactName $LabelPasswordExact
    if (-not $clickedPw) {
        [FdbWinCapture]::PressKey(0x09, $false) # VK_TAB -> moves focus to password field without submitting
    }
    Start-Sleep -Milliseconds 400
    [FdbWinCapture]::PressKey(0x41, $true) # Ctrl+A
    [FdbWinCapture]::PressKey(0x08, $false) # Backspace
    [FdbWinCapture]::TypeUnicode($Pass)
    Start-Sleep -Milliseconds 300
    [FdbWinCapture]::PressKey(0x0D, $false) # Enter -> submits login
}

$testUser = $env:FDB_CI_TEST_USER
$testPass = $env:FDB_CI_TEST_PASS
$adminUser = $env:FDB_CI_ADMIN_USER
$adminPass = $env:FDB_CI_ADMIN_PASS

# Ensure Session 1 uses test01 (username_locked=true, phoneNumber=nobody) whenever test01/test02 creds are configured
$primaryUser = if ($testUser -eq "test02") { "test01" } else { $testUser }
$secondaryUser = if ($primaryUser -eq "test01") { "test02" } else { "test01" }

# ============================================================================
# Session 1: G1 Login/Auth + Primary Member (test01) across G2/G3/G4/G5/G7/G9
# ============================================================================
$workUser = Join-Path $WorkRoot "user_session"
if (Test-Path $workUser) { Remove-Item $workUser -Recurse -Force }
New-Item -ItemType Directory -Force -Path $workUser | Out-Null

Write-Host "=== Session 1: Cold Launch, G1 Login Flows & Primary Member Capture ==="
$proc1 = Start-Process -FilePath $ExePath -ArgumentList @("-workdir", $workUser) -WorkingDirectory (Split-Path $ExePath) -PassThru

try {
    $hwnd1 = Wait-MainWindow -Proc $proc1 -TimeoutSec 25
    # Allow first-launch language pack (zh-hans) & intro animations to settle
    Start-Sleep -Seconds 7

    # 00/00b (R7): Capture Welcome StartWidget Option A (glacier-mist curved header + 92x92 60fps animated Lottie logo)
    Capture-Screen -Hwnd $hwnd1 -FileName "00_r7_welcome_glacier_arc_frame1.png" -Required $true | Out-Null
    try {
        $welcomeLogoInfo = Get-UiaElementSize -Hwnd $hwnd1 -ExactName $LabelBrandLogo
        Write-Host ("[R7-CHECK] WelcomeBrandLogo: Found={0}, Size={1}x{2}" -f $welcomeLogoInfo.Found, $welcomeLogoInfo.Width, $welcomeLogoInfo.Height)
        if ($welcomeLogoInfo.Found -and ($welcomeLogoInfo.Width -lt 80 -or $welcomeLogoInfo.Height -lt 80)) {
            throw "[UIA-AUDIT FAIL] WelcomeBrandLogo rendered too small ($($welcomeLogoInfo.Width)x$($welcomeLogoInfo.Height))"
        }
        Start-Sleep -Milliseconds 500
        Capture-Screen -Hwnd $hwnd1 -FileName "00b_r7_welcome_glacier_arc_frame2.png" -Required $false -FocusFirst $false | Out-Null
        $welcomeAnimDiff = Measure-PngDiffRatio -FileA "00_r7_welcome_glacier_arc_frame1.png" -FileB "00b_r7_welcome_glacier_arc_frame2.png"
        Write-Host ("[R7-CHECK] Welcome Option-A animated Lottie logo frame diff ratio: {0:P4}" -f $welcomeAnimDiff)
    } catch {
        Write-Warning "[WARN] Step 00/00b welcome logo check error: $_"
        if ("$_" -match "UIA-AUDIT FAIL") { throw }
    }

    # 01 (G1): Cold launch intro (REQUIRED)
    Capture-Screen -Hwnd $hwnd1 -FileName "01_g1_cold_launch_zh.png" -Required $true -FocusFirst $false | Out-Null

    # 02 (G1): Advance StartWidget -> PhoneWidget via Enter (REQUIRED)
    [FdbWinCapture]::FocusWindow($hwnd1)
    [FdbWinCapture]::PressKey(0x0D, $false) # VK_RETURN
    Start-Sleep -Seconds 3
    Capture-Screen -Hwnd $hwnd1 -FileName "02_g1_login_password_screen.png" -Required $true | Out-Null

    # 02b (R6): Verify animated Lottie brand logo is visible and animates between frames
    try {
        $logoInfo = Get-UiaElementSize -Hwnd $hwnd1 -ExactName $LabelBrandLogo
        Write-Host ("[R6-CHECK] LoginBrandLogo: Found={0}, Size={1}x{2}" -f $logoInfo.Found, $logoInfo.Width, $logoInfo.Height)
        if ($logoInfo.Found -and ($logoInfo.Width -lt 44 -or $logoInfo.Height -lt 44)) {
            throw "[UIA-AUDIT FAIL] LoginBrandLogo rendered too small ($($logoInfo.Width)x$($logoInfo.Height))"
        }
        Start-Sleep -Milliseconds 850
        Capture-Screen -Hwnd $hwnd1 -FileName "02b_r6_login_logo_anim_frame2.png" -Required $false -FocusFirst $false | Out-Null
        $logoAnimDiff = Measure-PngDiffRatio -FileA "02_g1_login_password_screen.png" -FileB "02b_r6_login_logo_anim_frame2.png"
        Write-Host ("[R6-CHECK] Login animated Lottie logo frame diff ratio: {0:P4}" -f $logoAnimDiff)
    } catch {
        Write-Warning "[WARN] Step 02b login logo check error: $_"
        if ("$_" -match "UIA-AUDIT FAIL") { throw }
    }

    # 03 (G1): Minimalist +86 1-step SMS login/auto-register mode, then return back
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
            $cy = $r.Top + 28 + $contentTop + 266 + 44 + 22
            [FdbWinCapture]::ClickScreen($cx, $cy)
        }
        Start-Sleep -Seconds 2
        Capture-Screen -Hwnd $hwnd1 -FileName "03_g1_login_sms_86_mode.png" -Required $false | Out-Null
        $smsDiff = Measure-PngDiffRatio -FileA "02_g1_login_password_screen.png" -FileB "03_g1_login_sms_86_mode.png"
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
            $cy = $r.Top + 28 + $contentTop + 266 + 44 + 22
            [FdbWinCapture]::ClickScreen($cx, $cy)
        }
        Start-Sleep -Seconds 2
    } catch {
        Write-Warning "[WARN] Step 03 +86 SMS mode error: $_"
    }

    # 04 (G1): Invite-code registration screen (click-in + Escape back-return)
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
            $cy = $r.Top + 28 + $contentTop + 266 + 44 + 48
            [FdbWinCapture]::ClickScreen($cx, $cy)
        }
        Start-Sleep -Seconds 2
        Capture-Screen -Hwnd $hwnd1 -FileName "04_g1_register_invite_code.png" -Required $false | Out-Null
        Press-Escape -Hwnd $hwnd1 -Times 1 -DelayMs 1500
    } catch {
        Write-Warning "[WARN] Step 04 register screen error: $_"
    }

    # 05 (G1): Login error state (submitting nonexistent account shows clear Chinese error banner)
    try {
        Invoke-LoginFlow -Hwnd $hwnd1 -User "ci_nonexistent_check" -Pass "InvalidPass000!"
        Start-Sleep -Seconds 3
        Capture-Screen -Hwnd $hwnd1 -FileName "05_g1_login_error_banner.png" -Required $false | Out-Null
    } catch {
        Write-Warning "[WARN] Step 05 login error state failed: $_"
    }

    # 06 (G9): Clean About dialog over Login screen (verifies v4.0.9 + zero server IP + zero jargon)
    try {
        Send-DeepLink -WorkDir $workUser -Url "fdb://settings/about" -WaitMs 2200
        Capture-Screen -Hwnd $hwnd1 -FileName "06_g9_about_v409_clean.png" -Required $false | Out-Null
        Assert-NoForbiddenUiaLabels -Hwnd $hwnd1 -Context "AboutBox" -Forbidden @(
            "MTProto", "fdb_server.json", "ANGLE", "Direct3D", "OpenGL"
        )
        Press-Escape -Hwnd $hwnd1 -Times 1 -DelayMs 1200
    } catch {
        Write-Warning "[WARN] Step 06 about dialog error: $_"
        if ("$_" -match "UIA-AUDIT FAIL") { throw }
    }

    # Logged-in primary test user screens (07..34)
    if (-not [string]::IsNullOrWhiteSpace($primaryUser) -and -not [string]::IsNullOrWhiteSpace($testPass)) {
        try {
            Write-Host "Logging in primary test user via UI..."
            Invoke-LoginFlow -Hwnd $hwnd1 -User $primaryUser -Pass $testPass
            Start-Sleep -Seconds 9

            $hwnd1 = Wait-MainWindow -Proc $proc1 -TimeoutSec 10

            # 07 (G2): Main chat list
            Capture-Screen -Hwnd $hwnd1 -FileName "07_g2_chat_list_main.png" -Required $false | Out-Null

            # 07b (R6): Service Notifications (777000) chat visible & accessible (also verifies story tooltip clamped to dialogs column)
            try {
                Send-DeepLink -WorkDir $workUser -Url "fdb://chats/service-notifications" -WaitMs 2500
                Capture-Screen -Hwnd $hwnd1 -FileName "07b_r6_service_notifications_777000.png" -Required $false | Out-Null
                $svcNames = Get-VisibleUiaNames -Hwnd $hwnd1
                $hasSvc = ($svcNames | Where-Object {
                    $_.Contains($LabelServiceNotif) -or $_.Contains("777000") -or $_.Contains("Telegram")
                }).Count -gt 0
                Write-Host "[R6-CHECK] ServiceNotifications777000: Visible=$hasSvc (scanned $($svcNames.Count) elements)"
            } catch {
                Write-Warning "[WARN] Step 07b service notifications 777000 error: $_"
            }

            # 08 (G2/R6): Left main menu navigation drawer (Calls MUST be hidden; story tooltip MUST auto-hide behind drawer)
            try {
                [FdbWinCapture]::FocusWindow($hwnd1)
                $clickedMenu = Try-ClickUiaBySubstring -Hwnd $hwnd1 -Needle $LabelMainMenu
                if (-not $clickedMenu) {
                    $r = New-Object FdbWinCapture+RECT
                    [FdbWinCapture]::GetWindowRect($hwnd1, [ref]$r) | Out-Null
                    [FdbWinCapture]::ClickScreen($r.Left + 26, $r.Top + 56)
                }
                Start-Sleep -Milliseconds 1400
                Capture-Screen -Hwnd $hwnd1 -FileName "08_g2_main_menu_drawer.png" -Required $false | Out-Null
                Assert-NoVisibleUiaExact -Hwnd $hwnd1 -Context "MainMenuDrawer" -ForbiddenExact @(
                    $LabelCalls, $LabelVoiceCall, "Calls", "Call"
                )
                $menuVis = Get-VisibleUiaNames -Hwnd $hwnd1
                $hasMiniApp = ($menuVis | Where-Object {
                    $_.Contains($LabelMiniApp) -or $_.Contains($LabelAppCenter) -or
                    $_.IndexOf("Mini App", [System.StringComparison]::OrdinalIgnoreCase) -ge 0 -or
                    $_.IndexOf("Bot", [System.StringComparison]::OrdinalIgnoreCase) -ge 0
                }).Count -gt 0
                Write-Host "[R6-CHECK] MainMenuDrawer: CallsHidden=True, MiniAppMenuVisible=$hasMiniApp (visibleItems=$($menuVis.Count))"
                Press-Escape -Hwnd $hwnd1 -Times 1 -DelayMs 800
            } catch {
                Write-Warning "[WARN] Step 08 main menu drawer error: $_"
                if ("$_" -match "UIA-AUDIT FAIL") { throw }
            }

            # 07c/07d (R16/R25): Stories top ribbon & real live StoryViewer overlay capture
            $ephemeralStoryId = $null
            try {
                $storyInfo = Resolve-LiveStoryDeepLink -User $primaryUser -Pass $testPass
                $liveStoryLink = $storyInfo.Url
                $ephemeralStoryId = $storyInfo.CreatedStoryId
                if ($storyInfo.NewlyCreated) {
                    Start-Sleep -Milliseconds 1800
                }

                $mainUiaNames = Get-UiaNames -Hwnd $hwnd1
                $hasStoriesUi = ($mainUiaNames | Where-Object {
                    $_.Contains($LabelMyStory) -or $_.Contains($LabelAddStory) -or $_.Contains($LabelPostStory) -or
                    $_.IndexOf("My Story", [System.StringComparison]::OrdinalIgnoreCase) -ge 0
                }).Count -gt 0
                Write-Host "[R16-CHECK] StoriesTopBar: StoriesUiDetected=$hasStoriesUi (scanned $($mainUiaNames.Count) elements)"
                Capture-Screen -Hwnd $hwnd1 -FileName "07c_r16_stories_top_ribbon.png" -Required $false | Out-Null

                $storyOverlay = [IntPtr]::Zero
                if (-not [string]::IsNullOrWhiteSpace($liveStoryLink)) {
                    Send-DeepLink -WorkDir $workUser -Url $liveStoryLink -WaitMs 3000
                    for ($attempt = 0; $attempt -lt 6 -and $storyOverlay -eq [IntPtr]::Zero; $attempt++) {
                        $storyOverlay = Find-OverlayWindow -PidVal $proc1.Id -MainHwnd $hwnd1
                        if ($storyOverlay -eq [IntPtr]::Zero) {
                            Start-Sleep -Milliseconds 600
                        }
                    }
                }
                if ($storyOverlay -eq [IntPtr]::Zero) {
                    # Fallback: expand collapsed stories circle (just left of Add Story button) and open the first live story
                    [FdbWinCapture]::FocusWindow($hwnd1)
                    $addRect = Get-UiaElementRect -Hwnd $hwnd1 -Needles @($LabelAddStory, $LabelPostStory, "Add Story")
                    $menuRect = Get-UiaElementRect -Hwnd $hwnd1 -Needles @($LabelMainMenu, "Main menu")
                    if ($addRect.Found) {
                        $circleX = $addRect.Left - 20
                        $circleY = [int](($addRect.Top + $addRect.Bottom) / 2)
                        [FdbWinCapture]::ClickScreen($circleX, $circleY)
                        Start-Sleep -Milliseconds 900
                        $firstStoryX = if ($menuRect.Found) { $menuRect.Left + 38 } else { $addRect.Left - 170 }
                        $firstStoryY = $addRect.Bottom + 44
                        [FdbWinCapture]::ClickScreen($firstStoryX, $firstStoryY)
                        Start-Sleep -Milliseconds 2200
                        $storyOverlay = Find-OverlayWindow -PidVal $proc1.Id -MainHwnd $hwnd1
                    }
                }
                if ($storyOverlay -ne [IntPtr]::Zero) {
                    Write-Host "[R25-CHECK] StoriesViewer: Captured real live StoryViewer overlay window (link=$liveStoryLink)"
                    Capture-Screen -Hwnd $storyOverlay -FileName "07d_r16_stories_viewer_deeplink.png" -Required $false -FocusFirst $false | Out-Null
                    [FdbWinCapture]::FocusWindow($storyOverlay)
                    [FdbWinCapture]::PressKey(0x1B, $false) # VK_ESCAPE closes StoryViewer
                    Start-Sleep -Milliseconds 900
                } else {
                    Write-Host "[R25-CHECK] StoriesViewer: No live overlay window detected; capturing main window diagnostic fallback"
                    Capture-Screen -Hwnd $hwnd1 -FileName "07d_r16_stories_viewer_deeplink.png" -Required $false -IncludePopups $true -FocusFirst $false | Out-Null
                    Press-Escape -Hwnd $hwnd1 -Times 1 -DelayMs 800
                    throw "[UIA-AUDIT FAIL] Step 07d StoryViewer overlay window did not open (liveStoryLink=$liveStoryLink)"
                }
            } catch {
                Write-Warning "[WARN] Step 07c/07d stories ribbon & viewer check error: $_"
                Press-Escape -Hwnd $hwnd1 -Times 1 -DelayMs 500
                if ("$_" -match "UIA-AUDIT FAIL") { throw }
            } finally {
                if (-not [string]::IsNullOrWhiteSpace($ephemeralStoryId)) {
                    Remove-EphemeralStory -User $primaryUser -Pass $testPass -StoryId $ephemeralStoryId
                }
            }

            # 09 (G2): Global search
            try {
                Send-DeepLink -WorkDir $workUser -Url "fdb://chats/search" -WaitMs 1200
                [FdbWinCapture]::FocusWindow($hwnd1)
                [FdbWinCapture]::TypeUnicode("test")
                Start-Sleep -Seconds 2
                Capture-Screen -Hwnd $hwnd1 -FileName "09_g2_global_search.png" -Required $false | Out-Null
                Press-Escape -Hwnd $hwnd1 -Times 2 -DelayMs 700
            } catch {
                Write-Warning "[WARN] Step 09 global search error: $_"
            }

            # 10 (G2): Chat folders management
            try {
                Send-DeepLink -WorkDir $workUser -Url "fdb://settings/folders" -WaitMs 2000
                Capture-Screen -Hwnd $hwnd1 -FileName "10_g2_chat_folders.png" -Required $false | Out-Null
                Press-Escape -Hwnd $hwnd1 -Times 2 -DelayMs 600
            } catch {
                Write-Warning "[WARN] Step 10 chat folders error: $_"
            }

            # 11 (G2): Contacts list modal
            try {
                Send-DeepLink -WorkDir $workUser -Url "fdb://contacts" -WaitMs 2000
                Capture-Screen -Hwnd $hwnd1 -FileName "11_g2_contacts_list.png" -Required $false | Out-Null
                Press-Escape -Hwnd $hwnd1 -Times 1 -DelayMs 800
            } catch {
                Write-Warning "[WARN] Step 11 contacts list error: $_"
            }

            # 12 (G3/R6): 1v1 private chat + calls hidden + 1 month TTL (no 0 month) + context/peer menus + emoji/stickers/GIFs
            try {
                Send-DeepLink -WorkDir $workUser -Url "fdb://resolve?domain=$secondaryUser" -WaitMs 2500
                Capture-Screen -Hwnd $hwnd1 -FileName "12_g3_private_chat_1v1.png" -Required $false | Out-Null

                Assert-NoVisibleUiaExact -Hwnd $hwnd1 -Context "PrivateChat1v1TopBar" -ForbiddenExact @(
                    $LabelCalls, $LabelCallShort, $LabelVoiceCall, $LabelVideoChat, "Call", "Calls", "Video Chat"
                )
                Assert-NoZeroMonthTtl -Hwnd $hwnd1 -Context "PrivateChat1v1"
                $chatNames = Get-UiaNames -Hwnd $hwnd1
                $hasOneMonth = ($chatNames | Where-Object {
                    $_.Contains($LabelOneMonth) -or $_.Contains($LabelOneGeMonth) -or
                    $_.IndexOf("1 month", [System.StringComparison]::OrdinalIgnoreCase) -ge 0
                }).Count -gt 0
                Write-Host "[R6-CHECK] PrivateChat1v1: CallButtonHidden=True, ZeroMonthAbsent=True, OneMonthPresent=$hasOneMonth"

                # 13 (G3): Right-click message area to open native context menu
                try {
                    [FdbWinCapture]::FocusWindow($hwnd1)
                    $r = New-Object FdbWinCapture+RECT
                    [FdbWinCapture]::GetWindowRect($hwnd1, [ref]$r) | Out-Null
                    $msgX = $r.Left + [int](($r.Right - $r.Left) * 0.62)
                    $msgY = $r.Bottom - 135
                    [FdbWinCapture]::RightClickScreen($msgX, $msgY)
                    Start-Sleep -Milliseconds 1000
                    Capture-Screen -Hwnd $hwnd1 -FileName "13_g3_chat_context_menu.png" -Required $false -IncludePopups $true -FocusFirst $false | Out-Null
                    Press-Escape -Hwnd $hwnd1 -Times 1 -DelayMs 700
                } catch {
                    Write-Warning "[WARN] Step 13 chat context menu error: $_"
                }

                # 14 (G3/G9): Chat top-right peer menu showing 1v1 Disable Sharing (protect_content) and NO Export Chat
                try {
                    [FdbWinCapture]::FocusWindow($hwnd1)
                    $clickedChatMenu = Try-ClickUiaBySubstring -Hwnd $hwnd1 -Needle $LabelChatMenu
                    if (-not $clickedChatMenu) {
                        $r = New-Object FdbWinCapture+RECT
                        [FdbWinCapture]::GetWindowRect($hwnd1, [ref]$r) | Out-Null
                        [FdbWinCapture]::ClickScreen($r.Right - 24, $r.Top + 56)
                    }
                    Start-Sleep -Milliseconds 1000
                    Capture-Screen -Hwnd $hwnd1 -FileName "14_g3_chat_peer_menu_noforwards.png" -Required $false -IncludePopups $true -FocusFirst $false | Out-Null
                    $peerMenuHasExport = $false
                    foreach ($pw in [FdbWinCapture]::FindProcessWindows($proc1.Id)) {
                        if (Test-VisibleUiaSubstring -Hwnd $pw -Needle $LabelExportChat) {
                            $peerMenuHasExport = $true
                            break
                        }
                    }
                    Write-Host "[R24-CHECK] PeerMenuExportChatHidden=$(-not $peerMenuHasExport)"
                    if ($peerMenuHasExport) {
                        throw "[UIA-AUDIT FAIL] Forbidden Export Chat History item visible in PeerMenu"
                    }

                    # Click Disable Sharing to open 1v1 protect_content info dialog (does not mutate server state when closed via Escape)
                    if (Try-ClickUiaInProcess -PidVal $proc1.Id -Needle $LabelDisableSharing) {
                        Start-Sleep -Milliseconds 1200
                        Capture-Screen -Hwnd $hwnd1 -FileName "14b_g9_noforwards_1v1_dialog.png" -Required $false | Out-Null
                        Press-Escape -Hwnd $hwnd1 -Times 1 -DelayMs 700
                    } else {
                        Press-Escape -Hwnd $hwnd1 -Times 1 -DelayMs 700
                    }
                } catch {
                    Write-Warning "[WARN] Step 14 peer menu / noforwards error: $_"
                    Press-Escape -Hwnd $hwnd1 -Times 1 -DelayMs 500
                    if ("$_" -match "UIA-AUDIT FAIL") { throw }
                }

                # 16 (G4): Emoji / Custom Emoji panel & 17 (G4): Local 282 Stickers + 17b/c/d (R6): GIFs panel & live GIF send/playback
                try {
                    [FdbWinCapture]::FocusWindow($hwnd1)
                    $openedSelector = Try-ClickUiaByAnySubstring -Hwnd $hwnd1 -Needles @($LabelEmojiToggle, $LabelEmoji, "Choose emoji", "emoji")
                    if (-not $openedSelector) {
                        $r = New-Object FdbWinCapture+RECT
                        [FdbWinCapture]::GetWindowRect($hwnd1, [ref]$r) | Out-Null
                        [FdbWinCapture]::ClickScreen($r.Right - 72, $r.Bottom - 26)
                    }
                    Start-Sleep -Milliseconds 1400
                    Capture-Screen -Hwnd $hwnd1 -FileName "16_g4_custom_emoji_panel.png" -Required $false | Out-Null

                    # Switch to Stickers tab (center of [Emoji | Stickers | GIFs] slider bar)
                    $clickedStickersTab = Try-ClickUiaBySubstring -Hwnd $hwnd1 -Needle $LabelStickersBar
                    Start-Sleep -Milliseconds 1800
                    Capture-Screen -Hwnd $hwnd1 -FileName "17_g4_stickers_panel_282.png" -Required $false | Out-Null
                    $stickerPanelDiff = Measure-PngDiffRatio -FileA "12_g3_private_chat_1v1.png" -FileB "17_g4_stickers_panel_282.png"
                    Write-Host ("[PIXEL-DIFF] Chat -> Stickers panel diff ratio: {0:P2} (tabClicked={1})" -f $stickerPanelDiff, $clickedStickersTab)

                    # 17b (R6): Switch to GIFs tab (right third of [Emoji | Stickers | GIFs] slider bar)
                    $clickedGifsTab = Try-ClickUiaSegment -Hwnd $hwnd1 -Needle $LabelStickersBar -FractionX 0.83
                    Start-Sleep -Milliseconds 2600
                    Capture-Screen -Hwnd $hwnd1 -FileName "17b_r6_gifs_panel.png" -Required $false | Out-Null
                    Write-Host "[R6-CHECK] GifsPanelTabClicked=$clickedGifsTab"

                    # R24: Properly close the docked right emoji/sticker/GIF sidebar by toggling _tabbedSelectorToggle
                    # (Escape does NOT close a docked third-section sidebar and previously shifted the compose bar so
                    # clicks landed on the TTL icon instead of the chat input!)
                    [FdbWinCapture]::FocusWindow($hwnd1)
                    $closedSidebar = Try-ClickUiaByAnySubstring -Hwnd $hwnd1 -Needles @($LabelEmojiToggle, "Choose emoji, sticker or gif")
                    Start-Sleep -Milliseconds 900
                    if (Test-VisibleUiaSubstring -Hwnd $hwnd1 -Needle $LabelStickersBar) {
                        Press-Escape -Hwnd $hwnd1 -Times 1 -DelayMs 700
                    }
                    $sidebarStillOpen = Test-VisibleUiaSubstring -Hwnd $hwnd1 -Needle $LabelStickersBar
                    Write-Host "[R24-CHECK] EmojiSidebarClosed: ToggleClicked=$closedSidebar, StillOpen=$sidebarStillOpen"

                    $focusChatInput = {
                        [FdbWinCapture]::FocusWindow($hwnd1)
                        $focusedByUia = Try-ClickUiaByAnySubstring -Hwnd $hwnd1 -Needles @($LabelMessageInput, "Write a message")
                        if (-not $focusedByUia) {
                            $rectNow = New-Object FdbWinCapture+RECT
                            [FdbWinCapture]::GetWindowRect($hwnd1, [ref]$rectNow) | Out-Null
                            $fallbackX = $rectNow.Left + [int](($rectNow.Right - $rectNow.Left) * 0.48)
                            $fallbackY = $rectNow.Bottom - 26
                            [FdbWinCapture]::ClickScreen($fallbackX, $fallbackY)
                        }
                        Start-Sleep -Milliseconds 350
                    }

                    # 17c/17d (R6): Send real animated GIF89a via clipboard paste and verify upload completes (no 828/828 KB stuck) & plays
                    try {
                        $gifPath = Join-Path $WorkRoot "ci_r6_anim.gif"
                        New-TestAnimatedGif -Path $gifPath
                        Set-ClipboardFileDrop -FilePath $gifPath
                        & $focusChatInput
                        [FdbWinCapture]::PressKey(0x56, $true) # Ctrl+V -> SendFilesBox
                        Start-Sleep -Milliseconds 1800
                        [FdbWinCapture]::PressKey(0x0D, $false) # Enter -> Send GIF
                        Start-Sleep -Milliseconds 4500
                        Capture-Screen -Hwnd $hwnd1 -FileName "17c_r6_gif_sent_playback.png" -Required $false | Out-Null
                        Start-Sleep -Milliseconds 900
                        Capture-Screen -Hwnd $hwnd1 -FileName "17d_r6_gif_playback_frame2.png" -Required $false -FocusFirst $false | Out-Null
                        Assert-NoForbiddenUiaLabels -Hwnd $hwnd1 -Context "GifSendPlayback" -Forbidden @(
                            "828 / 828"
                        )
                        $gifPlayDiff = Measure-PngDiffRatio -FileA "17c_r6_gif_sent_playback.png" -FileB "17d_r6_gif_playback_frame2.png"
                        Write-Host ("[R6-CHECK] GIF send/playback frame diff ratio: {0:P4}" -f $gifPlayDiff)
                    } catch {
                        Write-Warning "[WARN] Step 17c/17d GIF send & playback check error: $_"
                        Press-Escape -Hwnd $hwnd1 -Times 1 -DelayMs 500
                        if ("$_" -match "UIA-AUDIT FAIL") { throw }
                    }

                    # 17e/17f/17g/17h (R7): Consecutive voice messages send & play/pause verification (W1/W2/W3)
                    try {
                        $voice1Path = Join-Path $WorkRoot "ci_r7_voice1.ogg"
                        $voice2Path = Join-Path $WorkRoot "ci_r7_voice2.ogg"
                        New-TestVoiceOgg -Path $voice1Path
                        New-TestVoiceOgg -Path $voice2Path

                        $r = New-Object FdbWinCapture+RECT
                        [FdbWinCapture]::GetWindowRect($hwnd1, [ref]$r) | Out-Null

                        # Send Voice #1
                        Set-ClipboardFileDrop -FilePath $voice1Path
                        & $focusChatInput
                        [FdbWinCapture]::PressKey(0x56, $true) # Ctrl+V -> SendFilesBox
                        Start-Sleep -Milliseconds 1500
                        [FdbWinCapture]::PressKey(0x0D, $false) # Enter -> Send Voice #1
                        Start-Sleep -Milliseconds 3500
                        Capture-Screen -Hwnd $hwnd1 -FileName "17e_r7_voice1_sent.png" -Required $false | Out-Null

                        # Immediately send consecutive Voice #2 (identical Ogg/Opus payload stress-tests anti-dedup + W2/W3)
                        Set-ClipboardFileDrop -FilePath $voice2Path
                        & $focusChatInput
                        [FdbWinCapture]::PressKey(0x56, $true) # Ctrl+V -> SendFilesBox
                        Start-Sleep -Milliseconds 1500
                        [FdbWinCapture]::PressKey(0x0D, $false) # Enter -> Send Voice #2
                        Start-Sleep -Milliseconds 3500
                        Capture-Screen -Hwnd $hwnd1 -FileName "17f_r7_voice2_consecutive_sent.png" -Required $false | Out-Null

                        # Click Play then Pause on the latest (2nd) outgoing voice bubble
                        $voiceBubblePlayX = $r.Right - 220
                        $voiceBubblePlayY = $r.Bottom - 96
                        [FdbWinCapture]::ClickScreen($voiceBubblePlayX, $voiceBubblePlayY)
                        Start-Sleep -Milliseconds 500
                        Capture-Screen -Hwnd $hwnd1 -FileName "17g_r7_voice2_playing.png" -Required $false -FocusFirst $false | Out-Null
                        [FdbWinCapture]::ClickScreen($voiceBubblePlayX, $voiceBubblePlayY)
                        Start-Sleep -Milliseconds 450
                        Capture-Screen -Hwnd $hwnd1 -FileName "17h_r7_voice2_paused.png" -Required $false -FocusFirst $false | Out-Null

                        $v1ToV2Diff = Measure-PngDiffRatio -FileA "17e_r7_voice1_sent.png" -FileB "17f_r7_voice2_consecutive_sent.png"
                        $v2PlayDiff = Measure-PngDiffRatio -FileA "17f_r7_voice2_consecutive_sent.png" -FileB "17g_r7_voice2_playing.png"
                        $v2PauseDiff = Measure-PngDiffRatio -FileA "17g_r7_voice2_playing.png" -FileB "17h_r7_voice2_paused.png"
                        Write-Host ("[R7-CHECK] Consecutive voice diff: v1->v2={0:P3}, play={1:P3}, pause={2:P3}" -f $v1ToV2Diff, $v2PlayDiff, $v2PauseDiff)
                        Press-Escape -Hwnd $hwnd1 -Times 1 -DelayMs 500
                    } catch {
                        Write-Warning "[WARN] Step 17e-17h consecutive voice verification error: $_"
                        Press-Escape -Hwnd $hwnd1 -Times 1 -DelayMs 500
                        if ("$_" -match "UIA-AUDIT FAIL") { throw }
                    }
                } catch {
                    Write-Warning "[WARN] Step 16/17 emoji, stickers & GIFs panel error: $_"
                    if ("$_" -match "UIA-AUDIT FAIL") { throw }
                }
            } catch {
                Write-Warning "[WARN] Step 12 private chat sequence error: $_"
                if ("$_" -match "UIA-AUDIT FAIL") { throw }
            }

            # 15 (G3): New group dialog
            try {
                Send-DeepLink -WorkDir $workUser -Url "fdb://new/group" -WaitMs 1800
                Capture-Screen -Hwnd $hwnd1 -FileName "15_g3_new_group_dialog.png" -Required $false | Out-Null
                Press-Escape -Hwnd $hwnd1 -Times 1 -DelayMs 700
            } catch {
                Write-Warning "[WARN] Step 15 new group dialog error: $_"
            }

            # 18 (G4): Stickers & Emoji settings
            try {
                Send-DeepLink -WorkDir $workUser -Url "fdb://settings/appearance/stickers-and-emoji" -WaitMs 2000
                Capture-Screen -Hwnd $hwnd1 -FileName "18_g4_stickers_emoji_settings.png" -Required $false | Out-Null
                Press-Escape -Hwnd $hwnd1 -Times 2 -DelayMs 600
            } catch {
                Write-Warning "[WARN] Step 18 stickers settings error: $_"
            }

            # 19 (G5): Saved Messages
            try {
                Send-DeepLink -WorkDir $workUser -Url "fdb://settings/saved-messages" -WaitMs 2000
                Capture-Screen -Hwnd $hwnd1 -FileName "19_g5_saved_messages.png" -Required $false | Out-Null
            } catch {
                Write-Warning "[WARN] Step 19 saved messages error: $_"
            }

            # 20 (G5): Language & Translate settings
            try {
                Send-DeepLink -WorkDir $workUser -Url "fdb://settings/language" -WaitMs 2000
                Capture-Screen -Hwnd $hwnd1 -FileName "20_g5_language_translate_settings.png" -Required $false | Out-Null
                Press-Escape -Hwnd $hwnd1 -Times 2 -DelayMs 600
            } catch {
                Write-Warning "[WARN] Step 20 language/translate settings error: $_"
            }

            # 21 (G5): Chat appearance settings
            try {
                Send-DeepLink -WorkDir $workUser -Url "fdb://settings/appearance" -WaitMs 2000
                Capture-Screen -Hwnd $hwnd1 -FileName "21_g5_chat_appearance_settings.png" -Required $false | Out-Null
                Press-Escape -Hwnd $hwnd1 -Times 2 -DelayMs 600
            } catch {
                Write-Warning "[WARN] Step 21 chat appearance error: $_"
            }

            # 22 (G7): My Account Information (shows @test01 + username one-time locked divider hint)
            try {
                Send-DeepLink -WorkDir $workUser -Url "fdb://settings/information" -WaitMs 2200
                Capture-Screen -Hwnd $hwnd1 -FileName "22_g7_profile_info_username_locked_hint.png" -Required $false | Out-Null
                $infoNames = Get-UiaNames -Hwnd $hwnd1
                $hasLockedDivider = ($infoNames | Where-Object { $_.Contains($LabelLockedHint) }).Count -gt 0
                Write-Host "[UIA-CHECK] SettingsInfo ($primaryUser): LockedHintPresent=$hasLockedDivider"
            } catch {
                Write-Warning "[WARN] Step 22 settings information error: $_"
            }

            # 22b (R15): My Profile QR Code popup (for zbarimg decode assertion of https://aiwl2027.com/ and zero t.me)
            try {
                Send-DeepLink -WorkDir $workUser -Url "fdb://settings/qr-code" -WaitMs 2800
                Capture-Screen -Hwnd $hwnd1 -FileName "22b_r15_profile_qr_code.png" -Required $false | Out-Null
                Assert-NoForbiddenUiaLabels -Hwnd $hwnd1 -Context "ProfileQrCodeBox" -Forbidden @(
                    "t.me/", "telegram.me/"
                )
                Press-Escape -Hwnd $hwnd1 -Times 1 -DelayMs 900
            } catch {
                Write-Warning "[WARN] Step 22b profile QR code popup error: $_"
                Press-Escape -Hwnd $hwnd1 -Times 1 -DelayMs 500
                if ("$_" -match "UIA-AUDIT FAIL") { throw }
            }

            # 23 (G7): Username edit box in locked read-only state (NO Save button + locked Chinese text)
            try {
                Send-DeepLink -WorkDir $workUser -Url "fdb://settings/edit/username" -WaitMs 2000
                Capture-Screen -Hwnd $hwnd1 -FileName "23_g7_username_box_locked_readonly.png" -Required $false | Out-Null
                $unameNames = Get-UiaNames -Hwnd $hwnd1
                $hasLockedBox = ($unameNames | Where-Object { $_.Contains($LabelLockedHint) }).Count -gt 0
                $hasSaveBtn = ($unameNames | Where-Object { $_ -eq $LabelSave }).Count -gt 0
                Write-Host "[UIA-CHECK] UsernamesBox ($primaryUser): LockedNoticePresent=$hasLockedBox, SaveButtonPresent=$hasSaveBtn"
                Press-Escape -Hwnd $hwnd1 -Times 2 -DelayMs 700
            } catch {
                Write-Warning "[WARN] Step 23 username box locked error: $_"
            }

            # 24 (G9): Privacy & Security + 25 Change Login Password modal + 26 Back-return verified
            try {
                $gateLink = if (-not [string]::IsNullOrWhiteSpace($env:FDB_CI_GATE_DEEPLINK)) {
                    $env:FDB_CI_GATE_DEEPLINK
                } else {
                    "fdb://settings/privacy"
                }
                Send-DeepLink -WorkDir $workUser -Url $gateLink -WaitMs 2200
                Capture-Screen -Hwnd $hwnd1 -FileName "24_g9_privacy_security_clean.png" -Required $false | Out-Null

                $privacyNames = Get-UiaNames -Hwnd $hwnd1
                $hasChangePw = ($privacyNames | Where-Object { $_.Contains($LabelChangePw) }).Count -gt 0
                $hasTtl30 = ($privacyNames | Where-Object { $_.Contains($LabelAutoDelete30) }).Count -gt 0
                Write-Host "[UIA-CHECK] Privacy: ChangePasswordPresent=$hasChangePw, AutoDelete30DaysPresent=$hasTtl30"
                Assert-NoZeroMonthTtl -Hwnd $hwnd1 -Context "Settings->Privacy"
                Assert-NoForbiddenUiaLabels -Hwnd $hwnd1 -Context "Settings->Privacy(WIN-1)" -Forbidden @(
                    $LabelClearPayment, "Clear Payment"
                )

                [FdbWinCapture]::FocusWindow($hwnd1)
                $clickedChangePw = Try-ClickSettingsRow -Hwnd $hwnd1 -Needles @($LabelChangePw)
                if ($clickedChangePw) {
                    Start-Sleep -Milliseconds 1400
                    Capture-Screen -Hwnd $hwnd1 -FileName "25_g9_change_password_modal.png" -Required $true | Out-Null
                    $pwModalDiff = Measure-PngDiffRatio -FileA "24_g9_privacy_security_clean.png" -FileB "25_g9_change_password_modal.png"
                    if ($pwModalDiff -le 0.02) {
                        Write-Host ("[VIS-CI-01] Step 25 initial diff low ({0:P2}); scrolling top and retrying ChangePassword click" -f $pwModalDiff)
                        $wr25 = New-Object FdbWinCapture+RECT
                        if ([FdbWinCapture]::GetWindowRect($hwnd1, [ref]$wr25)) {
                            [FdbWinCapture]::MouseWheelAt([int](($wr25.Left + $wr25.Right) / 2), [int](($wr25.Top + $wr25.Bottom) / 2), 480)
                            Start-Sleep -Milliseconds 350
                        }
                        Try-ClickSettingsRow -Hwnd $hwnd1 -Needles @($LabelChangePw) | Out-Null
                        Start-Sleep -Milliseconds 1500
                        Capture-Screen -Hwnd $hwnd1 -FileName "25_g9_change_password_modal.png" -Required $true | Out-Null
                        $pwModalDiff = Measure-PngDiffRatio -FileA "24_g9_privacy_security_clean.png" -FileB "25_g9_change_password_modal.png"
                    }
                    $pwModalNames = Get-UiaNames -Hwnd $hwnd1
                    $pwModalHintVisible = ($pwModalNames | Where-Object {
                        $_.Contains($LabelCurrentPwHint) -or ($_ -eq $LabelSave)
                    }).Count -gt 0
                    Write-Host ("[PIXEL-DIFF] Privacy -> ChangePassword modal diff ratio: {0:P2}, HintOrSaveVisible={1}" -f $pwModalDiff, $pwModalHintVisible)
                    if ($pwModalDiff -le 0.02 -and -not $pwModalHintVisible) {
                        throw ("[VIS-CI-01 FAIL] Step 25 ChangePassword modal did not open (diff={0:P2})" -f $pwModalDiff)
                    }
                    Press-Escape -Hwnd $hwnd1 -Times 1 -DelayMs 1000
                    Capture-Screen -Hwnd $hwnd1 -FileName "26_g9_privacy_back_verified.png" -Required $false | Out-Null
                } else {
                    throw "[VIS-CI-01 FAIL] Step 25 could not locate or click ChangePassword button"
                }
            } catch {
                Write-Warning "[WARN] Step 24-26 privacy & change password error: $_"
                if ("$_" -match "UIA-AUDIT FAIL|VIS-CI-01 FAIL") { throw }
            }

            # 27 (G9): Phone number privacy screen (test01 = Nobody)
            try {
                Send-DeepLink -WorkDir $workUser -Url "fdb://settings/privacy/phone-number" -WaitMs 2000
                Capture-Screen -Hwnd $hwnd1 -FileName "27_g9_phone_privacy_nobody.png" -Required $false | Out-Null
                Press-Escape -Hwnd $hwnd1 -Times 2 -DelayMs 600
            } catch {
                Write-Warning "[WARN] Step 27 phone privacy error: $_"
            }

            # 28 (G9): Auto-download settings (Files OFF verification)
            try {
                Send-DeepLink -WorkDir $workUser -Url "fdb://settings/data/auto-download" -WaitMs 2000
                Capture-Screen -Hwnd $hwnd1 -FileName "28_g9_autodownload_files_off.png" -Required $false | Out-Null
                Press-Escape -Hwnd $hwnd1 -Times 1 -DelayMs 800
            } catch {
                Write-Warning "[WARN] Step 28 auto-download error: $_"
            }

            # 29 (G9): Data & Storage settings
            try {
                Send-DeepLink -WorkDir $workUser -Url "fdb://settings/data/storage" -WaitMs 2000
                Capture-Screen -Hwnd $hwnd1 -FileName "29_g9_storage_settings.png" -Required $false | Out-Null
                Press-Escape -Hwnd $hwnd1 -Times 2 -DelayMs 600
            } catch {
                Write-Warning "[WARN] Step 29 storage settings error: $_"
            }

            # 30 (G9): Notifications settings
            try {
                Send-DeepLink -WorkDir $workUser -Url "fdb://settings/notifications" -WaitMs 2000
                Capture-Screen -Hwnd $hwnd1 -FileName "30_g9_notifications_settings.png" -Required $false | Out-Null
                Press-Escape -Hwnd $hwnd1 -Times 2 -DelayMs 600
            } catch {
                Write-Warning "[WARN] Step 30 notifications error: $_"
            }

            # 31 (G9): Active Devices / Sessions
            try {
                Send-DeepLink -WorkDir $workUser -Url "fdb://settings/devices" -WaitMs 2000
                Capture-Screen -Hwnd $hwnd1 -FileName "31_g9_devices_sessions.png" -Required $false | Out-Null
                Press-Escape -Hwnd $hwnd1 -Times 2 -DelayMs 600
            } catch {
                Write-Warning "[WARN] Step 31 devices error: $_"
            }

            # 32 (G9): Advanced -> Performance (ZERO technical jargon audit!)
            try {
                Send-DeepLink -WorkDir $workUser -Url "fdb://settings/performance" -WaitMs 2000
                Capture-Screen -Hwnd $hwnd1 -FileName "32_g9_advanced_performance_clean.png" -Required $false | Out-Null
                Assert-NoForbiddenUiaLabels -Hwnd $hwnd1 -Context "Settings->Advanced->Performance" -Forbidden @(
                    "ANGLE", "Direct3D", "OpenGL", "MTProto", "fdb_server.json",
                    $LabelGraphicsBackend, $LabelInstallBeta, $LabelExperimental
                )
            } catch {
                Write-Warning "[WARN] Step 32 advanced performance screen error: $_"
                if ("$_" -match "UIA-AUDIT FAIL") { throw }
            }

            # 33 (G9/R15/WIN-1): In-app updater section (click Check for updates & assert ZERO update-failed / Export Data) + 34 Back nav verified
            try {
                Send-DeepLink -WorkDir $workUser -Url "fdb://settings/updates" -WaitMs 2200
                Capture-Screen -Hwnd $hwnd1 -FileName "33_g9_inapp_updater.png" -Required $false | Out-Null
                [FdbWinCapture]::FocusWindow($hwnd1)
                $clickedCheckUpd = Try-ClickSettingsRow -Hwnd $hwnd1 -Needles @($LabelCheckUpdate, "Check for updates")
                $sawChecking = $false
                $hasLatest = $false
                $hasUpdateReady = $false
                $updNames = @()
                Start-Sleep -Milliseconds 1000
                for ($poll = 0; $poll -lt 18; $poll++) {
                    $updNames = Get-UiaNames -Hwnd $hwnd1
                    if (($updNames | Where-Object {
                        $_.Contains($LabelCheckingUpdate) -or
                        $_.IndexOf("Checking for updates", [System.StringComparison]::OrdinalIgnoreCase) -ge 0
                    }).Count -gt 0) {
                        $sawChecking = $true
                    }
                    $hasLatest = ($updNames | Where-Object {
                        $_.Contains($LabelLatestInstalled) -or
                        $_.IndexOf("Latest version", [System.StringComparison]::OrdinalIgnoreCase) -ge 0
                    }).Count -gt 0
                    $hasUpdateReady = ($updNames | Where-Object {
                        $_.Contains($LabelUpdateReady) -or
                        $_.Contains($LabelDownloading) -or
                        $_.IndexOf("Downloading", [System.StringComparison]::OrdinalIgnoreCase) -ge 0
                    }).Count -gt 0
                    if ($hasLatest -or $hasUpdateReady) {
                        break
                    }
                    Start-Sleep -Milliseconds 500
                }
                Capture-Screen -Hwnd $hwnd1 -FileName "33b_r15_updater_checked.png" -Required $true | Out-Null
                $updCheckDiff = Measure-PngDiffRatio -FileA "33_g9_inapp_updater.png" -FileB "33b_r15_updater_checked.png"
                Write-Host ("[R15-CHECK] Settings->Advanced->Updates: CheckClicked={0}, SawChecking={1}, LatestVisible={2}, ReadyVisible={3}, Diff={4:P2} (scanned {5} elements)" -f $clickedCheckUpd, $sawChecking, $hasLatest, $hasUpdateReady, $updCheckDiff, $updNames.Count)
                Assert-NoForbiddenUiaLabels -Hwnd $hwnd1 -Context "Settings->Advanced->Updates" -Forbidden @(
                    "ANGLE", "Direct3D", "OpenGL", "MTProto", "fdb_server.json",
                    $LabelGraphicsBackend, $LabelInstallBeta, $LabelExperimental,
                    $LabelUpdateFailed, "Update check failed",
                    $LabelExportData, "Export Telegram Data", "Export FaDianBao Data"
                )
                if (-not $clickedCheckUpd -or (-not $hasLatest -and -not $hasUpdateReady -and -not $sawChecking -and $updCheckDiff -le 0.001)) {
                    throw ("[VIS-CI-01 FAIL] Step 33b Check-for-updates produced no observable state transition (clicked={0}, diff={1:P2})" -f $clickedCheckUpd, $updCheckDiff)
                }
                Press-Escape -Hwnd $hwnd1 -Times 3 -DelayMs 700
                Capture-Screen -Hwnd $hwnd1 -FileName "34_g9_back_to_chat_verified.png" -Required $false | Out-Null
            } catch {
                Write-Warning "[WARN] Step 33-34 updater & back nav error: $_"
                if ("$_" -match "UIA-AUDIT FAIL|VIS-CI-01 FAIL") { throw }
            }

            # 34b (R24/R25): Toggle Night Mode (Dark Mode), confirm Auto-Night-Mode disable dialog, and assert dark luminance
            try {
                $lightLuma = Measure-PngMeanLuminance -FileName "34_g9_back_to_chat_verified.png"
                $confirmAutoNightDialog = {
                    Start-Sleep -Milliseconds 900
                    $dlgNames = Get-UiaNames -Hwnd $hwnd1
                    $hasAutoNightPrompt = ($dlgNames | Where-Object {
                        $_.Contains($LabelAutoNightKeyword) -or
                        $_.IndexOf("auto-night", [System.StringComparison]::OrdinalIgnoreCase) -ge 0
                    }).Count -gt 0
                    if ($hasAutoNightPrompt) {
                        Write-Host "[R25-CHECK] DarkMode: Auto-night confirmation box detected; confirming via Enter"
                        [FdbWinCapture]::FocusWindow($hwnd1)
                        [FdbWinCapture]::PressKey(0x0D, $false) # VK_RETURN confirms Ui::ConfirmBox
                        Start-Sleep -Milliseconds 1400
                        $afterNames = Get-UiaNames -Hwnd $hwnd1
                        $stillPrompt = ($afterNames | Where-Object {
                            $_.Contains($LabelAutoNightKeyword) -or
                            $_.IndexOf("auto-night", [System.StringComparison]::OrdinalIgnoreCase) -ge 0
                        }).Count -gt 0
                        if ($stillPrompt) {
                            Write-Host "[R25-CHECK] DarkMode: Prompt still open after Enter; clicking body Disable button"
                            Try-ClickUiaInBody -Hwnd $hwnd1 -Needles @($LabelDisableBtn, "Disable") | Out-Null
                            Start-Sleep -Milliseconds 1400
                        }
                    } else {
                        Start-Sleep -Milliseconds 1000
                    }
                }

                Send-DeepLink -WorkDir $workUser -Url "fdb://resolve?domain=$secondaryUser" -WaitMs 1600
                [FdbWinCapture]::FocusWindow($hwnd1)
                $toggledDark = $false
                $clickedMenuDark = Try-ClickUiaBySubstring -Hwnd $hwnd1 -Needle $LabelMainMenu
                if ($clickedMenuDark) {
                    Start-Sleep -Milliseconds 900
                    $toggledDark = Try-ClickUiaByAnySubstring -Hwnd $hwnd1 -Needles @($LabelNightMode, "Night Mode")
                }
                if ($toggledDark) {
                    & $confirmAutoNightDialog
                }
                # Close the main menu drawer AFTER confirming the auto-night dialog
                Press-Escape -Hwnd $hwnd1 -Times 1 -DelayMs 900
                Capture-Screen -Hwnd $hwnd1 -FileName "34b_r24_dark_mode_main_chat.png" -Required $false | Out-Null
                $darkLuma = Measure-PngMeanLuminance -FileName "34b_r24_dark_mode_main_chat.png"

                if ($darkLuma -lt 0 -or $darkLuma -ge 110.0) {
                    Write-Host ("[R25-CHECK] DarkMode: First pass luma={0:N1}; retrying via settings/appearance/night-mode" -f $darkLuma)
                    Send-DeepLink -WorkDir $workUser -Url "fdb://settings/appearance/night-mode" -WaitMs 1400
                    [FdbWinCapture]::FocusWindow($hwnd1)
                    $toggledDark = Try-ClickUiaByAnySubstring -Hwnd $hwnd1 -Needles @($LabelNightMode, "Night Mode")
                    & $confirmAutoNightDialog
                    Press-Escape -Hwnd $hwnd1 -Times 2 -DelayMs 700
                    Send-DeepLink -WorkDir $workUser -Url "fdb://resolve?domain=$secondaryUser" -WaitMs 1600
                    Capture-Screen -Hwnd $hwnd1 -FileName "34b_r24_dark_mode_main_chat.png" -Required $false | Out-Null
                    $darkLuma = Measure-PngMeanLuminance -FileName "34b_r24_dark_mode_main_chat.png"
                }

                $darkDiff = Measure-PngDiffRatio -FileA "34_g9_back_to_chat_verified.png" -FileB "34b_r24_dark_mode_main_chat.png"
                Write-Host ("[R25-CHECK] DarkMode: ToggleClicked={0}, LightLuma={1:N1}, DarkLuma={2:N1}, DiffVsLight={3:P2}" -f $toggledDark, $lightLuma, $darkLuma, $darkDiff)
                if ($darkLuma -lt 0 -or $darkLuma -ge 110.0) {
                    throw ("[UIA-AUDIT FAIL] Step 34b Dark Mode luminance too bright (DarkLuma={0:N1}, LightLuma={1:N1}, Diff={2:P2})" -f $darkLuma, $lightLuma, $darkDiff)
                }
            } catch {
                Write-Warning "[WARN] Step 34b dark mode capture error: $_"
                Press-Escape -Hwnd $hwnd1 -Times 1 -DelayMs 500
                if ("$_" -match "UIA-AUDIT FAIL") { throw }
            }
        } catch {
            Write-Warning "[WARN] Session 1 primary member sequence error: $_"
            if ("$_" -match "UIA-AUDIT FAIL") { throw }
        }
    } else {
        Write-Host "[INFO] FDB_CI_TEST_USER / FDB_CI_TEST_PASS not configured; skipping logged-in member screens."
    }
} finally {
    Stop-FdbInstance -Proc $proc1 -WorkDir $workUser
}

# ============================================================================
# Session 2: G6 Privacy Baseline - Regular Member (test02) viewing test01 (phone HIDDEN)
# ============================================================================
if (-not [string]::IsNullOrWhiteSpace($secondaryUser) -and -not [string]::IsNullOrWhiteSpace($testPass)) {
    $workMember2 = Join-Path $WorkRoot "member2_session"
    if (Test-Path $workMember2) { Remove-Item $workMember2 -Recurse -Force }
    New-Item -ItemType Directory -Force -Path $workMember2 | Out-Null

    Write-Host "=== Session 2: Regular Member ($secondaryUser) Viewing test01 Profile (Phone Hidden Check) ==="
    $proc2 = Start-Process -FilePath $ExePath -ArgumentList @("-workdir", $workMember2) -WorkingDirectory (Split-Path $ExePath) -PassThru
    try {
        $hwnd2 = Wait-MainWindow -Proc $proc2 -TimeoutSec 25
        Start-Sleep -Seconds 6
        [FdbWinCapture]::FocusWindow($hwnd2)
        [FdbWinCapture]::PressKey(0x0D, $false) # StartWidget -> PhoneWidget
        Start-Sleep -Seconds 3
        Invoke-LoginFlow -Hwnd $hwnd2 -User $secondaryUser -Pass $testPass
        Start-Sleep -Seconds 9
        $hwnd2 = Wait-MainWindow -Proc $proc2 -TimeoutSec 10

        # 35 (G6/R6): Member viewing test01 profile -> phone MUST be hidden AND Call button hidden by default
        Send-DeepLink -WorkDir $workMember2 -Url "fdb://resolve?domain=test01&profile" -WaitMs 3000
        Capture-Screen -Hwnd $hwnd2 -FileName "35_g6_member_view_test01_phone_hidden.png" -Required $false | Out-Null
        Assert-NoForbiddenUiaLabels -Hwnd $hwnd2 -Context "MemberView(test01)" -Forbidden @(
            "13800000001", "138 0000 0001"
        )
        Assert-NoVisibleUiaExact -Hwnd $hwnd2 -Context "MemberViewProfile(test01)" -ForbiddenExact @(
            $LabelCalls, $LabelCallShort, $LabelVoiceCall, "Call", "Calls"
        )
    } catch {
        Write-Warning "[WARN] Session 2 member privacy capture error: $_"
        if ("$_" -match "UIA-AUDIT FAIL") { throw }
    } finally {
        Stop-FdbInstance -Proc $proc2 -WorkDir $workMember2
    }
}

# ============================================================================
# Session 3: Admin Account - G6 Privacy Bypass + G8 CRM Remark/Note + G7 Admin Unlocked + G10 Invite
# ============================================================================
if (-not [string]::IsNullOrWhiteSpace($adminUser) -and -not [string]::IsNullOrWhiteSpace($adminPass)) {
    $workAdmin = Join-Path $WorkRoot "admin_session"
    if (Test-Path $workAdmin) { Remove-Item $workAdmin -Recurse -Force }
    New-Item -ItemType Directory -Force -Path $workAdmin | Out-Null

    Write-Host "=== Session 3: Admin Capture (G6 Phone Visible, G8 Remark/Note, G7 Unlocked, G10 Invite) ==="
    $proc3 = Start-Process -FilePath $ExePath -ArgumentList @("-workdir", $workAdmin) -WorkingDirectory (Split-Path $ExePath) -PassThru
    try {
        $hwnd3 = Wait-MainWindow -Proc $proc3 -TimeoutSec 25
        Start-Sleep -Seconds 6
        [FdbWinCapture]::FocusWindow($hwnd3)
        [FdbWinCapture]::PressKey(0x0D, $false) # StartWidget -> PhoneWidget
        Start-Sleep -Seconds 3
        Invoke-LoginFlow -Hwnd $hwnd3 -User $adminUser -Pass $adminPass
        Start-Sleep -Seconds 9
        $hwnd3 = Wait-MainWindow -Proc $proc3 -TimeoutSec 10

        # 36 (G10): Admin settings showing 6-digit invite code
        Send-DeepLink -WorkDir $workAdmin -Url "fdb://settings" -WaitMs 2200
        Capture-Screen -Hwnd $hwnd3 -FileName "36_g10_admin_settings_invite_code.png" -Required $false | Out-Null
        Press-Escape -Hwnd $hwnd3 -Times 1 -DelayMs 800

        # 37 (G6/G8): Admin viewing test01 1v1 chat -> header shows remark/nickname, NOT raw phone
        Send-DeepLink -WorkDir $workAdmin -Url "fdb://resolve?domain=test01" -WaitMs 2800
        Capture-Screen -Hwnd $hwnd3 -FileName "37_g6_admin_view_test01_chat_header.png" -Required $false | Out-Null

        # 38 (G6/G8): Admin viewing test01 profile -> phone (+86 138 0000 0001) + @test01 + CRM note VISIBLE!
        Send-DeepLink -WorkDir $workAdmin -Url "fdb://resolve?domain=test01&profile" -WaitMs 3000
        Capture-Screen -Hwnd $hwnd3 -FileName "38_g6_admin_view_test01_phone_visible.png" -Required $false | Out-Null
        $adminProfNames = Get-UiaNames -Hwnd $hwnd3
        $hasPhone = ($adminProfNames | Where-Object { $_.Contains("138") }).Count -gt 0
        $hasRemark = ($adminProfNames | Where-Object { $_.Contains($LabelRemark) -or $_.Contains($LabelNoteKeyword) }).Count -gt 0
        Write-Host "[UIA-CHECK] AdminView(test01): PhoneVisible=$hasPhone, RemarkOrNoteVisible=$hasRemark"

        # 39 (G8): Admin Edit Contact modal for test01 -> remark + full 38-char Chinese note
        Send-DeepLink -WorkDir $workAdmin -Url "fdb://contacts/edit?domain=test01" -WaitMs 2200
        Capture-Screen -Hwnd $hwnd3 -FileName "39_g8_admin_edit_contact_remark_note.png" -Required $false | Out-Null
        Press-Escape -Hwnd $hwnd3 -Times 1 -DelayMs 800

        # 40 (G7): Admin username edit dialog -> unlocked & Save button present
        Send-DeepLink -WorkDir $workAdmin -Url "fdb://settings/edit/username" -WaitMs 2000
        Capture-Screen -Hwnd $hwnd3 -FileName "40_g7_admin_username_unlocked.png" -Required $false | Out-Null
        $adminUnameNames = Get-UiaNames -Hwnd $hwnd3
        $adminHasSave = ($adminUnameNames | Where-Object { $_ -eq $LabelSave }).Count -gt 0
        Write-Host "[UIA-CHECK] AdminUsernamesBox: SaveButtonPresent=$adminHasSave"
        Press-Escape -Hwnd $hwnd3 -Times 1 -DelayMs 700
    } catch {
        Write-Warning "[WARN] Session 3 admin capture error: $_"
    } finally {
        Stop-FdbInstance -Proc $proc3 -WorkDir $workAdmin
    }
} else {
    Write-Host "[INFO] FDB_CI_ADMIN_USER / FDB_CI_ADMIN_PASS not configured; skipping admin screens."
}

Write-Host "=== Captured Screenshots Summary ==="
$shots = @(Get-ChildItem -Path $OutDir -Filter "*.png" | Sort-Object Name)
foreach ($s in $shots) {
    Write-Host ("  {0} ({1} bytes)" -f $s.Name, $s.Length)
}
Write-Host ("Total captured screenshots: {0}" -f $shots.Count)
if (-not [string]::IsNullOrWhiteSpace($testUser) -and -not [string]::IsNullOrWhiteSpace($adminUser) -and $shots.Count -lt 30) {
    throw "Expected at least 30 Windows CI screenshots, but only captured $($shots.Count)"
}
