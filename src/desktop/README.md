# Desktop

The windows, the bar, the folders and the programs that come with the system. The pictures of the start are here, too.

**Start reading at** `ui.hpp`, then one page of `apps.cpp`, such as `sounds()`.

| File | What it does |
|---|---|
| `desktop.cpp`, `desktop_pane.inc` | Windows, bar, login, menus; the panel for search, copied texts and notices |
| `desktop_bar.inc` | The dock and the tray |
| `desktop_inside.inc` | Tabs, folders and pictures: the inside of windows |
| `desktop_login.inc` | How the login screen and the first set-up look |
| `desktop_air.inc` | The Wi-Fi panel |
| `desktop_lock.inc` | What login, lock and switching off do |
| `desktop_mouse.inc` | What the buttons of the mouse do |
| `ui.cpp` | Shapes, letters and icons |
| `files.cpp` | Folders: icons, copying, dragging, trash |
| `apps.cpp` | Settings and the task manager |
| `settings.cpp` | The choices of the user as files |
| `code.cpp` | MrHakEditor |
| `reader.cpp` | The window for PDF documents |
| `jukebox.cpp` | The window for music and films |
| `shot.cpp` | Screenshots as PNG |
| `splash.cpp`, `land.cpp` | The boot animation, and the hills in the background |
| `more_letters.cpp` | Fetches those fonts once, if the user agrees |
| `motion.cpp` | Pictures on the move |
| `chime.cpp` | System sounds |
| `console.hpp` | A tab: its text, keys and task |
| `draw.hpp` | Helpers for drawing |

## Good to know

**The task.** `desktop.cpp` runs in its own task: welcome page, login screen, Wi-Fi panel (scanning and joining run in a task called `wifi`), wallpaper, bar, dock, windows, menus and dialogs. `files.cpp` holds the folders: icons, selection, renaming, copy and paste, drag and drop, and the trash (`~/.local/share/Trash`). `ui.cpp` draws the shapes, letters and icons that both use. The picture is put together in memory and only the changed part goes to the screen. File actions run as the normal user, never as root.

**Surfaces.** Panels, the dock, the tray and the heads of windows are made of `frost()`: the wallpaper, blurred once after each change of it, under a layer of colour. The dock and the tray float over a strip of the wallpaper; `dockItem` and `tray` say where everything is. The content of a window is drawn square, and `lowerCorners` gives its lower corners back to what lies behind.

**Icons** are drawn by `drawArt` from circles, lines and rounded squares on a sheet of 256 x 256, once for every size. Those of programs stand on a `tile`.

**Painting never waits:** do not call `cpuRelax` or anything that yields from a drawing function. Each tab is a `Console` (`console.hpp`) with its own text grid, key queue and foreground task, and every task belongs to one. The letters of the desktop are in `font_ui.inc` (`scripts/generate/gen_font.py --ui`).

**Settings.** `apps.cpp` holds it and the task manager. One function describes each page; it runs to draw the page, to find what is under the pointer, and to press it (`Mode`), so there is no list of controls to keep in step.

**The panel.** The panel (`desktop_pane.inc`) is one list with three uses: search, copied texts and notices. `filesFind` in `files.cpp` looks through the names in the home folder and on USB sticks. While a list closes and another opens, `g_keepKeys` holds the keys back so that none reaches a window in between. Screenshots are a copy of the finished picture without the pointer; a task of its own packs it (`shot.cpp`) and saves it as the normal user. Code that draws must not call `interruptRequested()`, because that lets the screen and other tasks draw in the middle: `g_drawing` makes it do nothing while a picture is scaled.

**Movement.** `moving(change)` in `desktop.cpp` runs a change while `ui::paint` only collects what it would draw, then turns the old picture into the new one (`motion.cpp`, only the part that changed, by the clock). `windowMoves` works out from the window before and after whether it opens, closes, goes to the dock or changes its size. Calls inside another one join it. It ends early when a button is pressed, and without memory or a clock interrupt the change is simply shown. The dock and the messages move in `motions()` and stop nobody. The short sounds are made at once by `cueMake` in `chime.cpp` and played by the mixer, so `cuePlay` never waits.

**Windows and tabs.** The first window holds the terminals and the second one the browsers, each with its own tabs (`Console::web` says where a tab belongs). `browser` typed in a terminal opens the browser window.

**MrHakEditor.** `code.cpp` is MrHakEditor. A text is one piece of memory; where its lines start and in what state each begins is kept beside it. `land.cpp` works out the hills behind the desktop, whose lines the boot animation draws too.

**The start.** `splash.cpp` draws the boot animation: the lines of a map (`land.cpp`), the M, the name, and a line that grows with each finished part of the start (`splashStage`).

---
[All folders](../README.md) · [Architecture](../../docs/ARCHITECTURE.md)
