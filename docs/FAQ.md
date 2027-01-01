# FAQ

Read this before opening an issue: questions it already answers are closed. Known problems are listed at the end and
in the [Road to 1.0](ROADMAP.md).

## Game files

**Which version of the game do I need?**
Metroid Dread **2.1.0**, the last update. Other versions are refused by setup ([#51] tracks 1.0.0 support).

**Setup says it can't find the ExeFS, or that a RomFS on its own is not enough.**
The game is made of two parts and setup needs both, dumped from your own Switch with the 2.1.0 update applied:
- the **ExeFS**: the game code, files `main`, `main.npdm`, `rtld`, `sdk`, `subsdk0`...
- the **RomFS**: the game data, folders `system`, `packs`, ...

Choose the folder that holds both; they can be a few folders down. If the base game and the update are separate dumps,
choose the update as the update folder. This project doesn't explain how to dump a game.

**Can RecompLauncher set the game up?**
Yes. Its Easy Setup asks for the same folder (ExeFS and RomFS, version 2.1.0), and for the update folder if yours is
separate, then runs the setup by itself. XCI and NSP files don't work there either: extract them first. After setup,
starting the game from the launcher skips the Play screen; start `Metroid Dread.exe` yourself to see it.

**Setup says some RomFS files don't match.**
Every file is checked against the 2.1.0 list. A mismatch means a different version, a dump without the update merged,
or a damaged file: dump again.

**The game says it can't read some game files, or closes at start.**
Windows can't read files in `Metroid Dread_data\romfs`, often after the folder was moved or copied by another program
([#86]). Check that your account can read the folder (Properties > Security), or copy your RomFS there again, then
use **Advanced > Check game files and rebuild** on the Play screen.

**How long does setup take, and how much space does it need?**
A few minutes with the bundled Clang compiler (longer on older CPUs), and about 7 GB. It runs once; updates only
recompile what changed.

**My antivirus stops setup / the compiler.**
Setup runs a bundled compiler (Clang) on your PC. If Windows or an antivirus blocks it, setup says so. Allow the game
folder and try again: missing or damaged compiler files are downloaded again by themselves. Without internet, extract the
release's zip over the game folder; saves and settings stay.

## Performance and graphics

**OpenGL or Native Vulkan?**
**AUTO-SET** on the Play screen picks for your PC. Native Vulkan is the default on AMD cards; OpenGL is the default
elsewhere. Both are complete renderers; if one misbehaves on your PC, try the other.

**The game crashes on my AMD Radeon card.**
AMD's OpenGL driver crashes for some players (`atio6axx.dll` in the log; [#12], [#39], [#49]). Use **Native Vulkan**,
which AMD cards start on by default since 0.5.10. If Native Vulkan crashes too, use **REPORT** on the Play screen: it opens a
form on GitHub, and the zip goes in there.

**My laptop has a GeForce, but the log names a Radeon or Intel graphics.**
In 0.7.0 and earlier OpenGL ran on the graphics chip that drives the screen, which on many laptops isn't the GeForce
([#155]). Pick **Native Vulkan** (Play screen, Graphics > Renderer): it uses the faster card. 0.8.0 and later ask for the
GeForce by themselves.

**Can it run above 60 FPS?**
Yes: 30, 40, 60, 90, 120, 144, 165, 240 or unlimited, with cutscenes and loading screens at your limit. The game uses real frame
times, so gameplay speed doesn't change; slow motion and quick-time events are right at any limit since 0.7.0.
**F4** switches between 60 and your limit.

**The sound runs ahead of the picture in a cutscene.**
Fixed in 0.8.0 ([#81]): update from the Play screen.

**Short stutters the first time I see an effect.**
Native Vulkan builds each graphics pipeline the first time it's needed. A built-in list prepares most of them before
you play; the rest are saved and reused. On OpenGL keep **Build all shaders before playing** on (default).

**Which anti-aliasing should I use?**
- **TAA:** steadiest edges; works on every GPU. Costs little at 1x on the Steam Deck since 0.8.0.
- **NVIDIA DLAA:** best on RTX cards (downloaded from NVIDIA when you press GET). It costs GPU time that grows with the
  internal resolution: at 3x and 21:9 that is a 5040x2160 picture for NVIDIA's network every frame. See [DLSS.md](../DLSS.md).
- **FXAA:** cheapest; not needed above 1x resolution.

**Is the game sharp enough? It looks soft.**
Raise **Resolution** and turn on **Sharpening** (Graphics).

**Ultrawide?**
16:10, 21:9 and 32:9 are supported (Display > Picture shape). The wider shapes show more to the sides (Hor+), but
some rooms end at the edge of the screen, where the extra width is black ([#19]).

**HDR?**
Experimental: OpenGL and Native Vulkan on Windows, Native Vulkan on Linux (SDL/Wayland). Turn on HDR in your
display settings first (Windows "Use HDR", or the Wayland compositor's HDR option); without it the picture stays
SDR. While playing, adjust it in the in-game menu under Graphics > Adjust HDR.

## Controls

**My controller doesn't work.**
Any controller SDL3 knows works (Xbox, Switch 2 over USB, Switch Pro, Joy-Con, DualShock 4, DualSense, 8BitDo and more). Check
**Controls** on the Play screen: pick player 1 there and try the buttons in the live tester.

**My DualSense doesn't rumble, or not in HD.**
HD rumble over USB plays through the controller's own sound device: in Windows' sound settings it must be enabled, not muted, turned
up, and set to 4 channels (Quadraphonic). Through Steam Input, or when HD rumble can't play, the controller gets the normal rumble.
`Metroid Dread.log` says which one each controller gets and why (`input: rumble on ...`). Rumble stops while the game is in the
background.

**Can I change the keys? Can I aim with the mouse?**
Yes to both. On the Play screen open **Controls > Keyboard and mouse settings**: press **SET** next to an action, then a key or a mouse
button. To aim, hold the **right mouse button** and move the mouse; the left button shoots and the middle one arms missiles. Without a
button held the mouse does nothing in the game, and its cursor is hidden. Sensitivity and a toggle for touchpads are in the same place
and in the in-game menu (**F1**) under **Controls**. Space jumps; in the game's menus it confirms and Z goes back.

**The game doesn't react to my mouse.**
Hold the right mouse button while you move it (see above) and check that **Mouse free aim** is on. If it still does nothing, send the log
(`Metroid Dread.log`): it lists the mice Windows has and says whether their movement reached the setup screen and the game.

**How do I quit the game without Alt+F4?**
Open the in-game menu (**F1**, **Esc**, or **Home / Guide** on a controller) and press **QUIT GAME** twice. See
[In-game menu](../README.md#in-game-menu).

**Xbox or PlayStation button prompts?**
**Controls > Button icons:** Automatic matches your controller, or pick one. The icon packs are community mods,
downloaded from GameBanana when you choose them.

## Saves, mods and cheats

**Where are my saves?**
- Windows: `Metroid Dread_data\save` next to `Metroid Dread.exe`
- Linux / Steam Deck: `~/.local/share/MetroidDreadRecomp/Metroid Dread_data/save` (or `Metroid Dread_data/save` in the
  folder the game was moved to: Play screen, Folders)

The game backs them up by itself when it starts, after a save while you play and when it ends, if they changed (Play
screen, **SAVES**; the last 10 are kept). To back up by hand, press **BACK UP** there, or close the game and copy the
whole folder.

**How do I go back to an older save?**
Play screen, **SAVES > Restore a backup**. Each backup shows its date and the area and play time of each save file. It
replaces all three save files and the saves of every Randovania seed together; the saves you have now are backed up
first, so you can go back the same way. The backups are in `%APPDATA%\MetroidDreadRecomp\save-backups` (Windows) or
`~/.local/share/MetroidDreadRecomp/save-backups` (Linux), outside the game's folder.

**Mods and texture packs?**
**Mods & Texture Packs** on the Play screen imports a zip or a folder (Atmosphere / LayeredFS layout), and sets order
and on/off. RomFS mods work. Mods made for this port's plugin API do too ([Code mods](CODE-MODS.md)). General ExeFS (code) mods do not; the supported Randovania patches have a specific
recompiled implementation.

**Randovania randomizers?**
Step-by-step guide: [Randovania seeds](RANDOVANIA.md). In Randovania's **Export Game**: Input Path = the game's RomFS
(**Mods & Texture Packs > Randovania > COPY** puts it on the clipboard), target Ryujinx or Atmosphère, the **Custom
Path** tab and a new, empty folder. Then add that folder (or a zip of it) under **Mods & Texture Packs > Randovania >
Add a seed**. Metroid Dread 2.1.0 seeds only. PLAY rebuilds the game code once after an update when needed. Pick the seed under **Mods & Texture Packs > Randovania** before starting, or in the in-game menu
(**Gameplay > Randovania**), which restarts the game to switch. One seed runs at a time, and each seed has its own save
files (`save/randovania/<seed>`), apart from the normal game's.

The importer checks the supported executable patches and keeps them with the mod. The runtime enables the Corpius,
Aeion-message, controller-input and door-capacity changes together with the version marker. Disabling the mod
restores the normal behavior on the next launch. Remove an older RomFS-only import from the Mods list before
importing that seed again.

Export Game's output (loose files listed in `replacements.json`) and the command-line PKG export both work.
The auto-tracker and multiworld connection works since 0.8.0
([how to](RANDOVANIA.md#auto-tracker-and-multiworld)). An unrecognized
executable patch or an incomplete export is rejected instead of being partly installed.

**Cheats?**
The **Cheats** page has built-in cheats (infinite energy and ammo, E.M.M.I. counter, moon jump) and takes Atmosphere
cheat files. Cheats that change values work; cheats that patch game code mostly can't, because the code is
recompiled: the page shows which ones won't have an effect.

**amiibo?**
Put your amiibo dumps (`.bin`) in `Metroid Dread_data\amiibo\`, pick amiibo in the game's options, then
**F1 > Gameplay > AMIIBO > SCAN**.

**Portuguese?**
Metroid Dread has no Portuguese of its own. The Brazilian Portuguese fan translation by JumpmanClub Brasil can be
added under **Display > Language**.

**Arabic?**
Metroid Dread has no Arabic of its own. The Arabic fan translation by Hesham can be added under **Display > Language**:
choose Arabic, download it there and add the .zip. It is not part of this program, and it applies only while Arabic is
chosen.

## Steam Deck and Linux

**How do I install it on the Steam Deck?**
In Desktop Mode, download `Metroid_Dread-x86_64.AppImage`, make it executable (right-click > Properties > Allow
executing) and run it. Then use **Add to Steam** on the Play screen to play from Game Mode.

**Recommended Deck settings?**
AUTO-SET picks them. Since 0.8.0, TAA and ambient occlusion
cost almost nothing on the Deck at 1x resolution; above 1x, keep them off.
The same goes for bounced light (SSGI, since 0.8.1): 60 FPS at 1x, about 50 at 1.85x. Reflections on rough
surfaces (since 0.8.1) on High: 60 FPS at 1x; at 1.85x it falls below 60 at times, more often on Native Vulkan than on
OpenGL.

**Native Vulkan on Linux?**
Needs Linux 6.7 or later; OpenGL is used otherwise.

**The window behaves oddly, or Steam's overlay doesn't show, on a Wayland desktop?**
The game's window is a native Wayland one there. Start the game with `SDL_VIDEO_DRIVER=x11` for a window on X11 (Steam's
overlay needs that), or with `SWR_NO_SDL_WINDOW=1` for the window of 0.8.0 and earlier. In Steam, put
`SDL_VIDEO_DRIVER=x11 %command%` into the game's launch options. Game Mode on the Steam Deck uses X11 already.

## Reporting a bug

Use the latest release. Press **REPORT** on the Play screen: it zips your logs, settings and system info (no saves,
no game files) and opens a prefilled issue. Drag the zip into the issue. For a crash in a specific place, attach a
zipped copy of your `save` folder too.

**My issue was closed right away.**
To stop spam, GitHub accounts younger than 7 days can't open issues or comment here: the issue is closed and locked
automatically, and comments are removed. Open a new one once your account is 7 days old.

The log is `Metroid Dread.log` next to the game (Linux: in `~/.local/share/MetroidDreadRecomp`); the run before is
kept as `Metroid Dread.previous.log`, and the last run that crashed as `Metroid Dread.crash.log`.

## Known issues

- AMD OpenGL driver crash: use Native Vulkan ([#12], [#39], [#49]).
- RX 9000 cards can lose the GPU on Native Vulkan with FSR 3 or Ray-traced AO on ([#165], [#170]): 0.8.1 avoids a
  possible cause, not confirmed on such a card. In 0.8.0, turn both off.
- Flash Shift showed a black block on some Intel UHD and GT 1030 GPUs with OpenGL ([#46]): fixed in 0.8.0, checked on
  Intel graphics but not on a GT 1030.
- At 21:9 and 32:9 some rooms end before the edge of the screen ([#19]).

[#12]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/12
[#19]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/19
[#155]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/155
[#39]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/39
[#46]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/46
[#49]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/49
[#51]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/51
[#68]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/68
[#81]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/81
[#86]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/86
[#165]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/165
[#170]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/170
