# Achievements

This PC version has a list of achievements of its own: 49 of them, 950 points. They are on from the start.

- **Where**: the ACHIEVEMENTS page of the Play screen and the ACHIEVEMENTS tab of the in-game menu (F1 or Home).
- **Pop-ups**: a short message in the bottom right corner when one is earned. It waits while photo mode or the menu is open.
- **Settings** (on the same page): `achievements` turns the whole thing off, `achievement_popups` only the messages
  (`[Graphics]` in `Metroid Dread.ini`, `1` or `0`).
- **Existing saves count**: loading a save adds what it already shows as done, with a single message for all of it.
- **Nothing goes online**, and the game's save files are only read, never written.

## What doesn't count

| What | Until when |
| --- | --- |
| A cheat was on while playing (the free camera is fine) | the game is started again |
| Damage taken at 50% | the game is started again |
| The practice tools were used (going to a place, starting a boss, changing upgrades, saving, revealing the map) | the game is started again |
| A save file started with New Game+ | always, for that file |
| A Randovania seed | always |

The page says so when nothing can be earned. What is done in a save file with cheats or practice tools does not count
later either when that save is loaded without them. Doing it again without them, from a save made before it, does.

A new game started over a finished save file has to be finished itself: the game keeps its extras unlocked for the new file
and marks it as finished from the start, which doesn't count. Versions 0.8.0 and 0.8.1 took that mark for a finish
([#178](https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/178)) and gave achievements for finishing the game on hard
or in a short time right away. Those are taken back when that save file is loaded, with a message that says how many, and can then be
earned. To remove one by hand (when that save file no longer exists, or was finished before it was loaded again), close the game and delete its line from both
files described under [The progress file](#the-progress-file); the line starts with `got` and the name from the list below.

Known limits:

- What was done before this feature existed, or while `achievements` was off, can't be told apart from normal play:
  cheats, damage at 50%, practice tools and New Game+ files from then count when the save is loaded.
- For a file finished before then, the time and the items are those of its last save, from before the end.
- Boss Rush and Dread Rush finished with cheats on stay without their achievement: the game only keeps a "finished" mark.
- Game mods are not looked at.
- The game keeps no record of fights without damage, so those two challenges only count from now on. Energy lost since
  Samus came into the room (or since the last load or death) counts, also from other enemies.

## The list

| Title | How | Points | Id |
| --- | --- | --- | --- |
| Old Model | Destroy the damaged E.M.M.I. of Artaria. | 5 | `emmi_first` |
| Off the Wall | Destroy the E.M.M.I. of Artaria. | 10 | `emmi_artaria` |
| Too Hot to Handle | Destroy the E.M.M.I. of Cataris. | 10 | `emmi_cataris` |
| Lights Out | Destroy the E.M.M.I. of Dairon. | 10 | `emmi_dairon` |
| Cold Case | Destroy the E.M.M.I. of Ghavoran. | 10 | `emmi_ghavoran` |
| Last Patrol | Destroy the E.M.M.I. of Ferenia. | 10 | `emmi_ferenia` |
| Tail End | Defeat Corpius. | 10 | `boss_corpius` |
| Bellyache | Defeat Kraid. | 10 | `boss_kraid` |
| Pulling the Plug | Defeat Drogyga. | 10 | `boss_drogyga` |
| Scrap Metal | Defeat a Robot Chozo Soldier. | 10 | `boss_soldier` |
| Now You See Me | Find the Phantom Cloak. | 5 | `power_cloak` |
| Wallflower | Find the Spider Magnet. | 5 | `power_magnet` |
| Dressed for Summer | Find the Varia Suit. | 5 | `power_varia` |
| Roll With It | Find the Morph Ball. | 5 | `power_morph` |
| Running Start | Find the Speed Booster. | 5 | `power_speed` |
| Blink Twice | Find the Flash Shift. | 5 | `power_flash` |
| Sea Legs | Find the Gravity Suit. | 10 | `power_gravity` |
| No Ground Needed | Find the Space Jump. | 10 | `power_space` |
| Spin Cycle | Find the Screw Attack. | 10 | `power_screw` |
| Everybody Out | Find the Power Bomb. | 10 | `power_bomb` |
| Fully Loaded | Have every beam, missile, bomb, suit and Aeion ability at once. | 25 | `power_all` |
| Artaria Picked Clean | Collect every item in Artaria. | 25 | `items_artaria` |
| Cataris Picked Clean | Collect every item in Cataris. | 25 | `items_cataris` |
| Dairon Picked Clean | Collect every item in Dairon. | 25 | `items_dairon` |
| Burenia Picked Clean | Collect every item in Burenia. | 25 | `items_burenia` |
| Ghavoran Picked Clean | Collect every item in Ghavoran. | 25 | `items_ghavoran` |
| Elun Picked Clean | Collect every item in Elun. | 10 | `items_elun` |
| Ferenia Picked Clean | Collect every item in Ferenia. | 25 | `items_ferenia` |
| Hanubia Picked Clean | Collect every item in Hanubia. | 10 | `items_hanubia` |
| Half Full | Collect 50% of all items in one save file. | 10 | `items_half` |
| Nothing Left Behind | Collect 100% of all items in one save file. | 50 | `items_all` |
| Homeward Bound | Finish the game. | 25 | `clear` |
| The Hard Way Home | Finish the game in Hard Mode or Dread Mode. | 25 | `clear_hard` |
| Nothing to Dread | Finish the game in Dread Mode. | 50 | `clear_dread` |
| Home by Dinner | Finish the game with a play time under 8 hours. | 10 | `clear_8h` |
| Express Route | Finish the game with a play time under 4 hours. | 25 | `clear_4h` |
| No Time for Scenery | Finish the game with a play time under 3 hours. | 50 | `clear_3h` |
| Light Luggage | Finish the game with 20% of the items or fewer. | 50 | `clear_light` |
| One After Another | Finish Boss Rush. | 25 | `rush_boss` |
| No Second Chances | Finish Dread Rush. | 50 | `rush_dread` |
| Not a Scratch | Defeat a boss without losing energy in its room. | 25 | `flawless` |
| Three Times Lucky | Defeat three different bosses without losing energy in their rooms. | 50 | `flawless_3` |

<details><summary>Hidden ones (story spoilers)</summary>

| Title | How | Points | Id |
| --- | --- | --- | --- |
| Out of Order | Destroy the E.M.M.I. of Hanubia. | 25 | `emmi_hanubia` |
| Power Cut | Defeat Escue. | 10 | `boss_escue` |
| Behind the Shield | Defeat a Chozo Soldier. | 10 | `boss_warrior` |
| Cracked Shell | Defeat Golzuna. | 25 | `boss_golzuna` |
| Experiment Concluded | Defeat Experiment No. Z-57. | 25 | `boss_z57` |
| Elite Company | Defeat the Elite Chozo Soldier. | 25 | `boss_elite` |
| Clipped Wings | Defeat Raven Beak. | 25 | `boss_ravenbeak` |

</details>

## The progress file

`Metroid Dread_data/achievements.txt`, with the previous version next to it as `achievements.bak` (in the saves folder instead if one is set with `--saves-dir`). It is plain text, one
line for each achievement with the time and the save file it came from. Lines that can't be read are left out, and each
file fills in what the other one lost. Updates keep both. Deleting both starts the list over.

## For developers

- `runtime/achievements.def` is the list. Each entry has an id that never changes, points (5, 10, 25 or 50), an event
  name and a condition on what the game itself records (its "blackboards", the data its save files hold). There is no
  change to the game's code.
- `runtime/achievements.c` checks one condition per frame, on the game's main thread. `ach_announce()` is the single
  place where an unlock is announced, with the event name and whether it was found in an older save.
- `SWR_TRACE_ACH=1` logs what the conditions read every 10 seconds.
