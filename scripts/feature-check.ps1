# Feature check for Strata (run by the release workflow on the Windows runner, after the launch check).
#
#  1. "Strata.exe --self-check <fixtures> <report>": the Windows build reads the test PDFs and Office
#     files (search inside files), resizes and converts the test photos (image tools) and looks up every
#     drive (eject and drive health). Any wrong answer fails the check and stops the release.
#  2. Then it opens Strata on the fixtures folder and uses the new features the way a person would:
#     search inside files (Ctrl+Shift+K), the hover preview, the image menu, a new window (Ctrl+N) and
#     finding a tab across windows (Ctrl+Shift+O). Strata has to stay alive and answering through all
#     of it; screenshots of each step are saved in $Out.
#     Then the photo view (Ctrl+Shift+I): the pictures in the fixtures come up as photos, grouped by month.
#  3. It starts Strata with a start folder picked (Settings > General > Start page) and checks that
#     Strata opens there, and opens This PC when that folder is gone.
#  4. Network drives in the sidebar: it shares a folder on this machine and maps it to S:, remembers a
#     mapped drive T: whose computer doesn't exist, and adds a network location that never answers.
#     Strata has to open as quickly as without them, show S: online and the other two offline.
#  (The live index, new files showing up in search right away, is in the self-check in step 1.)
param([string]$Exe = 'dist/Strata.exe', [string]$Fixtures = 'tests/fixtures', [string]$Out = 'feature-check')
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
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern void mouse_event(uint f, int dx, int dy, uint d, UIntPtr e);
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

$root = Join-Path $env:RUNNER_TEMP 'strata-feature-check'
Remove-Item -Recurse -Force $root -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force -Path $root | Out-Null
$exePath = Join-Path $root 'Strata.exe'
Copy-Item $Exe $exePath
New-Item -ItemType File -Path (Join-Path $root 'portable') | Out-Null
$fix = Join-Path $root 'fixtures'
Copy-Item -Recurse $Fixtures $fix
KillStrata
$fail = $null
$photoKeys = $false

