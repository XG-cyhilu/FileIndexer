param(
    [string]$Exe = 'D:\XGstudio\FileIndexer\build\bin\FileIndexer.exe',
    [string]$Out = 'D:\XGstudio\FileIndexer\shots\shot.png',
    [int]$WaitMs = 3000,
    [switch]$Keep,
    [string]$TitleLike = '',
    [string]$Clicks = '',      # 真实鼠标点击 "x,y;x,y"（会移动光标）
    [string]$Tap = '',         # 消息直投点击 "x,y;x,y"（不抢焦点）
    [string]$Keys = '',        # SendKeys
    [string]$Chars = '',       # 逐字 PostMessage WM_CHAR（ASCII）
    [string]$Codes = '',       # 码点 "0x9884,0x7B97"
    [string]$RightClick = '',  # 右键菜单 "x,y"（发 WM_CONTEXTMENU）
    [string]$Tap2 = '',        # 右键之后再点 "x,y"
    [string]$Chars2 = '',      # Tap2 之后逐字 PostMessage WM_CHAR
    [string]$Clicks2 = '',     # 收尾再点 "x,y"（真实鼠标）
    [string]$Wheel = '',       # 滚轮 "x,y,delta"（屏幕坐标由客户坐标换算，delta 负数向下）
    [int]$WaitAfterMs = 0,     # Clicks2 之后多等一会
    [switch]$Enter,            # Chars2 之后回车
    [switch]$CloseApp          # 截图前正常关窗（触发退出落盘）
)

Add-Type -AssemblyName System.Drawing
Add-Type @"
using System;
using System.Runtime.InteropServices;
using System.Text;
public class XS4 {
  [DllImport("user32.dll")] public static extern bool EnumWindows(E f, IntPtr l);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out R r);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out R r);
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref P p);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int cx, int cy, uint f);
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int c);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern void mouse_event(uint f, int dx, int dy, uint d, IntPtr e);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern int GetWindowTextW(IntPtr h, StringBuilder s, int n);
  public delegate bool E(IntPtr h, IntPtr l);
  public struct R { public int Left, Top, Right, Bottom; }
  public struct P { public int X, Y; }
  public static IntPtr Main(uint pid, string titleLike) {
    IntPtr found = IntPtr.Zero;
    EnumWindows(delegate(IntPtr h, IntPtr l) {
      uint p; GetWindowThreadProcessId(h, out p);
      if (p == pid && IsWindowVisible(h)) {
        R r; GetClientRect(h, out r);
        var sb = new StringBuilder(256); GetWindowTextW(h, sb, 256);
        if (r.Right > 100 && (titleLike == "" || sb.ToString().Contains(titleLike))) { found = h; return false; }
      }
      return true;
    }, IntPtr.Zero);
    return found;
  }
}
"@

$dir = Split-Path -Parent $Out
New-Item -ItemType Directory -Force -Path $dir | Out-Null

$p = Start-Process $Exe -PassThru
Start-Sleep -Milliseconds $WaitMs
if ($p.HasExited) { "PROCESS EXITED code=$($p.ExitCode)"; exit 1 }
$h = [XS4]::Main([uint32]$p.Id, $TitleLike)
if ($h -eq [IntPtr]::Zero) {
    "NO WINDOW pid=$($p.Id)"
    if (-not $Keep) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
    exit 2
}
[void][XS4]::ShowWindow($h, 5)
[void][XS4]::SetWindowPos($h, [IntPtr](-1), 0, 0, 0, 0, 0x0043)   # TOPMOST | NOMOVE | NOSIZE | SHOWWINDOW
[void][XS4]::SetForegroundWindow($h)
Start-Sleep -Milliseconds 900
if ([XS4]::GetForegroundWindow() -ne $h) { "WARN not foreground" }

if ($Wheel) {
    foreach ($pair in $Wheel.Split(';')) {
        $xy = $pair.Split(',')
        if ($xy.Count -lt 3) { continue }
        $pt = New-Object XS4+P
        $pt.X = [int]$xy[0]; $pt.Y = [int]$xy[1]
        [void][XS4]::ClientToScreen($h, [ref]$pt)
        [void][XS4]::SetCursorPos($pt.X, $pt.Y)
        Start-Sleep -Milliseconds 120
        $delta = [int]$xy[2]
        $wp = [IntPtr]((($delta -band 0xFFFF) -shl 16) -bor ($pt.X -band 0xFFFF))
        [void][XS4]::PostMessage($h, 0x020A, $wp, [IntPtr](($pt.Y -shl 16) -bor ($pt.X -band 0xFFFF)))
        Start-Sleep -Milliseconds 400
    }
    Start-Sleep -Milliseconds 300
}

if ($Clicks) {
    $r0 = New-Object XS4+R
    [void][XS4]::GetWindowRect($h, [ref]$r0)
    "WND rect=$($r0.Left),$($r0.Top) size=$($r0.Right - $r0.Left)x$($r0.Bottom - $r0.Top)"
    foreach ($pair in $Clicks.Split(';')) {
        $xy = $pair.Split(',')
        if ($xy.Count -lt 2) { continue }
        $pt = New-Object XS4+P
        $pt.X = [int]$xy[0]; $pt.Y = [int]$xy[1]
        [void][XS4]::ClientToScreen($h, [ref]$pt)
        "CLICK client=$($xy[0]),$($xy[1]) screen=$($pt.X),$($pt.Y)"
        [void][XS4]::SetCursorPos($pt.X, $pt.Y)
        Start-Sleep -Milliseconds 150
        [XS4]::mouse_event(0x0002, 0, 0, 0, [IntPtr]::Zero)
        Start-Sleep -Milliseconds 70
        [XS4]::mouse_event(0x0004, 0, 0, 0, [IntPtr]::Zero)
        Start-Sleep -Milliseconds 600
    }
}

