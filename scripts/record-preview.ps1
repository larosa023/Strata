# Records the short preview clip for the README on a real Windows machine (the GitHub Windows runner):
# makes a folder of sample projects, opens Strata on it and plays a scripted walk-through with the keyboard
# (open folders, split screen, version stack, copy to the other pane, command palette, right-click menu,
# delete, the tour) while ffmpeg records the window.
#
# Writes $Out\preview.mp4 plus a few still pictures. Run by the Build workflow when it's started by hand
# with "record_preview" ticked; it publishes nothing.
param([string]$Exe = 'dist/Strata.exe', [string]$Out = 'preview')
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force -Path $Out | Out-Null
Add-Type -AssemblyName System.Drawing, System.Windows.Forms
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class W {
  [DllImport("user32.dll")] public static extern IntPtr FindWindow(string cls, string title);
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int cx, int cy, uint flags);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  public static void Keys(params byte[] vks) {
    foreach (var k in vks) keybd_event(k, 0, 0, UIntPtr.Zero);
    for (int i = vks.Length - 1; i >= 0; --i) keybd_event(vks[i], 0, 2, UIntPtr.Zero);
  }
}
'@
function Key([byte[]]$vk, [int]$after = 350) { [W]::Keys($vk); Start-Sleep -Milliseconds $after }
function TypeText([string]$text, [int]$gap = 90, [int]$after = 300) {
  foreach ($c in $text.ToCharArray()) { [System.Windows.Forms.SendKeys]::SendWait([string]$c); Start-Sleep -Milliseconds $gap }
  Start-Sleep -Milliseconds $after
}
function Still($h, $name) {
  $r = New-Object W+RECT; [void][W]::GetWindowRect($h, [ref]$r)
  $b = New-Object System.Drawing.Bitmap ($r.R - $r.L), ($r.B - $r.T)
  $g = [System.Drawing.Graphics]::FromImage($b); $g.CopyFromScreen($r.L, $r.T, 0, 0, $b.Size); $g.Dispose()
  $b.Save((Join-Path $Out $name), [System.Drawing.Imaging.ImageFormat]::Png); $b.Dispose()
}

