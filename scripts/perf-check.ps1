# Performance check for Strata: times start-up and reads memory and CPU use on a real Windows machine
# (the GitHub Windows runner), for two builds side by side, so a change can be compared with the last
# release on the same machine in the same run.
#
#   ./scripts/perf-check.ps1 -Old old/Strata.exe -New dist/Strata.exe -Out perf
#
# Each build runs in portable mode from its own throwaway folder (settings written up front: no tour,
# no update check), so nothing on the machine is touched. The scenarios:
#   start-up   time from launch until the window is up, and until it answers messages (first frame drawn)
#   idle       CPU used over 15 seconds doing nothing, and memory (working set and private bytes)
#   big folder open a folder of 20,000 files and 400 subfolders: time until it answers, CPU over the
#              first 12 seconds (listing, icons, folder sizes), memory afterwards
#   scrolling  6 seconds of mouse-wheel scrolling through that folder: CPU used (lower = cheaper frames)
#   index      the whole-PC index turned on with a 1.5 million entry index on disk: memory once loaded,
#              then CPU used over 15 seconds of doing nothing (0.8.0 on: with the drives being watched)
# Each scenario runs 3 times per build, alternating, and the median is reported. Results go to
# $Out\perf.md (also the job summary) and to the log as lines starting "PERF|".
param([string]$Old, [string]$New = 'dist/Strata.exe', [string]$Out = 'perf', [int]$Runs = 3, [string]$OldLabel = 'last release')
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force -Path $Out | Out-Null

Add-Type @'
using System; using System.Collections.Generic; using System.IO; using System.Runtime.InteropServices; using System.Text;
public static class PW {
  public delegate bool EnumProc(IntPtr h, IntPtr p);
  [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc f, IntPtr p);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] static extern int GetClassName(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint msg, IntPtr wp, IntPtr lp);
  [DllImport("user32.dll")] public static extern IntPtr SendMessageTimeout(IntPtr h, uint msg, IntPtr wp, IntPtr lp, uint flags, uint ms, out IntPtr res);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  public static IntPtr MainWindow(uint want) {
    IntPtr found = IntPtr.Zero;
    EnumWindows((h, p) => {
      uint pid; GetWindowThreadProcessId(h, out pid);
      if (pid != want || !IsWindowVisible(h)) return true;
      var c = new StringBuilder(64); GetClassName(h, c, 64);
      if (c.ToString() == "StrataMain") { found = h; return false; }
      return true;
    }, IntPtr.Zero);
    return found;
  }
  public static bool Answers(IntPtr h, uint ms) { IntPtr r; return SendMessageTimeout(h, 0, IntPtr.Zero, IntPtr.Zero, 2, ms, out r) != IntPtr.Zero; }
  public static void Wheel(IntPtr h, int delta) {
    RECT r; GetWindowRect(h, out r);
    int x = r.L + (r.R - r.L) * 2 / 3, y = r.T + (r.B - r.T) / 2;   // over the file list
    long wp = ((long)(ushort)(short)delta) << 16;
    long lp = ((long)(ushort)y << 16) | (ushort)x;
    PostMessage(h, 0x020A, (IntPtr)wp, (IntPtr)lp);
  }
  // A synthetic index.bin: `folders` folders under C:\ with `perFolder` files each. Format version 1 for
  // builds before 0.8.0, 2 after (same layout; 2 also keeps each folder's "contents changed" time, so the
  // root carries C:\'s real one and a 0.8.0 build's catch-up pass doesn't read the whole drive).
  public static void WriteIndex(string path, int folders, int perFolder, uint version, ulong rootTime) {
    var names = new StringBuilder();
    var entries = new MemoryStream();
    var w = new BinaryWriter(entries);
    var rnd = new Random(7);
    string[] ext = { ".jpg", ".png", ".txt", ".pdf", ".docx", ".mp4", ".dll", ".json", ".cs", ".xml" };
    Action<uint, string, ushort, ulong> add = (parent, name, flags, size) => {
      w.Write(parent); w.Write((uint)names.Length); w.Write((ushort)name.Length); w.Write(flags); w.Write(0u);
      w.Write(size); w.Write((ulong)132800000000000000UL + (ulong)rnd.Next(1, 1000000000));
      names.Append(name);
    };
    add(uint.MaxValue, "C:\\", 1, 0);
    entries.Position = 24; w.Write(rootTime); entries.Position = entries.Length;
    for (int f = 0; f < folders; ++f) {
      uint dir = (uint)(entries.Length / 32);
      add(0, "Folder " + f.ToString("D5") + " Project Files", 1, 0);
      for (int i = 0; i < perFolder; ++i)
        add(dir, "Document_" + f.ToString("D5") + "_" + i.ToString("D4") + "_Final Version" + ext[i % ext.Length], 0, (ulong)rnd.Next(1, 50000000));
    }
    w.Flush();
    using (var fs = File.Create(path)) {
      var o = new BinaryWriter(fs);
      o.Write(0x58444E53u); o.Write(version); o.Write((ulong)DateTimeOffset.UtcNow.ToUnixTimeSeconds());
      o.Write((ulong)(entries.Length / 32)); o.Write((ulong)names.Length);
      entries.Position = 0; entries.CopyTo(fs);
      o.Write(Encoding.Unicode.GetBytes(names.ToString()));
    }
  }
}
'@

