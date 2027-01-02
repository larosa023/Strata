# Strata

A fast, modern, keyboard-first File Explorer replacement for Windows.
Part of the larosa023 suite of lightweight Windows apps (Foyer, Faderly, Ember, Tonely, Mantel, Marq, Lumora…).

![Strata on Windows: opening folders, a version stack, split screen, copying to another pane, the command palette, the right-click menu and the tour](docs/preview.gif)

*Recorded from Strata 0.6.0 on a Windows machine with sample folders ([video version](docs/preview.mp4)).*

**Status: v0.8.0.** Strata has:
- **split screen** with up to four folders in one window (drag a tab onto a pane to split), F5/F6, a transfer queue with undo, and batch rename
- whole-PC search with filters and saved searches, with a **live index** (new, renamed and deleted files show up right away), and **search inside files** (PDFs, Word, Excel, PowerPoint) that says which page matched
- a **photo view** (Ctrl+Shift+I): big square photos, newest first, under a heading for each month they were taken
- **network drives and locations** in the sidebar, with whether each is online (an offline NAS never slows Strata down)
- **find a tab** across every Strata window, new windows from any folder, and a **hover preview**
- an **eject button** for USB drives and **drive health** warnings (temperature and wear in the tooltip)
- **image tools**: shrink photos for email, resize, convert HEIC to JPG
- folder sizes and a **Space treemap**, color tags, and **version stacking** for `rev1/rev2/rev3` files
- **What changed since my last visit**, a **quick look carousel**, **Jump to folder**, a **focus filter**, and **locked and colored tabs**
- **folder compare** between two panes that copies the differences across, **make zip / extract all**, a **duplicate finder**, and **open terminal here** plus your own right-click actions
- a preview panel with Git status, and archive browsing
- a **command palette** (Ctrl+Shift+P) that runs any action by name, and a short **first-run tour**
- themed dialogs, smooth animations (panes that spring open, rows that slide in, menus that unfold, files that dust away), and transfer-finished chimes and notifications
- a **launch check**: every release is opened on a real Windows machine first and held back if it doesn't start or its features don't work
- a built-in updater, installer or portable mode, and an optional default file manager mode

---

## Run it

