# Discord Rich Presence

Off by default. Turn it on with **Gameplay > DISCORD > Show the game in Discord** (Play screen or the in-game menu),
or `discord_presence=1` under `[Graphics]` in `Metroid Dread.ini`. It applies at once.

While it is on and the Discord app runs on the same computer, your Discord status shows:

- the area (Artaria, Cataris, ... or Boss Rush; "Main menu" at the title and the file select, "Loading" while a save loads),
- the boss you are fighting ("Fighting Kraid"), for every boss and mini-boss, also in Boss Rush,
- the time played since the save was loaded or the new game started from the menu (a death and its reload don't reset it).

## How it works

- The game talks to the Discord app directly through its local connection (Windows: the pipe
  `\\.\pipe\discord-ipc-0`..`9`; Linux: `discord-ipc-0`..`9` in `$XDG_RUNTIME_DIR`, also the Flatpak, Snap and
  Vesktop folders). No Discord SDK is included and nothing goes over the internet from the game.
- With the setting off, or Discord not running, nothing is sent. Turning it off clears the status.
- The area comes from the game's own scenario changes (the same events as the speedrun timer), the boss from the
  boss music that is playing: the status shows a fight while its music plays.
- Discord accepts a few updates per 20 seconds, so a change can take up to 4 seconds to show.

## Settings (`[Graphics]`)

| key | default | |
|---|---|---|
| `discord_presence` | `0` | `1` = on |
| `discord_app_id` | empty | the Discord application that names the game; empty = the built-in one |
| `discord_image` | `logo` | picture: an art asset key of that application, or an https URL; empty = none |

The log (`Metroid Dread.log`) has a `discord:` line when it connects, loses the connection or is refused.
`SWR_TRACE_DISCORD=1` logs every message sent and received.