$tmp = if ($env:RUNNER_TEMP) { $env:RUNNER_TEMP } else { $env:TEMP }
$work = Join-Path $tmp 'strata-perf'
Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force -Path $work | Out-Null

# The big folder: 20,000 files and 400 subfolders of 25 files each (for the folder sizes)
$big = Join-Path $work 'Big folder'
New-Item -ItemType Directory -Force -Path $big | Out-Null
Write-Host 'Making the big test folder...'
$exts = '.jpg', '.png', '.txt', '.pdf', '.docx', '.mp4', '.zip', '.json', '.cs', '.xlsx'
for ($i = 0; $i -lt 20000; ++$i) { [IO.File]::WriteAllText((Join-Path $big ('File {0:D5} report{1}' -f $i, $exts[$i % 10])), 'x') }
for ($d = 0; $d -lt 400; ++$d) {
  $sub = Join-Path $big ('Folder {0:D3}' -f $d)
  New-Item -ItemType Directory -Force -Path $sub | Out-Null
  for ($i = 0; $i -lt 25; ++$i) { [IO.File]::WriteAllBytes((Join-Path $sub "part $i.bin"), (New-Object byte[] (1024 * ($i + 1)))) }
}
$indexFile = Join-Path $work 'index.bin'
$index2File = Join-Path $work 'index2.bin'
$rootTime = [uint64](Get-Item 'C:\').LastWriteTimeUtc.ToFileTimeUtc()
[PW]::WriteIndex($indexFile, 1500, 1000, 1, $rootTime)
[PW]::WriteIndex($index2File, 1500, 1000, 2, $rootTime)
Write-Host ("Synthetic index: {0:N0} MB on disk" -f ((Get-Item $indexFile).Length / 1MB))

function Json($s) { ($s -replace '\\', '\\') }
function Setup($exe, $name, [string]$folder, [bool]$index) {
  $root = Join-Path $work $name
  Remove-Item -Recurse -Force $root -ErrorAction SilentlyContinue
  New-Item -ItemType Directory -Force -Path (Join-Path $root 'data') | Out-Null
  Copy-Item $exe (Join-Path $root 'Strata.exe')
  New-Item -ItemType File -Path (Join-Path $root 'portable') | Out-Null
  $tabs = if ($folder) { '{"left":"' + (Json $folder) + '","right":"","active":0}' } else { '{"left":"' + (Json $env:USERPROFILE) + '","right":"","active":0}' }
  $cfg = '{"tourDone":true,"autoCheck":false,"autoInstall":false,"restoreSession":true,"useIndex":' + ($index.ToString().ToLower()) +
         ',"window":{"left":40,"top":20,"right":1000,"bottom":740,"maximized":false},"session":{"tabs":[' + $tabs + '],"active":0}}'
  Set-Content -Path (Join-Path $root 'data\config.json') -Value $cfg -Encoding utf8
  if ($index) {
    # a build that knows format 2 (0.8.0 on) gets that one; older builds only read format 1
    $v = [Diagnostics.FileVersionInfo]::GetVersionInfo((Resolve-Path $exe).Path)
    $two = $v.FileMajorPart -gt 0 -or $v.FileMinorPart -ge 8
    Copy-Item ($(if ($two) { $index2File } else { $indexFile })) (Join-Path $root 'data\index.bin')
  }
  return $root
}
function Stop-Strata { Get-Process -Name Strata -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue; Start-Sleep -Milliseconds 800 }
function Start-Strata($root) {
  Stop-Strata
  $sw = [Diagnostics.Stopwatch]::StartNew()
  $p = Start-Process -FilePath (Join-Path $root 'Strata.exe') -WorkingDirectory $root -PassThru
  $h = [IntPtr]::Zero
  while ($h -eq [IntPtr]::Zero -and $sw.ElapsedMilliseconds -lt 30000) { Start-Sleep -Milliseconds 5; $h = [PW]::MainWindow([uint32]$p.Id) }
  if ($h -eq [IntPtr]::Zero) { throw "no window from $root" }
  $shown = $sw.Elapsed.TotalMilliseconds
  while (-not [PW]::Answers($h, 50) -and $sw.ElapsedMilliseconds -lt 30000) { }
  $ready = $sw.Elapsed.TotalMilliseconds
  return @{ P = $p; H = $h; Shown = $shown; Ready = $ready }
}
function Cpu($p) { $p.Refresh(); return $p.TotalProcessorTime.TotalMilliseconds }
function Mem($p) { $p.Refresh(); return @{ WS = $p.WorkingSet64 / 1MB; Priv = $p.PrivateMemorySize64 / 1MB } }
function Close-Strata($s) {
  [PW]::PostMessage($s.H, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
  if (-not $s.P.WaitForExit(10000)) { Stop-Strata }
}

$builds = [ordered]@{ old = $Old; new = $New }
$results = @{}
function Add($build, $metric, $value) { $k = "$build|$metric"; if (-not $results[$k]) { $results[$k] = New-Object System.Collections.ArrayList }; [void]$results[$k].Add([double]$value) }

# warm-up (first start of each build loads its DLLs from cold)
foreach ($b in $builds.Keys) { $r = Setup $builds[$b] "warm-$b" $null $false; $s = Start-Strata $r; Start-Sleep 2; Close-Strata $s }

for ($run = 1; $run -le $Runs; ++$run) {
  foreach ($b in $builds.Keys) {
    Write-Host "Run $run, $b build"
    # start-up and idle
    $r = Setup $builds[$b] "idle-$b-$run" $null $false
    $s = Start-Strata $r
    Add $b 'startup_window_ms' $s.Shown
    Add $b 'startup_ready_ms' $s.Ready
    Start-Sleep -Seconds 5
    $c0 = Cpu $s.P; Start-Sleep -Seconds 15; $c1 = Cpu $s.P
    Add $b 'idle_cpu_ms_per_15s' ($c1 - $c0)
    $m = Mem $s.P; Add $b 'idle_workingset_mb' $m.WS; Add $b 'idle_private_mb' $m.Priv
    Close-Strata $s

    # big folder, then scrolling through it
    $r = Setup $builds[$b] "big-$b-$run" $big $false
    $s = Start-Strata $r
    Add $b 'bigfolder_ready_ms' $s.Ready
    $c0 = Cpu $s.P; Start-Sleep -Seconds 12; $c1 = Cpu $s.P
    Add $b 'bigfolder_cpu_ms_first_12s' ($c1 - $c0)
    $m = Mem $s.P; Add $b 'bigfolder_workingset_mb' $m.WS; Add $b 'bigfolder_private_mb' $m.Priv
    $c0 = Cpu $s.P
    for ($i = 0; $i -lt 120; ++$i) { [PW]::Wheel($s.H, -120); Start-Sleep -Milliseconds 50 }
    Start-Sleep -Milliseconds 400
    $c1 = Cpu $s.P
    Add $b 'scroll_cpu_ms_per_6s' ($c1 - $c0)
    if (-not [PW]::Answers($s.H, 5000)) { throw "$b build stopped answering while scrolling" }
    Close-Strata $s

    # whole-PC index loaded
    $r = Setup $builds[$b] "index-$b-$run" $null $true
    $s = Start-Strata $r
    Start-Sleep -Seconds 12
    $m = Mem $s.P; Add $b 'index_workingset_mb' $m.WS; Add $b 'index_private_mb' $m.Priv
    $c0 = Cpu $s.P; Start-Sleep -Seconds 15; $c1 = Cpu $s.P
    Add $b 'index_idle_cpu_ms_per_15s' ($c1 - $c0)
    Close-Strata $s
  }
}
Stop-Strata

function Median($list) { $a = @($list | Sort-Object); if ($a.Count -eq 0) { return $null }; return $a[[int][Math]::Floor(($a.Count - 1) / 2)] }
$labels = [ordered]@{
  startup_window_ms = 'Start-up: window appears (ms)'; startup_ready_ms = 'Start-up: first frame drawn, answering (ms)'
  idle_cpu_ms_per_15s = 'Idle: CPU time over 15 s (ms)'; idle_workingset_mb = 'Idle: working set (MB)'; idle_private_mb = 'Idle: private memory (MB)'
  bigfolder_ready_ms = 'Big folder: window answering (ms)'; bigfolder_cpu_ms_first_12s = 'Big folder: CPU time, first 12 s (ms)'
  bigfolder_workingset_mb = 'Big folder: working set (MB)'; bigfolder_private_mb = 'Big folder: private memory (MB)'
  scroll_cpu_ms_per_6s = 'Scrolling 6 s: CPU time (ms)'
  index_workingset_mb = 'Index on (1.5M items): working set (MB)'; index_private_mb = 'Index on (1.5M items): private memory (MB)'
  index_idle_cpu_ms_per_15s = 'Index on, idle: CPU time over 15 s (ms)'
}
$md = "| Measure | $OldLabel (old) | this build (new) | change |`n|---|---:|---:|---:|`n"
foreach ($k in $labels.Keys) {
  $o = Median $results["old|$k"]; $n = Median $results["new|$k"]
  $pct = if ($o) { '{0:+0;-0;0}%' -f (($n - $o) / $o * 100) } else { '' }
  $md += ('| {0} | {1:N1} | {2:N1} | {3} |' -f $labels[$k], $o, $n, $pct) + "`n"
  Write-Host ('PERF|{0}|old={1:N1}|new={2:N1}|runs old={3} new={4}' -f $k, $o, $n, ($results["old|$k"] -join ','), ($results["new|$k"] -join ','))
}
Set-Content -Path (Join-Path $Out 'perf.md') -Value $md -Encoding utf8
if ($env:GITHUB_STEP_SUMMARY) { Add-Content -Path $env:GITHUB_STEP_SUMMARY -Value ("## Strata performance`n`n" + $md) }
Write-Host $md
