## Strata 0.4.0

- **Compare two folders.** In dual pane, press **Ctrl+Shift+D** (or Tools ▾ → Compare the two panes). Every file and folder is marked *only here*, *newer*, *older* or *different*, and what's the same on both sides fades back. Folders on both sides are checked all the way down.
- **Copy the differences across.** Tools ▾ → **Copy new and newer to the other side** copies what's missing and what's newer, through the transfer queue. Older copies it replaces go to the Recycle Bin first, so **Ctrl+Z** undoes everything. Select items first to copy only those.
- **Compare contents too** (optional) checks same-size files byte by byte, and **Show only differences** hides the rest.
- **Add to zip** (**Ctrl+Shift+A**) puts the selection in a new zip, and **Extract all** (**Ctrl+Shift+X**) unpacks .zip, .7z, .rar, .tar and .gz files into a folder named after the archive, here or in the other pane. Both run in the transfer queue with pause and cancel, and can be undone.
- **Find duplicates** (**Ctrl+Shift+U**) looks through the current folder or drive and lists identical files in sets, biggest savings first. **Select extra copies** keeps the newest (or oldest) of each set, and Delete sends the rest to the Recycle Bin.
- **Open terminal here** (**Ctrl+`**, or Ctrl+Shift+` as administrator) opens Windows Terminal, PowerShell or Command Prompt in the current folder. Pick which one in Settings → Tools.
- **Your own actions.** Add programs and scripts in Settings → Tools (ready-made ones for VS Code, Notepad and PowerShell scripts). They show on right-click menus and under the new **Tools ▾** button, and **Ctrl+Alt+1…9** run them.
