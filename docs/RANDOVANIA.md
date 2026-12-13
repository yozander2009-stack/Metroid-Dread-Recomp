# Randovania seeds

Play a [Randovania](https://randovania.github.io/) randomizer seed for Metroid Dread on the PC version. The game
patches come from [Open Dread Rando](https://github.com/randovania/open-dread-rando), Randovania's Metroid Dread
patcher.

Works with Randovania 12.x (Open Dread Rando 2.21). Single-player seeds only.

## What you need

- Metroid Dread PC, already set up with your own 2.1.0 copy, in a version that has this guide's import (see
  [CHANGELOG](../CHANGELOG.md)).
- Randovania from its [releases page](https://github.com/randovania/randovania/releases): the Windows `.zip` or the
  Linux `.tar.gz`. Unpack it anywhere.
- Your game's RomFS folder. The PC version keeps a copy:
  - Windows: `Metroid Dread_data\romfs` next to `Metroid Dread.exe`
  - Linux / Steam Deck: `~/.local/share/MetroidDreadRecomp/Metroid Dread_data/romfs`

Randovania only reads this folder; it writes the seed somewhere else. The Play screen copies the path for you:
**Mods & Texture Packs** > **RANDOVANIA** > **Randovania's Input Path** > **COPY**.

## Steps

1. **Make a seed.** Start Randovania, pick Metroid Dread, choose a preset and generate a game.
2. **Export it.** In the game window, click **Export Game**.
   - **Input Path (Unmodified Dread extracted RomFS)**: paste the RomFS path (see above).
   - **Target system**: Ryujinx or Atmosphère. Both work.
   - Open the **Custom Path** tab and choose a new, empty folder on this PC, for example `C:\Rando\MySeed`.
     The other tabs (SD Card, Upload via FTP, Ryujinx) send the seed to a Switch or to Ryujinx instead.
   - Export takes about a minute. Wait until Randovania says it is done before importing.
3. **Import it.** Start Metroid Dread PC. On the Play screen open **Mods & Texture Packs** > **RANDOVANIA** >
   **Add a seed: the folder you exported it to** > **CHOOSE** and pick the folder from step 2 (`C:\Rando\MySeed`).
   A `.zip` of that folder works too, with **Add a seed from a .zip of that folder**. On Linux the folder picker
   needs `zenity` or `kdialog` (SteamOS has `kdialog`).
4. **Check the message.** It names the seed and says it is turned on. A seed exported to a folder named after it
   keeps that name. A seed in Randovania's default folder (`DreadRandovania`) is named after its seed code, for
   example **Randovania LLH2UKAG**: the same code Randovania shows and the game's difficulty screen shows in
   brackets.
5. **Play.** Press **PLAY** and start a new file. The seed starts where Randovania says, with its starting items.

The seed has its own saves in `Metroid Dread_data/save/randovania/<seed>`. Normal saves are not touched.

The import takes what it needs from the export and leaves the rest:

- Export Game's output (`DreadRandovania\romfs` and `DreadRandovania\exefs`, or `contents\010093801237c000\...`)
  and Randovania's command-line PKG export (`randovania layout export-game`) both work.
- `exefs` (Exlaunch's `subsdk9`, `main.npdm` and the `.ips` patch) is not copied. The PC version does the same
  changes in its own rebuilt game code, and reads the files listed in `romfs\replacements.json` from the seed's
  RomFS, as Exlaunch does on a Switch.

A seed imported with an older version, which then started as a plain mod and said "invalid game version", becomes
a seed by itself after the update: it shows under **RANDOVANIA**. Start a new file in it.

## Back to the normal game

- **Mods & Texture Packs** > **RANDOVANIA** > **Seed: Off**, then PLAY. Or in the game: in-game menu (F1 / Home) >
  **Gameplay** > **Randovania**, which restarts the game.
- Your normal saves come back as they were. The seed's saves stay in their own folder for the next time.
- To delete a seed: select it under **INSTALLED** and press **REMOVE** (it goes to the Recycle Bin on Windows).

One seed runs at a time. Import more seeds as more folders and switch between them with **Seed**. A newly added
seed is turned on and the others off.

If a removed seed's save folder is still there when a different seed with the same name is added, the old saves
are moved aside to `save/randovania/<seed> (earlier seed <date>)`, never deleted.

## Troubleshooting

| Message or problem | Fix |
|---|---|
| "The Randovania export is missing its romfs folder." | Import the whole output folder from step 2, not only a part of it. |
| "Multiple Randovania seeds found." | One seed per import. Export each seed to its own new, empty folder. |
| "This seed is already installed." | It is in the **Seed** list: pick it there. |
| "This Randovania export is incomplete" | The export stopped early or the `.zip` was unpacked only partly. Export again into a new, empty folder and add it again. Nothing was installed. |
| "No Randovania seed there." | The folder picked is not the export. Pick the folder chosen under **Custom Path** (it holds `patcher.json` and a `DreadRandovania` or `contents` folder). |
| "A mod with this name already exists." | A mod (not a seed) has that name. Remove it under **INSTALLED**, or export to a folder with another name. |
| Black screen after the difficulty screen | A seed imported with an older version from an incomplete export. Remove it under **INSTALLED**, export again and add it again. |
| "The Randovania executable patch is incomplete or for another game version." | The export is damaged or not for 2.1.0. Export the seed again. |
| "This Randovania seed needs rebuilt game code." | **Advanced** > **Check game files and rebuild**, then PLAY. After an update, PLAY does this once by itself. |
| The seed doesn't show under **RANDOVANIA** | Update the PC version, then import the seed again. |
| Export fails reading the RomFS | The input must be the `romfs` folder itself (it holds `packs` and `system`). Dump and extract your own copy if it is missing. |

Not supported: multiworld and the auto tracker connection (no Exlaunch network module). Exlaunch-only cosmetic
options, such as debug logging and skipping item pop-ups, have no effect. Separate save slots are not needed: every
seed already has its own save folder.

## Credits

Randovania, Open Dread Rando and open-dread-rando-exlaunch are made by the [Randovania team](https://github.com/randovania)
and contributors (GPL-3.0; the Exlaunch module GPL-2.0). The PC version's Randovania support uses Open Dread Rando's
2.1.0 executable patch definitions and follows the Exlaunch module's file redirection; no Exlaunch code is used. See
[Credits](third-party.md).