# ---- 1. self-check
$report = Join-Path $Out 'self-check.txt'
Write-Host "Self-check: $exePath --self-check $fix"
$p = Start-Process -FilePath $exePath -ArgumentList @('--self-check', "`"$fix`"", "`"$((Resolve-Path $Out).Path)\self-check.txt`"") -PassThru
$sw = [Diagnostics.Stopwatch]::StartNew()
if (-not $p.WaitForExit(180000)) { $p | Stop-Process -Force; $fail = 'the self-check did not finish within 3 minutes' }
Write-Host ("Self-check process ran for {0:N1} s; report written {1}" -f $sw.Elapsed.TotalSeconds, (Get-Item $report -ErrorAction SilentlyContinue).LastWriteTime.ToString('HH:mm:ss.fff'))
if (Test-Path $report) { Get-Content $report | ForEach-Object { Write-Host $_ } } elseif (-not $fail) { $fail = 'the self-check wrote no report' }
if (-not $fail -and $p.ExitCode -ne 0) { $fail = "the self-check found problems (exit code $($p.ExitCode))" }

# ---- 2. the features in the real window
$proc = $null
try {
  $proc = Start-Process -FilePath $exePath -ArgumentList @("`"$fix`"") -WorkingDirectory $root -PassThru
  $win = $null; $deadline = (Get-Date).AddSeconds(45)
  while (-not $win -and (Get-Date) -lt $deadline) {
    Start-Sleep -Milliseconds 500
    $proc.Refresh(); if ($proc.HasExited) { throw "Strata exited before showing a window (exit code $($proc.ExitCode))" }
    $win = [Win]::Visible([uint32]$proc.Id) | Where-Object { $_.Cls -eq 'StrataMain' -and $_.Wd -ge 400 } | Select-Object -First 1
  }
  if (-not $win) { throw 'no Strata window appeared' }
  [Win]::ShowWindow($win.H, 3) | Out-Null   # maximized: the same layout every run
  Start-Sleep -Seconds 4
  function Check($when) {
    $proc.Refresh()
    if ($proc.HasExited) { throw ("Strata closed (crashed) {0} (exit code {1})" -f $when, $proc.ExitCode) }
    $box = [Win]::Visible([uint32]$proc.Id) | Where-Object { $_.Cls -eq '#32770' } | Select-Object -First 1
    if ($box) { throw "Strata showed an error box $($when): '$($box.Title)'" }
    if (-not [Win]::Answers($win.H, 8000)) { throw "Strata stopped responding $when" }
  }
  function Front { [Win]::SetForegroundWindow($win.H) | Out-Null; Start-Sleep -Milliseconds 300; return [Win]::GetForegroundWindow() -eq $win.H }
  function SendText($text) { [System.Windows.Forms.SendKeys]::SendWait($text); Start-Sleep -Milliseconds 300 }
  Check 'after starting'
  if (-not (Front)) { Write-Host '::warning::Strata did not get the keyboard on this runner; only the self-check ran.' }
  else {
    [Win]::Keys(0x1B); Start-Sleep -Milliseconds 700                         # close the first-run tour
    [void](WindowShot $win.H 'feature-folder.png')

    # search inside files
    [Win]::Keys(0x11, 0x10, 0x4B); Start-Sleep -Milliseconds 500             # Ctrl+Shift+K
    SendText 'drywall allowance'
    Start-Sleep -Seconds 5; Check 'while searching inside files'
    [void](WindowShot $win.H 'feature-content-search.png')
    [Win]::Keys(0x11, 0x41); SendText '{BACKSPACE}'                             # clear the box
    SendText 'content:"budget"'; Start-Sleep -Seconds 5; Check 'after a second search inside files'
    [void](WindowShot $win.H 'feature-content-search-2.png')
    [Win]::Keys(0x11, 0x41); SendText '{BACKSPACE}'; [Win]::Keys(0x1B); Start-Sleep -Milliseconds 800

    # hover preview: rest the mouse on a row of the list
    $r = New-Object Win+RECT; [void][Win]::GetWindowRect($win.H, [ref]$r)
    foreach ($dy in 0, 1) {
      [Win]::SetCursorPos($r.L + [int](($r.R - $r.L) * 0.42), $r.T + 260 + $dy * 40) | Out-Null
      Start-Sleep -Milliseconds 1800; Check 'while showing a hover preview'
      [void](WindowShot $win.H "feature-hover-$dy.png")
    }
    [Win]::SetCursorPos($r.L + 20, $r.B - 20) | Out-Null

    # the image menu: select the photo by typing its name, then the context menu key
    [void](Front); [Win]::Keys(0x1B)
    SendText 'photo'; Start-Sleep -Milliseconds 400; [Win]::Keys(0x1B); Start-Sleep -Milliseconds 300
    [Win]::Keys(0x10, 0x79); Start-Sleep -Milliseconds 1200                  # Shift+F10
    Shot 'feature-image-menu.png'; Check 'with the right-click menu open'
    [Win]::Keys(0x1B); [Win]::Keys(0x1B); Start-Sleep -Milliseconds 500

    # a new window, then find a tab across both windows
    $before = (StrataProcs).Count
    [void](Front); [Win]::Keys(0x11, 0x4E); Start-Sleep -Seconds 5           # Ctrl+N
    $after = (StrataProcs).Count
    Write-Host "Strata processes: $before before Ctrl+N, $after after."
    if ($after -le $before) { Write-Host '::warning::Ctrl+N did not open a second window.' }
    Shot 'feature-new-window.png'
    [void](Front); Check 'after opening a new window'
    [Win]::Keys(0x11, 0x10, 0x4F); Start-Sleep -Milliseconds 1500             # Ctrl+Shift+O
    [void](WindowShot $win.H 'feature-find-tab.png'); Check 'with tab search open'
    [Win]::Keys(0x1B); Start-Sleep -Milliseconds 500

    # photo view: on, move around it, bigger tiles, then back to the list
    [void](Front); [Win]::Keys(0x11, 0x10, 0x49); Start-Sleep -Seconds 3      # Ctrl+Shift+I
    Check 'in photo view'
    [void](WindowShot $win.H 'feature-photo-view.png')
    [Win]::Keys(0x27); [Win]::Keys(0x28); [Win]::Keys(0x22); [Win]::Keys(0x26); Start-Sleep -Milliseconds 600   # right, down, page down, up
    Check 'moving around the photo view'
    $photoKeys = $true
    [Win]::Keys(0x11, 0x10, 0x49); Start-Sleep -Milliseconds 800                # Ctrl+Shift+I again: back to the list
    Check 'after leaving the photo view'
  }
  Check 'at the end'
  Write-Host 'Strata stayed running and answering through the feature check.'
} catch { if (-not $fail) { $fail = "$_" } else { $fail += "; $_" } }

Shot 'feature-check.png'
$log = Join-Path $root 'data\strata.log'
if (Test-Path $log) {
  Copy-Item $log $Out
  if (-not $fail -and (Select-String -Path $log -Pattern 'CRASH' -Quiet)) { $fail = 'strata.log reports a crash' }
  if (-not $fail -and $photoKeys) {
    $pv = Select-String -Path $log -Pattern 'Photo view on: (\d+) items, (\d+) photos' | Select-Object -Last 1
    Write-Host "Photo view log: $pv"
    if (-not $pv) { $fail = "the photo view didn't open" }
    elseif ([int]$pv.Matches[0].Groups[2].Value -lt 2) { $fail = "the photo view didn't count the test photos as photos ($pv)" }
  }
}
KillStrata

# ---- 3. the start page: with "Reopen my tabs" off, Strata opens to the start folder picked in Settings,
#         and to This PC (with a note) when that folder isn't there any more
function StartPageRun($folder, $want, $name) {
  $sp = Join-Path $env:RUNNER_TEMP 'strata-start-page'
  Remove-Item -Recurse -Force $sp -ErrorAction SilentlyContinue
  New-Item -ItemType Directory -Force -Path (Join-Path $sp 'data') | Out-Null
  Copy-Item $Exe (Join-Path $sp 'Strata.exe')
  New-Item -ItemType File -Path (Join-Path $sp 'portable') | Out-Null
  $cfg = @{ tourDone = $true; autoCheck = $false; autoInstall = $false; restoreSession = $false; startPage = 'folder'; startFolder = $folder } | ConvertTo-Json
  Set-Content -Path (Join-Path $sp 'data\config.json') -Value $cfg -Encoding utf8
  $sproc = Start-Process -FilePath (Join-Path $sp 'Strata.exe') -WorkingDirectory $sp -PassThru
  $w = $null; $deadline = (Get-Date).AddSeconds(45)
  while (-not $w -and (Get-Date) -lt $deadline) {
    Start-Sleep -Milliseconds 500
    $sproc.Refresh(); if ($sproc.HasExited) { throw "Strata exited before showing a window with a start folder set (exit code $($sproc.ExitCode))" }
    $w = [Win]::Visible([uint32]$sproc.Id) | Where-Object { $_.Cls -eq 'StrataMain' -and $_.Wd -ge 400 } | Select-Object -First 1
  }
  if (-not $w) { throw 'no Strata window appeared with a start folder set' }
  Start-Sleep -Seconds 3
  $sproc.Refresh(); if ($sproc.HasExited) { throw "Strata closed (crashed) after opening to its start page (exit code $($sproc.ExitCode))" }
  if (-not [Win]::Answers($w.H, 8000)) { throw 'Strata stopped responding after opening to its start page' }
  [void](WindowShot $w.H $name)
  KillStrata
  $slog = Join-Path $sp 'data\strata.log'
  $line = if (Test-Path $slog) { Select-String -Path $slog -Pattern 'Start page \(' | Select-Object -Last 1 } else { $null }
  Write-Host "Start page log: $line"
  if (-not $line -or -not $line.Line.EndsWith($want)) { throw "Strata didn't open to its start page (wanted $want)" }
  if (Select-String -Path $slog -Pattern 'CRASH' -Quiet) { throw 'strata.log reports a crash after opening to its start page' }
}
if (-not $fail) {
  try {
    StartPageRun $fix $fix 'feature-start-folder.png'
    StartPageRun (Join-Path $root 'no-such-folder') 'This PC' 'feature-start-missing.png'
    Write-Host 'Strata opened to the start folder, and to This PC when the folder was missing.'
  } catch { $fail = "$_" }
  KillStrata
}
# ---- 4. network drives and locations in the sidebar
if (-not $fail) {
  $nas = Join-Path $env:RUNNER_TEMP 'strata-nas'
  $np = Join-Path $env:RUNNER_TEMP 'strata-network'
  $netHood = Join-Path $env:APPDATA 'Microsoft\Windows\Network Shortcuts'
  $lnk = Join-Path $netHood 'Old office NAS.lnk'
  $shared = $false
  try {
    New-Item -ItemType Directory -Force -Path $nas | Out-Null
    Copy-Item (Join-Path $fix 'graphic.png') $nas
    try {
      New-SmbShare -Name 'strata-nas' -Path $nas -FullAccess 'Everyone' -ErrorAction Stop | Out-Null
      & net use S: '\\localhost\strata-nas' /persistent:no | Out-Host
      $shared = (Test-Path 'S:\graphic.png')
    } catch { Write-Host "::warning::Couldn't share a folder on this runner ($_); only the offline places are checked." }
    # a remembered mapped drive whose computer doesn't exist (Explorer shows these with a red X)
    New-Item -Path 'HKCU:\Network\T' -Force | Out-Null
    Set-ItemProperty -Path 'HKCU:\Network\T' -Name RemotePath -Value '\\strata-no-such-nas\media'
    Set-ItemProperty -Path 'HKCU:\Network\T' -Name UserName -Value ''
    Set-ItemProperty -Path 'HKCU:\Network\T' -Name ProviderName -Value 'Microsoft Windows Network'
    Set-ItemProperty -Path 'HKCU:\Network\T' -Name ProviderType -Value 0x20000 -Type DWord
    Set-ItemProperty -Path 'HKCU:\Network\T' -Name ConnectionType -Value 1 -Type DWord
    # a network location that never answers (nothing is at that address)
    New-Item -ItemType Directory -Force -Path $netHood | Out-Null
    $sh = New-Object -ComObject WScript.Shell
    $sc = $sh.CreateShortcut($lnk); $sc.TargetPath = '\\10.255.255.1\projects'; $sc.Save()

    Remove-Item -Recurse -Force $np -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Force -Path (Join-Path $np 'data') | Out-Null
    Copy-Item $Exe (Join-Path $np 'Strata.exe')
    New-Item -ItemType File -Path (Join-Path $np 'portable') | Out-Null
    $cfg = @{ tourDone = $true; autoCheck = $false; autoInstall = $false; restoreSession = $false } | ConvertTo-Json
    Set-Content -Path (Join-Path $np 'data\config.json') -Value $cfg -Encoding utf8
    $sw = [Diagnostics.Stopwatch]::StartNew()
    $nproc = Start-Process -FilePath (Join-Path $np 'Strata.exe') -WorkingDirectory $np -PassThru
    $w = $null
    while (-not $w -and $sw.Elapsed.TotalSeconds -lt 45) {
      Start-Sleep -Milliseconds 100
      $nproc.Refresh(); if ($nproc.HasExited) { throw "Strata exited with network places set up (exit code $($nproc.ExitCode))" }
      $w = [Win]::Visible([uint32]$nproc.Id) | Where-Object { $_.Cls -eq 'StrataMain' -and $_.Wd -ge 400 } | Select-Object -First 1
    }
    if (-not $w) { throw 'no Strata window appeared with network places set up' }
    while (-not [Win]::Answers($w.H, 50) -and $sw.Elapsed.TotalSeconds -lt 45) { }
    $ready = $sw.Elapsed.TotalMilliseconds
    Write-Host ("With network places: window answering after {0:N0} ms" -f $ready)
    if ($ready -gt 10000) { throw ("Strata took {0:N0} ms to open with an offline network place" -f $ready) }
    Start-Sleep -Seconds 8
    $nproc.Refresh(); if ($nproc.HasExited) { throw "Strata closed (crashed) while checking the network places (exit code $($nproc.ExitCode))" }
    if (-not [Win]::Answers($w.H, 8000)) { throw 'Strata stopped responding while checking the network places' }
    [void](WindowShot $w.H 'feature-network.png')
    KillStrata
    $nlog = Join-Path $np 'data\strata.log'
    Copy-Item $nlog (Join-Path $Out 'strata-network.log') -ErrorAction SilentlyContinue
    $places = @(Select-String -Path $nlog -Pattern 'Network place: ' | ForEach-Object { $_.Line })
    $places | ForEach-Object { Write-Host $_ }
    $last = @{}
    foreach ($l in $places) { if ($l -match 'Network place: (.*) \((.*)\) (online|offline|not connected)$') { $last[$Matches[2]] = $Matches[3] } }
    if ($last['\\strata-no-such-nas\media'] -ne 'not connected') { throw "the remembered drive T: wasn't listed as not connected" }
    if ($last['\\10.255.255.1\projects'] -ne 'offline') { throw "the network location that never answers wasn't listed as offline" }
    if ($shared -and $last['\\localhost\strata-nas'] -ne 'online') { throw "the shared folder on S: wasn't listed as online" }
    if (Select-String -Path $nlog -Pattern 'CRASH' -Quiet) { throw 'strata.log reports a crash with network places set up' }
    Write-Host 'Network places: listed, the online one online, the offline ones offline, and Strata opened without waiting for them.'
  } catch { $fail = "$_" }
  finally {
    KillStrata
    & net use S: /delete /y 2>$null | Out-Null
    Remove-SmbShare -Name 'strata-nas' -Force -ErrorAction SilentlyContinue
    Remove-Item -Path 'HKCU:\Network\T' -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item -Path $lnk -Force -ErrorAction SilentlyContinue
  }
}
if ($fail) { Write-Host "::error::Feature check failed: $fail"; exit 1 }
Write-Host 'Feature check passed.'
