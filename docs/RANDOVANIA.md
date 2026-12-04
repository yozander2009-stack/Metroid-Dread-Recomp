# Randovania seeds

Play a [Randovania](https://randovania.github.io/) randomizer seed for Metroid Dread on the PC version. The game
patches come from [Open Dread Rando](https://github.com/randovania/open-dread-rando), Randovania's Metroid Dread
patcher.

Tested with Randovania 12.1.0 (Open Dread Rando 2.21.0) and Metroid Dread PC 0.6.1 on Windows. Single-player seeds
only.

## What you need

- Metroid Dread PC **0.6.0 or newer**, already set up with your own 2.1.0 copy.
- Randovania from its [releases page](https://github.com/randovania/randovania/releases): the Windows `.zip` or the
  Linux `.tar.gz`. Unpack it anywhere.
- Your game's RomFS folder. The PC version keeps a copy:
  - Windows: `Metroid Dread_data\romfs` next to `Metroid Dread.exe`
  - Linux / Steam Deck: `~/.local/share/MetroidDreadRecomp/Metroid Dread_data/romfs`

Randovania only reads this folder; it writes the seed somewhere else.

## Why not the Export Game button

Randovania's **Export Game** button always makes a seed for the Exlaunch loader (`exefs/subsdk9` and
`romfs/replacements.json`). The PC version can't load that and refuses it on import. Use Randovania's command line
for the export instead (steps 3 and 4). It makes a complete-package (PKG) seed, which the PC version supports.

## Steps

1. **Make a seed.** Start Randovania, pick Metroid Dread, choose a preset and generate a game.
2. **Save it.** In the game window, click **Save Spoiler** (or **Save to file**) and save the `.rdvgame` file, for
   example `C:\Rando\MySeed.rdvgame`.
3. **Make the patch data.** Open a terminal in Randovania's folder (Windows: the folder with `randovania.exe`;
   Steam Deck: Desktop Mode, Konsole) and run:

   Windows:
   ```bat
   randovania.exe layout patcher-data --layout-file C:\Rando\MySeed.rdvgame --output C:\Rando\patcher.json
   ```
   Linux / Steam Deck:
   ```bash
   ./randovania layout patcher-data --layout-file ~/Rando/MySeed.rdvgame --output ~/Rando/patcher.json
   ```
4. **Export the seed.** Use a new, empty folder as the output and give it the name the seed should have in the game
   (here `Dread-MySeed`). Leave out `--use-exlaunch`.

   Windows:
   ```bat
   randovania.exe layout export-game --patcher-data C:\Rando\patcher.json dread --input-path "C:\Games\Metroid Dread\Metroid Dread_data\romfs" --output-path C:\Rando\Dread-MySeed --target-platform atmosphere
   ```
   Linux / Steam Deck:
   ```bash
   ./randovania layout export-game --patcher-data ~/Rando/patcher.json dread --input-path ~/.local/share/MetroidDreadRecomp/"Metroid Dread_data"/romfs --output-path ~/Rando/Dread-MySeed --target-platform atmosphere
   ```
   It takes about a minute and ends with `Done`. The folder now holds `contents/010093801237c000/romfs` (about
   2 GB) and `exefs_patches/DreadRandovania` with two `.ips` files (`646761F6….ips` is the 2.1.0 one).
5. **Import it.** Start Metroid Dread PC. On the Play screen open **Mods & Texture Packs** > **ADD** > **Add a
   folder** > **CHOOSE** and pick the `Dread-MySeed` folder (a `.zip` of that folder works too, with **Add a .zip**).
   On Linux the folder picker needs `zenity` or `kdialog` (SteamOS has `kdialog`).
6. **Pick the seed.** The new **RANDOVANIA** section shows **Seed: Dread-MySeed**. It is turned on right after the
   import.
7. **Play.** Press **PLAY** and start a new file. The seed starts where Randovania says, with its starting items.

The seed has its own saves in `Metroid Dread_data/save/randovania/Dread-MySeed`. Normal saves are not touched.

## Back to the normal game

- **Mods & Texture Packs** > **RANDOVANIA** > **Seed: Off**, then PLAY. Or in the game: in-game menu (F1 / Home) >
  **Gameplay** > **Randovania**, which restarts the game.
- Your normal saves come back as they were. The seed's saves stay in their own folder for the next time.
- To delete a seed: select it under **INSTALLED** and press **REMOVE** (it goes to the Recycle Bin on Windows).

One seed runs at a time. Import more seeds as more folders and switch between them with **Seed**.

## Troubleshooting

| Message or problem | Fix |
|---|---|
| "Export a single-player Randovania PKG with unique save slots disabled." | The seed was made with the **Export Game** button, or with separate save slots on. Export it again with steps 3 and 4. |
| "Randovania needs the executable patch for Metroid Dread 2.1.0." | The export is incomplete or for 1.0.0 only. Import the whole output folder, with `exefs_patches`. |
| "The Randovania export is missing its romfs folder." | Same: import the whole output folder, not only `exefs_patches`. |
| "Multiple Randovania executable patches found." | One seed per import. Use a new, empty output folder for each export. |
| "A mod with this name already exists." | Remove the old one under **INSTALLED**, or export to a folder with another name. |
| The seed doesn't show under **RANDOVANIA** | Update to 0.6.0 or newer. After an update, PLAY rebuilds the game code once by itself; **Advanced** > **Check game files and rebuild** does it by hand. |
| Export fails reading the RomFS | `--input-path` must be the `romfs` folder itself (it holds `packs` and `system`). Dump and extract your own copy if it is missing. |

Not supported: multiworld, the auto tracker connection, separate save slots, and Exlaunch-only options (debug
logging, skipping item pop-ups). The command-line export uses Randovania's default cosmetic options.

## Credits

Randovania and Open Dread Rando are made by the [Randovania team](https://github.com/randovania) and contributors,
under GPL-3.0. The PC version's Randovania support uses Open Dread Rando's 2.1.0 executable patch definitions; see
[Credits](third-party.md).