# ---- sample data: a few construction projects
$demo = Join-Path $env:RUNNER_TEMP 'StrataDemo'
Remove-Item -Recurse -Force $demo -ErrorAction SilentlyContinue
$proj = Join-Path $demo 'Projects'
$rnd = New-Object System.Random 7
function MakeFile($path, [int]$kb) {
  New-Item -ItemType Directory -Force -Path (Split-Path $path) | Out-Null
  $bytes = New-Object byte[] ($kb * 1024); $rnd.NextBytes($bytes); [IO.File]::WriteAllBytes($path, $bytes)
}
function MakePhoto($path, $seed) {
  New-Item -ItemType Directory -Force -Path (Split-Path $path) | Out-Null
  $bmp = New-Object System.Drawing.Bitmap 480, 320
  $g = [System.Drawing.Graphics]::FromImage($bmp)
  $r = New-Object System.Random $seed
  $c1 = [System.Drawing.Color]::FromArgb(255, 60 + $r.Next(120), 90 + $r.Next(100), 120 + $r.Next(120))
  $c2 = [System.Drawing.Color]::FromArgb(255, 20 + $r.Next(60), 30 + $r.Next(60), 40 + $r.Next(60))
  $br = New-Object System.Drawing.Drawing2D.LinearGradientBrush (New-Object System.Drawing.Rectangle 0, 0, 480, 320), $c1, $c2, 70
  $g.FillRectangle($br, 0, 0, 480, 320)
  for ($i = 0; $i -lt 6; $i++) { $g.FillRectangle((New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(90, 255, 255, 255))), 40 + $r.Next(360), 160 + $r.Next(100), 30 + $r.Next(60), 10 + $r.Next(60)) }
  $g.Dispose(); $bmp.Save($path, [System.Drawing.Imaging.ImageFormat]::Jpeg); $bmp.Dispose()
}
foreach ($p in 'Smith Residence', 'Harbor Clinic', 'Oak Street Retail', 'Warehouse Expansion', 'Riverside Apartments', 'Estimating Templates', 'Archive 2025') {
  New-Item -ItemType Directory -Force -Path (Join-Path $proj $p) | Out-Null
}
$smith = Join-Path $proj 'Smith Residence'
foreach ($d in 'Bids', 'Drawings', 'Photos', 'Submittals') { New-Item -ItemType Directory -Force -Path (Join-Path $smith $d) | Out-Null }
MakeFile "$smith\Plans_rev1.pdf" 2400; MakeFile "$smith\Plans_rev2.pdf" 2600; MakeFile "$smith\Plans_rev3.pdf" 2750
MakeFile "$smith\Quantity takeoff.xlsx" 380; MakeFile "$smith\Cost estimate.xlsx" 220; MakeFile "$smith\Schedule.xlsx" 96
MakeFile "$smith\Scope of work.docx" 64; MakeFile "$smith\Site visit notes.txt" 4; MakeFile "$smith\Old notes.txt" 3
MakeFile "$smith\Bids\Concrete - Ortiz.pdf" 300; MakeFile "$smith\Bids\Framing - North Bay.pdf" 280; MakeFile "$smith\Bids\Electrical - Volt.pdf" 260
for ($i = 1; $i -le 8; $i++) { MakePhoto "$smith\Photos\Site $i.jpg" $i }
fsutil file createnew "$smith\Site survey scans.zip" 2147483648 | Out-Null
$harbor = Join-Path $proj 'Harbor Clinic'
MakeFile "$harbor\Takeoff.xlsx" 410; MakeFile "$harbor\Drawings set.pdf" 5100; MakeFile "$harbor\Bid form.docx" 70
for ($i = 1; $i -le 3; $i++) { MakePhoto "$harbor\Walkthrough $i.jpg" (20 + $i) }
foreach ($f in 'Unit costs 2026.xlsx', 'Bid letter.docx', 'Takeoff template.xlsx') { MakeFile (Join-Path $proj "Estimating Templates\$f") 120 }

# ---- Strata, portable, with settings for the recording (no tour on start, solid background, no update check)
$root = Join-Path $env:RUNNER_TEMP 'strata-preview'
Remove-Item -Recurse -Force $root -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force -Path "$root\data" | Out-Null
Copy-Item $Exe "$root\Strata.exe"
New-Item -ItemType File -Path "$root\portable" | Out-Null

try { Set-DisplayResolution -Width 1920 -Height 1080 -Force -ErrorAction Stop; Write-Host 'Screen set to 1920x1080' } catch { Write-Host "Screen size unchanged: $_" }
Start-Sleep 2
$scr = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds
$ww = [Math]::Min(1280, $scr.Width); $wh = [Math]::Min(800, $scr.Height - 40)
$wx = [int](($scr.Width - $ww) / 2); $wy = [int](($scr.Height - $wh) / 2)
Write-Host "Screen $($scr.Width)x$($scr.Height), window $ww x $wh at $wx,$wy"
$cfg = @{
  tourDone = $true; backdrop = 'solid'; theme = 'dark'; restoreSession = $false; autoCheck = $false; layout = 'single'
  window = @{ left = $wx; top = $wy; right = $wx + $ww; bottom = $wy + $wh; maximized = $false }
  pins = @(@{ path = $proj; name = 'Projects' }, @{ path = $smith; name = 'Smith Residence' }, @{ path = (Join-Path $proj 'Estimating Templates'); name = 'Templates' })
}
$cfg | ConvertTo-Json -Depth 5 | Set-Content -Path "$root\data\config.json" -Encoding utf8

