# Speedrun timer and LiveSplit

Off by default. Turn it on in the Play screen (Gameplay > SPEEDRUN) or in the in-game menu (F1 or Home, Gameplay).

| Setting | `.ini` key (`[Graphics]`) | Values |
|---|---|---|
| Speedrun timer | `speedrun_timer` | `0` off, `1` real time, `2` without loads, `3` both |
| Timer starts | `speedrun_start` | `0` new game, `1` any save loaded (practice) |
| Automatic splits | `speedrun_splits` | `0` bosses, `1` bosses and items, `2` + areas, `3` + every room |
| Send splits to LiveSplit | `livesplit` | `0` / `1` |
| LiveSplit port | `livesplit_port` | `16834` (LiveSplit's default; `.ini` only) |

All of them change while the game runs.

## The timer

The timer sits in the top-left corner, under the FPS counter when that is on. It works the same on OpenGL and
Native Vulkan.

- **White**: real time, from the start to the last split.
- **Light blue**: time without loads.
- **Green**: the run is over (both lines stop).
- **Grey**: no run yet.

**Without loads** stops while the game loads:

- frames where the game's main loop draws nothing because a loading screen runs instead (elevators, trains, the
  first load of an area);
- main-loop frames longer than 0.1 s (loads behind a black screen).

Both are measured once per frame on the game's main thread, so the timer does not depend on the frame rate. At 60 FPS
and at 240 FPS the same load is removed.

### Start and end

- **New game**: the run starts when the game makes the new file (right after the difficulty is picked).
- **Any save loaded (practice)**: the run starts again each time a save or a checkpoint loads, also after a death,
  and at each Boss Rush fight.
- **End**: the run ends at Raven Beak X's defeat. That moment is taken from the boss's own death event, but it has not
  been reached in a test yet: if the timer does not stop there, split by hand in LiveSplit.

## Splits

Splits come from the game's own script events, not from memory addresses or screen reading:

| Event in the game | Split level |
|---|---|
| A boss or mini-boss dies (`CurrentScenario.OnBossDeath`) | bosses |
| An E.M.M.I. dies (`CurrentScenario.OnEmmy<Area>Dead`) | bosses |
| An item is picked up (`CurrentScenario.OnPickedUp`) | items |
| Samus enters another area (`Scenario.SetCurrentScenario`) | areas |
| Samus enters another room (`CurrentScenario.OnSubAreaChange`) | every room |

Each level includes the ones above it. A reload after a death does not split: the area and room stay the same.
`Metroid Dread.log` lists every split with both times, for example
`speedrun: split 1: boss SP_RCW_000A_chozorobotsoldier (real 0:00:23.63, without loads 0:00:23.63, frame 4159)`.

Boss deaths, area and room changes, new games and save loads are confirmed in test runs. Item pickups, E.M.M.I.
deaths and Raven Beak X use names found in the game's code, but no test route reaches them yet.

## LiveSplit

1. In LiveSplit, right-click > Control > **Start TCP Server**. It listens on port 16834.
2. Turn on **Send splits to LiveSplit** in the game.
3. Set LiveSplit's timing method to **Game Time** to compare without loads, or Real Time.

The game sends `reset` and `starttimer` at the start, `split` at each split, and keeps LiveSplit's game time equal to
"without loads" (`pausegametime`, then `setgametime` every half second and at each split). It only sends; LiveSplit
keeps the splits, comparisons and personal bests. Your splits file needs as many segments as the run makes splits.

If LiveSplit is not running, nothing is sent and the game tries again every 3 seconds. The log says
`livesplit: connected to 127.0.0.1:16834` once it reaches LiveSplit.

**Linux / Steam Deck**: LiveSplit runs under Wine or Proton; its TCP server works the same way. Start it before the
game.

### Why LiveSplit's TCP server

- It needs no LiveSplit component or script to install: the server is part of LiveSplit.
- It works the same on Windows and Linux.
- An autosplitter script (ASL) would read the game's memory at fixed offsets, which change with every runtime and
  game-code update. Here the game reports the events itself, and the load removal is measured from its main loop.

## Companion hook (Linux)

The same events are available to second-screen apps (trackers, maps, other autosplitters) through the
[companion hook](companion-hook.md): layer 0 has `chk_game_state()`, the socket has a `state` message. They arrive
whenever a companion module is loaded, even with the timer off.

Inside the runtime, other features can follow the same events with `game_event_listen(fn)` (`runtime/speedrun.c`):
`fn(kind, name)` runs on the game's main thread for each event, and the hook stays on while a listener is registered,
also with the timer off.