1. Download `Strata.exe` from [Releases](https://github.com/larosa023/Strata/releases) and double-click it.
   It runs from anywhere. To install it properly, open **Settings → About → Install**. That copies it to
   `%LOCALAPPDATA%\Programs\Strata`, adds a Start menu entry, and lists it in Apps for uninstalling (no admin rights needed).
2. File Explorer is untouched unless you turn on **Settings → General → Use Strata as the default file manager**.

Windows may show a SmartScreen warning the first time because the exe isn't code-signed yet:
**More info → Run anyway**.

**Updates:** Strata checks GitHub Releases. When an update is ready, a pill appears in the title bar; click it to see
what's new and install. Downloads are verified with SHA-256. If the new version doesn't start, Strata rolls back
automatically. It never updates during a transfer or while a full-screen game is running. Choose Stable or Beta in
**Settings → Updates**.

**Portable mode:** use **Settings → About → Portable mode**, or create an empty file named `portable` next to `Strata.exe`.
Settings then go in a `data` folder beside it.

**Safe fallback:** if Strata is the default file manager and crashes or stops responding, folders open in File Explorer.
After 3 crashes in 10 minutes, Strata turns the default off by itself. To undo it by hand, run `Strata.exe --restore-explorer`.

Command line: `Strata.exe "D:\Projects"` opens a folder in a new tab · `--tray` starts in the tray · `--quit` · `--uninstall`.

## Using Strata

| | |
|---|---|
| **Panes** | **Tab** / Shift+Tab move between panes · **F5** copy / **F6** move the selection to the next pane · Ctrl+\\ split / single · Ctrl+Shift+G grid · **Ctrl+Shift+S Space view** · Ctrl+P preview panel · Ctrl+B sidebar |
| **Split screen** | Up to four folders in one window: side by side, stacked, three across, one big with two stacked, or 2 × 2 (View ▾ → **Split screen**). **Drag a tab onto a pane's edge** to split it there, or onto its middle to open it in that pane. Each pane has a header with its folder and an **×** to close it (middle-click works too), and the tab lists every folder in the split. **Ctrl+Shift+\\** splits the pane you're in, **Ctrl+Shift+W** closes it, drag a divider to resize (double-click to even it out). Layout and folders are remembered |
| **Command palette** | **Ctrl+Shift+P** opens one box for every action: type part of what you want ("split", "zip", "hidden", "theme") and press Enter. Each row shows the action's shortcut, so it doubles as a list of keys. It's also in the ⋯ menu |
| **Find a tab** | **Ctrl+Shift+O** lists the tabs of every Strata window you have open. Type part of a folder name or path and press Enter to go there, even in another window |
| **Windows** | **Ctrl+N** opens a new window on the current folder. Right-click a folder, pin or drive → **Open in new window**; right-click a tab → **Move to new window** |
| **Jump** | **Ctrl+G** opens a fuzzy search over the folders you use, most frequent and recent first. Type "smi bid" for `D:\Bids\2026\Smith Library`. Enter goes there, Ctrl+Enter opens a new tab, Shift+Enter uses the other pane |
| **Quick look** | **Space** opens a big preview; **← →** flip through the folder; Enter opens the file; Space or Esc closes |
| **Focus** | **Ctrl+Shift+F** shows only PDFs, drawings, Office files, images, recent changes, a tag, or the same type as the selection. The filter stays while you browse; Esc or the chip's ✕ shows everything again |
| **What changed** | **Ctrl+Shift+H** lists every file in this folder and its subfolders changed since your last visit, today, this week, this month, or since a date |
| **Versions** | `Plans_rev1/rev2/rev3.pdf`, `(2)`, `- Copy` and dated copies stack under the newest. Click "3 versions", or press → / ←, to expand or collapse |
| **Tabs** | Ctrl+T new (the folder you're in, or your start page: Settings → General) · Ctrl+W close · Ctrl+Shift+T reopen closed · Ctrl+Tab / Ctrl+1…9 · drag to reorder · **drag a tab out of the window to open it in its own window** (or onto another Strata window to move it there), or onto a pane to split · right-click → **Lock tab to this folder** or **Tab color** |
| **Navigate** | Enter or double-click opens (zips open like folders) · Backspace or Alt+↑ goes up · Alt+← / Alt+→ · Ctrl+L types a path · type a name to jump to it |
| **Search** | Ctrl+K. In a folder, typing filters and **Enter** searches subfolders. On This PC it searches every drive: through [Everything](https://www.voidtools.com/) if it's running, otherwise through Strata's own index (**Settings → Search → Strata's own index**). The index keeps up live: a file you save, rename, move or delete shows up in search (or goes away) within a moment. It catches up on what changed while Strata was closed when it starts, and reads everything again once a day as a safety net. USB and network drives are read again every few hours instead. Right-click → **Save search** for a smart folder |
| **Photo view** | **Ctrl+Shift+I**, the last button of the view switch, or View ▾ → **Photos**. Pictures and videos as big squares, newest first, under a heading for each month they were taken (the date the camera wrote; the file's date when there isn't one). Folders come first, other files last. Hover a photo for its name and the day it was taken. The **− +** buttons in the header, or **Ctrl + mouse wheel**, change the size. Each folder remembers it |
| **Network** | The sidebar's **Network** section lists your mapped network drives and the network locations you added in File Explorer, each with a green (online) or red (offline) dot and its free space. A mapped drive that isn't connected shows **Not connected**: click it to connect. Strata checks each one on the side with a time limit, so a NAS that's switched off never holds up the sidebar, This PC or start-up. Right-click → **Check again** |
| **Search inside files** | **Ctrl+Shift+K** (or right-click a folder → Analyze → **Search inside files here**) finds words *inside* PDFs, Word, Excel, PowerPoint, OpenDocument and text files in this folder and its subfolders. The Location column says where: *Page 3*, *Slides 2, 5*, *Budget, row 14*, *Line 80*, with the text around the match. Type `content:"retaining wall"` in the search box to do the same, and mix it with other filters (`content:rebar type:pdf modified:30d`). Password-protected and scanned PDFs have no text to read |
| **Hover preview** | Rest the mouse on a file for a moment to see a picture of it with its size, type and date. Turn it off in Settings → Layout |
| **Files** | F2 rename (with several selected: **batch rename** with live preview) · Del → Recycle Bin · Shift+Del delete · Ctrl+C/X/V · **Ctrl+Z undo** · Ctrl+Shift+N new folder · Ctrl+Shift+C copy path · Alt+Enter properties · drag and drop anywhere |
| **Compare** | With the window split, **Ctrl+Shift+D** compares the first two panes and marks every item as *only here*, *newer*, *older* or *different* (same-date files are quietly greyed). Tools ▾ → **Copy new and newer to the other side** brings the other folder up to date, through the transfer queue; the older copies it replaces go to the Recycle Bin, so **Ctrl+Z** undoes all of it. Turn on **Compare contents too** to check same-size files byte by byte, and **Show only differences** to hide the rest |
| **Zips** | **Ctrl+Shift+A** puts the selection in a new zip. **Ctrl+Shift+X** (or right-click → Extract all) unpacks .zip, .7z, .rar, .tar, .gz and more into a folder named after the archive, or into the other pane. Both run in the transfer queue and can be undone |
| **Duplicates** | **Ctrl+Shift+U** finds identical files in the current folder or drive and its subfolders (same size, then the same SHA-256), biggest savings first. Tools ▾ → **Select extra copies** keeps the newest (or oldest) of each set; **Del** sends the rest to the Recycle Bin |
| **Terminal & actions** | **Ctrl+`** opens Windows Terminal, PowerShell or Command Prompt in the current folder (Ctrl+Shift+` as administrator). Add your own actions in Settings → Tools, such as *Open in VS Code*; they show on right-click menus and Tools ▾, and **Ctrl+Alt+1…9** run them |
| **Transfers** | Ctrl+J opens the queue (pause, resume, skip, cancel, speed and ETA). Long transfers end with a soft chime and an "Open folder" card |
| **Tags** | Right-click → Tag. Click a tag in the sidebar to see everything with it |
| **Images** | Select photos, right-click → **Images**: **Shrink for email** (1280 px JPG), resize to 1920 or 2560 px, half size, a custom size, **Convert to JPG** (HEIC, PNG, WebP…) or to PNG. Photos are turned upright, the new copies go in a subfolder, and the originals aren't touched. HEIC needs the free *HEIF Image Extensions* from the Microsoft Store |
| **Drives** | USB drives have an **eject button** in the sidebar. If something is still using the drive, Strata says so (and names the program when Windows does). A yellow or red dot on a drive means it reports a problem; hover it for the model, temperature and how worn it is, or right-click → **Drive health** |
| **Command bar** | New ▾ · Cut · Copy · Paste · Rename · Delete · Sort ▾ · View ▾ · Filter ▾ · Changed ▾ · Tools ▾ · Undo · Select all · Properties, under the toolbar like File Explorer (hide it from View ▾) |
| **Sidebar** | Drag pins, drives, tags, saved searches or whole section headers to rearrange them. Click a header to collapse it |
| **Help** | The first time Strata opens, a five-step tour walks through split screen, search, pins and tags, and the main keys. ⋯ → **Help → Take the tour** (or Settings → About) shows it again |
| **Settings** | Ctrl+, opens General, Layout (including animations and version stacking), Themes, Search, Tags, File operations (including sounds and notifications), Tools (terminal, your own actions, compare), Updates and About |

### Search filters

```
invoice type:pdf size:>2mb modified:30d
*.dwg folder:Projects
tag:urgent
report modified:2026-03
```

`type:` and `ext:` take extensions (`type:jpg,png`).
`size:` works with `<`/`>` and kb, mb or gb. `modified:` takes `today`, `7d`, `2026` or `2026-03`.
`tag:` takes a tag name. `folder:` and `file:` limit results to folders or files.
`content:` (or `inside:`) looks for words inside documents: `content:"change order" type:pdf`.

Strata remembers your tabs and window between runs, and each folder's view, sort and columns.

### Themes

Settings → Themes offers presets (Dark, Light, Midnight, Glass, Ember, Ocean, Follow Windows) and a **Custom** theme
built on any preset with your own colors. You can also set the accent, the Mica or Acrylic backdrop, the font, the
size, the corner radius and the density, with a live preview. **Export** saves a theme file that
Foyer can import, and **Import** reads Strata theme files or Foyer's `config.json`.

---

## Why this tech stack

Strata is **C++17 + Win32 + Direct2D/DirectWrite**, the same stack as Foyer, cross-compiled with Zig.

- **Speed:** a single ~0.5 MB native exe with no runtime. Starts in milliseconds and idles at ~0% CPU.
  The file list is custom-drawn and virtualized (only visible rows are drawn), so a folder with 100,000
  files scrolls as smoothly as one with 10.
- **Shell integration:** the real Windows APIs are called directly — `IContextMenu` for the right-click
  menu (including Send to, Open with, 7-Zip and other extensions, drawn in Strata's theme under More options), `IFileOperation` for copy/move/delete
  (Recycle Bin, conflict dialogs, Windows undo), the system image list for icons, and the OLE clipboard
  so cut/copy/paste interoperates with File Explorer. Thumbnails and drag-and-drop use the same COM APIs.
- **Matches the suite:** Foyer's theme engine (`gfx.cpp`), JSON settings, logging, and portable-mode
  conventions are shared, so theme files and the updater can be shared too.

Trade-offs considered:

| Option | Why not |
|---|---|
| C# + WinUI 3 / WPF | Nicer XAML tooling, but needs the .NET / Windows App SDK runtime, starts slower, uses 80–150 MB RAM, and shell COM interop is clunkier. |
| Electron / Tauri | Web UI is easy to theme but can't host the native context menu or shell drag-and-drop cleanly, and Electron is heavy. |
| Rust + windows-rs | Comparable speed, but no code sharing with Foyer and slower iteration on COM-heavy shell code. |

The cost of native C++ is that every control is hand-drawn — which is also what gives the suite its look.

## Project structure

```
src/
  main.cpp          entry point, single instance, command line, crash fallback to Explorer
  window.cpp/.h     main window: title bar + tabs, toolbar, panes, sidebar, preview panel, status bar, input
  fs.cpp/.h         background folder listing, archives, drives, folder watching, path helpers
  shell.cpp/.h      icons, Windows context menu (+ cleanup), IFileOperation, clipboard, launching
  queue.cpp/.h      transfer queue: CopyFileEx engine, pause/skip/cancel, verify, speed/ETA, zip and extract jobs
  compare.cpp/.h    folder compare for dual pane, and planning "copy new and newer"
  dupes.cpp/.h      duplicate finder (size, then SHA-256 of the start, then of the whole file)
  actions.cpp/.h    open terminal here and the user's own actions
  batch.cpp/.h      batch rename with live preview
  menu.cpp/.h       themed popup menus (Strata's own menus; the Windows file menu stays native)
  dialogs.cpp/.h    themed dialogs (conflicts, confirmations, prompts) + theming for classic dialogs
  visits.cpp/.h     folder visit history: Jump to folder and "since my last visit"
  versions.cpp/.h   version stacking (rev1 / rev2 / Rev B / dated copies)
  treemap.cpp/.h    squarified treemap layout for the Space view
  sizes.cpp/.h      background folder sizes (pauses when busy or gaming)
  tags.cpp/.h       color tags on files and folders
  dragdrop.cpp/.h   OLE drag and drop
  preview.cpp/.h    preview panel: images, text, preview handlers, thumbnails, Git status
  search.cpp/.h     search: Everything IPC, Strata's index, or a background scan
  contentsearch.cpp search inside files: walks the folders, reads documents in parallel, caches the text
  doctext.cpp/.h    text out of PDFs (own parser and inflate), docx/xlsx/pptx, OpenDocument and text files
  imagetools.*      batch resize and convert images (WIC, EXIF orientation)
  storage.cpp/.h    safely removing drives, drive health (NVMe health log, Windows' own verdict)
  selfcheck.cpp     Strata.exe --self-check: the release workflow's test run on tests/fixtures
  query.cpp/.h      search filter syntax
  index.cpp/.h      Strata's own whole-PC file index
  settings.cpp/.h   settings window
  system.cpp/.h     install/uninstall, portable, start with Windows, tray, default file manager + crash guard
  updater.cpp/.h    GitHub Releases updater (shared with Foyer)
  autoupdate.*      Strata's updater glue (defers during transfers/games)
  textinput.*       self-drawn text field
  gfx.cpp/.h        Direct2D/DirectWrite helpers + themes (shared with Foyer)
  config.cpp/.h     settings, pins, tags, saved searches, folder views, backup, theme files
  json.h, log.cpp   shared with Foyer
tests/              document reader test (runs on any OS) and the test files it reads
scripts/            Windows launch check, feature check, speed check, README clip
res/                icon, manifest, version resource
.github/workflows   build + automatic GitHub Release when STRATA_VERSION changes
```

## Roadmap

- [x] **Phase 1** — window, tabs, toolbar, path bar, sidebar, sortable columns, file operations
- [x] **Phase 2** — dual pane, keyboard map, transfer queue, undo, folder sizes, drag and drop, batch rename
- [x] **Phase 3** — whole-PC search (own index or Everything) with filters and saved searches, preview panel, color tags
- [x] **Phase 4** — settings window, themes and theme files shared with Foyer, layout options, right-click menu cleanup
- [x] **Phase 5** — built-in updater, installer and portable mode, default file manager with safe fallback, backup/restore
- [x] **Phase 6** — archive browsing, Git status, high contrast and text scaling, grid view
- [x] **0.3** — version stacking, what changed since, Space view, quick look carousel, Jump to folder, focus filter, locked and colored tabs, animations, themed dialogs, transfer notifications
- [x] **0.4** — folder compare with copy differences, make zip and extract all, duplicate finder, open terminal here and custom actions
- [x] **0.5** — split screen with up to four panes, a shorter themed right-click menu, pane headers
- [x] **0.6** — command palette, first-run tour, animations from the animation hub, a Windows launch check before every release
- [x] **0.7** — search inside files with page numbers, find a tab across windows, new windows, hover preview, eject and drive health, image tools
- [x] **0.8** — a live whole-PC index, network drives and locations in the sidebar, photo view
- [ ] Next: screen-reader (UI Automation) support

## Build

On Linux/macOS: `pip install ziglang && ./build.sh` → `dist/Strata.exe`.
On Windows with Visual Studio 2022: `cmake -S . -B build -A x64 && cmake --build build --config Release`.

Every push to `main` builds the exe in GitHub Actions; bumping `STRATA_VERSION` in `src/common.h`
publishes a release (versions with a `-`, like `0.2.0-beta.1`, are published as pre-releases).
Before anything is published, a **launch check** (`scripts/launch-check.ps1`) runs the new `Strata.exe` on GitHub's
Windows machine: its window has to open, draw, take a few keys and keep answering with no error box, or the release
is skipped. Its screenshots are saved with the run. The README clip is recorded the same way by
`scripts/record-preview.ps1` (run the Build workflow by hand with *record_preview* ticked).

Logs: `%APPDATA%\Strata\strata.log` (⋯ menu → Open settings & log folder).