$p = Start-Process -FilePath "$root\Strata.exe" -ArgumentList "`"$demo`"" -WorkingDirectory $root -PassThru
$h = [IntPtr]::Zero
for ($i = 0; $i -lt 60 -and $h -eq [IntPtr]::Zero; $i++) { Start-Sleep -Milliseconds 500; $h = [W]::FindWindow('StrataMain', [NullString]::Value) }
if ($h -eq [IntPtr]::Zero) { throw 'Strata did not open' }
[void][W]::SetWindowPos($h, [IntPtr]::Zero, $wx, $wy, $ww, $wh, 0x0040)
[void][W]::SetForegroundWindow($h)
Start-Sleep 3

# ---- record
$ff = (Get-Command ffmpeg -ErrorAction SilentlyContinue).Source
if (-not $ff) { $ff = Get-ChildItem 'C:\ProgramData\chocolatey\bin\ffmpeg.exe' -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty FullName }
if (-not $ff) { throw 'ffmpeg not found' }
$mp4 = Join-Path $Out 'preview-raw.mp4'
$rec = Start-Process -FilePath $ff -ArgumentList @('-y', '-loglevel', 'error', '-f', 'gdigrab', '-framerate', '30', '-offset_x', "$wx", '-offset_y', "$wy",
  '-video_size', "${ww}x${wh}", '-draw_mouse', '0', '-i', 'desktop', '-t', '34', '-c:v', 'libx264', '-preset', 'veryfast', '-crf', '18', '-pix_fmt', 'yuv420p', $mp4) -PassThru -NoNewWindow
Start-Sleep -Milliseconds 1200
[void][W]::SetForegroundWindow($h)

# 1. open Projects, then Smith Residence: rows slide in
TypeText 'Proj' 70 200; Key 0x0D 1300
TypeText 'Smith' 70 200; Key 0x0D 1500
# 2. the version stack: Plans_rev1-3 shown as one row, opened with Right
TypeText 'Plans' 60 200; Key 0x27 1300; Still $h 'stack.png'; Key 0x25 600
# 3. split screen: the new pane springs in; open Harbor Clinic there
Key @(0x11, 0x10, 0xDC) 1300
Key 0x08 900; TypeText 'Harb' 70 200; Key 0x0D 1300; Still $h 'split.png'
# 4. back to the left pane, copy the big zip to the other pane: a file hops in the status bar
Key 0x09 500; TypeText 'Site s' 60 300; Key 0x74 2400; Still $h 'transfer.png'
# 5. the command palette
Key @(0x11, 0x10, 0x50) 600; TypeText 'zip' 160 700; Still $h 'palette.png'; Key 0x28 300; Key 0x28 500; Key 0x1B 600
# 6. right-click menu unfolds, the highlight glides
TypeText 'Quant' 60 300; Key @(0x10, 0x79) 900; Key 0x28 250; Key 0x28 250; Key 0x28 500; Still $h 'menu.png'; Key 0x1B 500
# 7. delete: the row dusts away
TypeText 'Old n' 60 400; Key 0x2E 1300
# 8. the tour: spotlight glides from part to part
Key @(0x11, 0x10, 0x50) 500; TypeText 'tour' 120 500; Key 0x0D 1500; Still $h 'tour1.png'
Key 0x27 1700; Still $h 'tour2.png'; Key 0x27 1600; Key 0x1B 900

$rec.WaitForExit(20000) | Out-Null
if (-not $rec.HasExited) { $rec | Stop-Process -Force }
Still $h 'end.png'
Get-Process -Name Strata -ErrorAction SilentlyContinue | Stop-Process -Force
if (Test-Path "$root\data\strata.log") { Copy-Item "$root\data\strata.log" $Out; Get-Content "$root\data\strata.log" -Tail 30 }
if (-not (Test-Path $mp4)) { throw 'no recording was made' }
Write-Host ("Recorded {0:N1} MB" -f ((Get-Item $mp4).Length / 1MB))
