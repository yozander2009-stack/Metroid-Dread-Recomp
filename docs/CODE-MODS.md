# Code mods

A code mod adds program code to the game: a menu tab, something drawn on the screen, a change to how the game behaves.
Mods that only replace game files (`romfs/`) need none of this.

- The interface: [`runtime/plugin/swr_plugin.h`](../runtime/plugin/swr_plugin.h). Its comments are the full reference.
- A complete small example: [`tools/plugin/example_plugin.c`](../tools/plugin/example_plugin.c).

## Layout

One folder in `Metroid Dread_data/mods/`:

```
mymod/
  mod.json            title, version, options, the hooks the plugin needs
  plugin/mymod.dll    loaded on Windows
  plugin/mymod.so     loaded on Linux
  romfs/...           game files it replaces (optional)
```

- One folder, and one zip, can hold both builds: each system loads its own.
- Every `.dll` (or `.so`) in `plugin/` is loaded, so helper libraries go somewhere else in the mod.
- Players install it on the Play screen: **MODS > Add a .zip** or **Add a folder**. The `mod.json` is at the top of the
  zip, or in the one folder the zip holds.
- `mods/load_order.txt` lists the mods that are on, one folder name a line. A line starting with `#` or `-` is off.
  Without the file, every mod is on.

`mod.json`:

```json
{
  "title": "My mod",
  "version": "1.0",
  "folder": "mymod",
  "author": "...", "description": "...", "repo": "owner/name",
  "options": [{"key": "debug", "type": "bool", "label": "Debug mode", "default": "0"}],
  "hooks": [{"name": "frame", "kind": "label", "at": "0x8006A60"}]
}
```

`repo` gives the mod's page an update check, its release notes and **Found a bug?**. The header lists every field.

## A plugin

```c
#include "plugin/swr_plugin.h"

static const SwrPluginApi* A;
static void tab(const SwrUi* ui, void* user) {
    (void)user;
    ui->section("MY MOD");
    if (ui->row_button("##hello", "Say hello", "TRY", 1)) A->notice("Hello", 3.0f);
}

SWR_PLUGIN_EXPORT int swr_plugin_init(const SwrPluginApi* api, uint32_t version, const char** message) {
    (void)version; (void)message;
    A = api;
    api->menu_tab("MY MOD", tab, 0);
    return 0;
}
```

Build it with the `recompiler/runtime` folder of an installed game, or `runtime` of this repository, as the include path:

```
Windows: clang -shared -O2 -I <game>/recompiler/runtime mymod.c -o mymod.dll
Linux:   gcc -shared -fPIC -O2 -fvisibility=hidden -I <recompiler>/runtime mymod.c -o mymod.so
```

`swr_plugin_init` runs once at start, before the game is loaded. Return 0 to stay. Anything else declines: the text in
`*message` is shown to the player, and every callback and hook the plugin registered is taken back.

A field newer than version 1 may be missing in an older game: check it with `SWR_HAS(api, SwrPluginApi, field)` or
`SWR_HAS(ui, SwrUi, field)` first.

## What the interface offers

| | |
|---|---|
| Menu | `menu_tab`: a tab in the in-game menu, with the menu's own rows (switches, choices, sliders, buttons, text fields, pages, images); `menu_open`, `menu_is_open` |
| Screen | `hud`: drawing over the game (text, shapes, images, a chat line, "hold a button" questions); `notice`: a short message |
| Input | `on_input`: sees and changes the controller state before the game reads it (Windows and Linux); `on_key`: keyboard keys (Windows only so far); `window_focused` |
| Game | `guest_mem`: the game's memory; `hook`: your function at a point in the game's code |
| Settings | `setting_get`, `setting_set` |
| Other | `log` (into the game's log), `on_frame` (about 60 times a second at any frame rate), `on_exit`, `image_create`, `open_url` (https only), `bug_report` |

Limits: 16 plugins and 256 hooks over all mods, 32 callbacks of each kind over all plugins, 128 settings per plugin.

### Hooks

A hook is a point in the game's code, named in `mod.json` by its address. Setup builds it into the game code on the
player's PC, so the Play screen rebuilds the game once when a mod's hooks are added or changed. Turning the mod on or off
needs no rebuild.

- `label`: at the start of a function or block. The function carries on, or returns at once (at a function's start only).
- `call`: around one call. The call is made, or skipped.
- Addresses are for game version 2.1.0. A hook that matches nothing stops setup, with the mod's name.
- The mod's folder name may then hold only letters, digits, `_`, `-` and `.`, at most 48.
- Your hooks are built in again at every rebuild, after this program's own changes to the game code. When a hook is in a
  function that is changed there too, `setup.log` has a line "Plugin hooks: note for mod authors" with its name.

### Fan translations

A translation that players add under Display > Language (a row in `runtime/lang_packs.h`) can have a plugin. Its folder
name is fixed there, whatever `mod.json` says, and the plugin loads only while that language is chosen.

### Settings

Settings are lines of `key=value` in the mod's `settings.ini`. The `options` in `mod.json` are rows on the mod's page and
are saved in the same file.

A mod with more than one plugin has a file for each: `plugin/left.dll` writes `settings-left.ini`. Values a plugin has not
set itself come from `settings.ini`, so the options still reach every plugin. Only read the option keys there: once a
plugin sets one, its own value counts.

### Threads

- `swr_plugin_init`, `on_frame`, `on_input`, `on_exit`: the program's main thread. The game runs on its own threads meanwhile.
- `menu_tab` and `hud` callbacks: the thread that draws.
- Hooks: the game thread that reached them. Return quickly.
- `on_key`: the window's thread.

Protect state that two of them share.

## The question players see

A plugin is an ordinary program library. It runs inside the game and can do on the PC whatever the game can. So when a
mod holds `.dll`, `.so` or `.exe` files, the Play screen asks before anything is installed, and names the files:

> "My mod" contains program code that runs inside the game, with the same access to this PC as the game itself:
>
> plugin/mymod.dll
>
> Install it only if you trust where it came from.
>
> Install this mod?

- **No** is the default, and then nothing is installed.
- A mod update that adds new program files asks again.
- A mod that can't be checked completely is asked about too.
- On Linux the question needs `zenity` or `kdialog`. Without either, the answer is no.
- A mod whose program code hasn't been allowed yet (a folder copied into `mods/` by hand), or whose program files changed
  since, is asked about on the Play screen before the game starts, with skipped Play screens too. **DON'T ALLOW** has the
  focus and turns the mod off; Back returns to the Play screen without starting the game.
- What was allowed is in `Metroid Dread_data/mod_code_allowed.txt` (SHA-256 and file). The game loads no plugin of a
  mod unless every program file the mod has is on it, helper libraries included. The mod's own update button counts as a yes for new versions of files that were allowed before.
- This is a question, not a virus check: once allowed, the code can do anything the game can.
- While developing a plugin, every build is a changed file and is asked about once.

Say in the mod's description what its code does, and link the source: that is what players can judge it by.