if ($Tap) {
    foreach ($pair in $Tap.Split(';')) {
        $xy = $pair.Split(',')
        if ($xy.Count -lt 2) { continue }
        $x = [int]$xy[0]; $y = [int]$xy[1]
        $lp = [IntPtr](($y -shl 16) -bor ($x -band 0xFFFF))
        [void][XS4]::PostMessage($h, 0x0201, [IntPtr]1, $lp)
        Start-Sleep -Milliseconds 90
        [void][XS4]::PostMessage($h, 0x0202, [IntPtr]0, $lp)
        Start-Sleep -Milliseconds 550
    }
}

if ($Codes) {
    foreach ($c in $Codes.Split(',')) {
        $v = [Convert]::ToInt32($c.Trim(), 16)
        [void][XS4]::PostMessage($h, 0x0102, [IntPtr]$v, [IntPtr]1)
        Start-Sleep -Milliseconds 50
    }
    Start-Sleep -Milliseconds 1500
}

if ($Chars) {
    foreach ($ch in $Chars.ToCharArray()) {
        [void][XS4]::PostMessage($h, 0x0102, [IntPtr][int][char]$ch, [IntPtr]1)
        Start-Sleep -Milliseconds 45
    }
    Start-Sleep -Milliseconds 1500
}

if ($RightClick) {
    foreach ($pair in $RightClick.Split(';')) {
        $xy = $pair.Split(',')
        if ($xy.Count -lt 2) { continue }
        $pt = New-Object XS4+P
        $pt.X = [int]$xy[0]; $pt.Y = [int]$xy[1]
        [void][XS4]::ClientToScreen($h, [ref]$pt)
        $lp = [IntPtr](($pt.Y -shl 16) -bor ($pt.X -band 0xFFFF))
        [void][XS4]::PostMessage($h, 0x007B, $h, $lp)
        Start-Sleep -Milliseconds 700
    }
}

if ($Tap2) {
    foreach ($pair in $Tap2.Split(';')) {
        $xy = $pair.Split(',')
        if ($xy.Count -lt 2) { continue }
        $x = [int]$xy[0]; $y = [int]$xy[1]
        $lp = [IntPtr](($y -shl 16) -bor ($x -band 0xFFFF))
        [void][XS4]::PostMessage($h, 0x0201, [IntPtr]1, $lp)
        Start-Sleep -Milliseconds 90
        [void][XS4]::PostMessage($h, 0x0202, [IntPtr]0, $lp)
        Start-Sleep -Milliseconds 550
    }
}

if ($Chars2) {
    foreach ($ch in $Chars2.ToCharArray()) {
        [void][XS4]::PostMessage($h, 0x0102, [IntPtr][int][char]$ch, [IntPtr]1)
        Start-Sleep -Milliseconds 45
    }
    Start-Sleep -Milliseconds 400
}

if ($Enter) {
    [void][XS4]::PostMessage($h, 0x0100, [IntPtr]13, [IntPtr]1)
    Start-Sleep -Milliseconds 80
    [void][XS4]::PostMessage($h, 0x0101, [IntPtr]13, [IntPtr]1)
    Start-Sleep -Milliseconds 900
}

if ($Keys) {
    $ws = New-Object -ComObject WScript.Shell
    $ws.SendKeys($Keys)
    Start-Sleep -Milliseconds 1200
}

if ($Clicks2) {
    foreach ($pair in $Clicks2.Split(';')) {
        $xy = $pair.Split(',')
        if ($xy.Count -lt 2) { continue }
        $pt = New-Object XS4+P
        $pt.X = [int]$xy[0]; $pt.Y = [int]$xy[1]
        [void][XS4]::ClientToScreen($h, [ref]$pt)
        [void][XS4]::SetCursorPos($pt.X, $pt.Y)
        Start-Sleep -Milliseconds 150
        [XS4]::mouse_event(0x0002, 0, 0, 0, [IntPtr]::Zero)
        Start-Sleep -Milliseconds 70
        [XS4]::mouse_event(0x0004, 0, 0, 0, [IntPtr]::Zero)
        Start-Sleep -Milliseconds 600
    }
}
if ($WaitAfterMs -gt 0) { Start-Sleep -Milliseconds $WaitAfterMs }


if ($CloseApp) {
    [void][XS4]::PostMessage($h, 0x0010, [IntPtr]0, [IntPtr]0)   # WM_CLOSE
    Start-Sleep -Milliseconds 1500
    if (-not $p.HasExited) { $p.WaitForExit(3000) | Out-Null }
    "CLOSED exited=$($p.HasExited) code=$($p.ExitCode)"
    exit 0
}

$r = New-Object XS4+R
[void][XS4]::GetWindowRect($h, [ref]$r)
$w = $r.Right - $r.Left; $ht = $r.Bottom - $r.Top
$shot = New-Object System.Drawing.Bitmap($w, $ht, [System.Drawing.Imaging.PixelFormat]::Format24bppRgb)
$g = [System.Drawing.Graphics]::FromImage($shot)
$g.CopyFromScreen($r.Left, $r.Top, 0, 0, (New-Object System.Drawing.Size($w, $ht)))
$shot.Save($Out)
$shot.Dispose()
"OK ${w}x${ht} hwnd=$h -> $Out"
if (-not $Keep) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
