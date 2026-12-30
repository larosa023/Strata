## Strata 0.6.1

A speed and memory update. Nothing looks or works differently; animations and their setting are unchanged.

- **Smoother scrolling and animation:** text that stays the same from one frame to the next (file names, dates, sizes, labels) is no longer laid out again on every frame, and dates are no longer reformatted on every frame. Scrolling through a big folder used about 40% less CPU in testing.
- **Big folders settle faster:** while folder sizes are being worked out, Strata now re-sorts only the panes that are sorted by size and are on screen, instead of every pane in every tab each time a size arrives. Opening a folder with 20,000 files and 400 subfolders used about 60% less CPU over its first 12 seconds.
- **Whole-PC index uses far less memory:** the index no longer keeps a second, lowercase copy of every file name, and gives back the spare room left over from building it. With 1.5 million files indexed, Strata used 39% less memory (275 MB down to 169 MB).
- Fewer checks with Windows while drawing (each drive's type is remembered for a few seconds), and the drive list isn't refreshed every minute while Strata is minimized or in the tray.
- Text kept between frames is handed back a few seconds after Strata stops drawing, so memory at rest stays where it was.

Measured on a GitHub Windows machine next to 0.6.0 (start-up was about the same at under a tenth of a second, and idle CPU stayed at zero). Running the Build workflow by hand with **perf** ticked repeats the comparison.
