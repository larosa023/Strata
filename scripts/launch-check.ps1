# Release gate for Strata: runs the freshly built Strata.exe on a real Windows machine (the GitHub
# Windows runner) and checks that it opens its window, draws its interface, keeps running and keeps
# answering, with no error box. Strata runs in portable mode from a throwaway folder, so it starts
# like a first install (the first-run tour shows) and touches nothing else.
#
# It also tries a few keys once the window is up (Esc closes the tour, Ctrl+Shift+P opens the command
# palette, Ctrl+T opens a tab) and checks Strata is still alive after each, then closes Strata normally.
#
# Screenshots are saved in $Out (launch-window.png, launch-palette.png, launch-check.png) together with
# strata.log. Exits non-zero on any failure, which stops the release before anything is published.
param([string]$Exe = 'dist/Strata.exe', [string]$Out = 'launch-check')
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force -Path $Out | Out-Null

Add-Type -AssemblyName System.Drawing, System.Windows.Forms
Add-Type @'
using System; using System.Collections.Generic; using System.Runtime.InteropServices; using System.Text;
public static class Win {
  public delegate bool EnumProc(IntPtr h, IntPtr p);
  [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc f, IntPtr p);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] static extern int GetClassName(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int cmd);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint msg, IntPtr wp, IntPtr lp);
  [DllImport("user32.dll")] public static extern IntPtr SendMessageTimeout(IntPtr h, uint msg, IntPtr wp, IntPtr lp, uint flags, uint ms, out IntPtr res);
  [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  public class W { public IntPtr H; public uint Pid; public string Cls, Title; public int Wd, Ht; }
  public static List<W> Visible(uint want) {
    var list = new List<W>();
    EnumWindows((h, p) => {
      uint pid; GetWindowThreadProcessId(h, out pid);
      if (pid != want || !IsWindowVisible(h)) return true;
      var c = new StringBuilder(256); GetClassName(h, c, 256);
      var t = new StringBuilder(512); GetWindowText(h, t, 512);
      RECT r; GetWindowRect(h, out r);
      list.Add(new W { H = h, Pid = pid, Cls = c.ToString(), Title = t.ToString(), Wd = r.R - r.L, Ht = r.B - r.T });
      return true;
    }, IntPtr.Zero);
    return list;
  }
  // true when the window's thread handles a message within `ms`
  public static bool Answers(IntPtr h, uint ms) { IntPtr r; return SendMessageTimeout(h, 0 /*WM_NULL*/, IntPtr.Zero, IntPtr.Zero, 2 /*SMTO_ABORTIFHUNG*/, ms, out r) != IntPtr.Zero; }
  public static void Keys(params byte[] vks) {
    foreach (var k in vks) keybd_event(k, 0, 0, UIntPtr.Zero);
    for (int i = vks.Length - 1; i >= 0; --i) keybd_event(vks[i], 0, 2 /*KEYUP*/, UIntPtr.Zero);
  }
}
'@

function Shot($name) {
  try {
    $b = [System.Windows.Forms.SystemInformation]::VirtualScreen
    $bmp = New-Object System.Drawing.Bitmap $b.Width, $b.Height
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.CopyFromScreen($b.Left, $b.Top, 0, 0, $bmp.Size)
    $bmp.Save((Join-Path $Out $name), [System.Drawing.Imaging.ImageFormat]::Png)
    $g.Dispose(); $bmp.Dispose()
  } catch { Write-Host "Screenshot failed: $_" }
}
# Saves a picture of just the window and returns how many different colours it shows
function WindowShot($h, $name) {
  $r = New-Object Win+RECT; [void][Win]::GetWindowRect($h, [ref]$r)
  $wb = New-Object System.Drawing.Bitmap ([Math]::Max(1, $r.R - $r.L)), ([Math]::Max(1, $r.B - $r.T))
  $wg = [System.Drawing.Graphics]::FromImage($wb); $wg.CopyFromScreen($r.L, $r.T, 0, 0, $wb.Size); $wg.Dispose()
  $wb.Save((Join-Path $Out $name), [System.Drawing.Imaging.ImageFormat]::Png)
  $colors = New-Object 'System.Collections.Generic.HashSet[int]'
  for ($x = 0; $x -lt $wb.Width; $x += 4) { for ($y = 0; $y -lt $wb.Height; $y += 4) { [void]$colors.Add($wb.GetPixel($x, $y).ToArgb()) } }
  $wb.Dispose()
  return $colors.Count
}
function StrataProcs { @(Get-Process -Name Strata -ErrorAction SilentlyContinue) }
function KillStrata { StrataProcs | Stop-Process -Force -ErrorAction SilentlyContinue; Start-Sleep 1 }

$root = Join-Path $env:RUNNER_TEMP 'strata-launch-check'
Remove-Item -Recurse -Force $root -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force -Path $root | Out-Null
KillStrata

$fail = $null
$proc = $null
try {
  if (-not (Test-Path $Exe)) { throw "$Exe was not found" }
  $exePath = Join-Path $root 'Strata.exe'
  Copy-Item $Exe $exePath
  New-Item -ItemType File -Path (Join-Path $root 'portable') | Out-Null   # settings and log go to $root\data

  Write-Host "Starting $exePath (portable, fresh settings)"
  $proc = Start-Process -FilePath $exePath -WorkingDirectory $root -PassThru
  $win = $null; $deadline = (Get-Date).AddSeconds(45)
  while (-not $win -and (Get-Date) -lt $deadline) {
    Start-Sleep -Milliseconds 500
    $proc.Refresh()
    if ($proc.HasExited) { throw ("Strata exited before showing a window (exit code {0})" -f $proc.ExitCode) }
    $ws = [Win]::Visible([uint32]$proc.Id)
    $box = $ws | Where-Object { $_.Cls -eq '#32770' } | Select-Object -First 1
    if ($box) { throw "Strata showed an error box: '$($box.Title)'" }
    $win = $ws | Where-Object { $_.Cls -eq 'StrataMain' -and $_.Wd -ge 400 -and $_.Ht -ge 300 } | Select-Object -First 1
  }
  if (-not $win) { throw 'no Strata window appeared within 45 seconds' }
  Write-Host ("Window up: '{0}' {1}x{2}" -f $win.Title, $win.Wd, $win.Ht)
  [Win]::ShowWindow($win.H, 9) | Out-Null   # SW_RESTORE
  [Win]::SetForegroundWindow($win.H) | Out-Null

  # Let it settle, then check it is alive, answering and showed no error box
  Start-Sleep -Seconds 6
  function Check($when) {
    $proc.Refresh()
    if ($proc.HasExited) { throw ("Strata closed (crashed) {0} (exit code {1})" -f $when, $proc.ExitCode) }
    $ws = [Win]::Visible([uint32]$proc.Id)
    $box = $ws | Where-Object { $_.Cls -eq '#32770' } | Select-Object -First 1
    if ($box) { throw "Strata showed an error box $($when): '$($box.Title)'" }
    if (-not ($ws | Where-Object { $_.Cls -eq 'StrataMain' })) { throw "Strata's window disappeared $when" }
    if (-not [Win]::Answers($win.H, 5000)) { Start-Sleep 5; if (-not [Win]::Answers($win.H, 5000)) { throw "Strata's window stopped responding (hung) $when" } }
  }
  Check 'after starting'

  # A window that is (nearly) one flat colour means Strata's interface never drew
  [Win]::SetForegroundWindow($win.H) | Out-Null; Start-Sleep -Milliseconds 600
  $n = WindowShot $win.H 'launch-window.png'
  Write-Host "Window shows $n different colours."
  if ($n -le 2) { throw "Strata's window is blank (its interface did not draw)" }

  # A few keys: only when Strata really has the keyboard (the runner's desktop may not give it focus)
  if ([Win]::GetForegroundWindow() -eq $win.H) {
    Write-Host 'Trying keys: Esc (close the tour), Ctrl+Shift+P (command palette), Esc, Ctrl+T (new tab)'
    [Win]::Keys(0x1B); Start-Sleep -Milliseconds 800; Check 'after Esc'
    [Win]::Keys(0x11, 0x10, 0x50); Start-Sleep -Milliseconds 900; Check 'after opening the command palette'
    [void](WindowShot $win.H 'launch-palette.png')
    [Win]::Keys(0x1B); Start-Sleep -Milliseconds 500
    [Win]::Keys(0x11, 0x54); Start-Sleep -Milliseconds 1200; Check 'after opening a new tab'
    [void](WindowShot $win.H 'launch-tabs.png')
  } else {
    Write-Host 'Strata did not get the keyboard on this runner, so the key test was skipped.'
  }
  Check 'at the end'
  Write-Host 'Strata is running, drawing and answering.'

  # Close it the normal way and give it time to save and exit
  [Win]::PostMessage($win.H, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null   # WM_CLOSE
  if (-not $proc.WaitForExit(15000)) { Write-Host '::warning::Strata did not exit within 15 seconds of being closed.' }
  else { Write-Host ("Strata closed normally (exit code {0})." -f $proc.ExitCode) }
} catch { $fail = "$_" }

Shot 'launch-check.png'
$log = Join-Path $root 'data\strata.log'
if (Test-Path $log) {
  Copy-Item $log $Out
  Write-Host '--- strata.log (end) ---'; Get-Content $log -Tail 40
  if (-not $fail -and (Select-String -Path $log -Pattern 'CRASH' -Quiet)) { $fail = 'strata.log reports a crash' }
}
KillStrata
if ($fail) { Write-Host "::error::Launch check failed: $fail"; exit 1 }
Write-Host 'Launch check passed.'
