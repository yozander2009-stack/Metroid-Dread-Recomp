# Road to 1.0

Current builds (0.x) are previews. **1.0** is the first release meant to be solid everywhere: the whole game playable
start to finish on Windows, Linux, the Steam Deck and Android, on NVIDIA, AMD and Intel graphics, at a locked frame
rate, with no known crash.

## Milestones

| Version | Goal |
|---|---|
| **0.5 – 0.8** | Windows and Linux perfect: every item below done |
| **0.9** | Android port, on the same code |
| **1.0** | Everything polished on every platform |

Legend: ✅ done (released) · 🔧 fixed on `main`, in the next release · ⬜ left to do · 💭 after 1.0, maybe

Current release: **0.8.1** (2026-12-31).

## Windows and Linux (0.5 – 0.8)

### Performance: locked frame rates
| | |
|---|---|
| ✅ | 60 FPS locked in normal play, 240 FPS on fast PCs (OpenGL and Native Vulkan) |
| ✅ | Faster heavy scenes on OpenGL (constant uploads, vertex ranges) |
| ✅ | Faster loading (native zlib, larger vectors, Clang-compiled game code) |
| ✅ | Locked 120 and 240 in the acid-enemy fight, the heaviest effect scene found so far |
| ✅ | Locked 60 in the Steam Deck's boss fights (OpenGL, 1.85x) |
| ✅ | Video playback: colour conversion 5-6x cheaper on the CPU |
| ✅ | Shorter hitches when a video starts: small videos are read ahead. No repeatable hitch found on entering rooms; the long frames left at loads and reloads are the game's own pauses and loading code |
| ✅ | No first-time pipeline stutter on Native Vulkan, even on a fresh install: none made during play in any area, boss fight or E.M.M.I. zone tested, on NVIDIA and AMD |
| ✅ | 60 FPS on 4-core CPUs at 1x |
| ✅ | Iris Xe-class integrated graphics at 1x: play holds 60, and the stalls in Intel's OpenGL driver are gone (shaders, textures, models); one 0.05-0.1 s frame is left where a large scene starts two videos at once, most of it the game's own work |

### Stability
| | |
|---|---|
| ✅ | Reload / video freeze (game condition variable order) |
| ✅ | Acid enemy and heavy-effect crash at high frame rates |
| ✅ | Outdated game code started after an update ([#75]) |
| ✅ | Energy recharge station crash ([#73]) |
| ✅ | Clear message instead of a crash when game files can't be read ([#86]) |
| ✅ | Native Vulkan crash on F11 / window resize |
| ✅ | Start failure when Windows won't reserve the game's memory ([#136]) |
| ✅ | Start on Windows N / KN editions (no Media Feature Pack needed) |
| ✅ | Native Vulkan crash on Mesa RADV 26.3 ([#131]) and AMD picture faults ([#102], [#127]) |
| ✅ | Linux build with GCC 14 and newer ([#133]) |
| ✅ | In-game menu crash on Linux systems without the menu's usual fonts, such as Bazzite and Fedora ([#138]) |
| ⬜ | AMD OpenGL driver crash on RX 7000 / RX 9000 and Radeon 700M / 800M: Native Vulkan works around it, and since 0.8.1 the start after such a crash uses it by itself. The workarounds tried for OpenGL so far don't stop the crash ([#12], [#39], [#49], [#55], [#71], [#152]) |
| ⬜ | Native Vulkan on some AMD cards ([#45], [#68], [#69], [#149]): fixes released in 0.6.1 and 0.7.0. A crash on an RX 550X after Continue on the Game Over screen ([#149]) has no log and could not be reproduced |
| ⬜ | "The GPU device was lost" on RX 9000 cards ([#165], [#166], [#170]): a possible cause is avoided since 0.8.1, not proven on such a card. In 0.8.0, turn off FSR 3 and Ray-traced AO |
| ⬜ | "The GPU device was lost" on NVIDIA while a save loads ([#168]): two reports, not reproduced; since 0.8.1 the log names the pass the card was busy with |
| ✅ | Crash on an E.M.M.I.'s long route in Ghavoran ([#171]) |
| ✅ | Lines and dots on characters on older AMD cards ([#143], [#127]); not confirmed on such a card yet |
| ✅ | Crash in the E.M.M.I. chase in Ghavoran ([#66]) |
| ✅ | Memory growth at the Corpius boss ([#65]) |
| ✅ | Crash at start with a damaged translation file ([#145]) |
| ✅ | Crash or freeze when reloading after a death ([#153]), and a rare crash on loading screens |
| ✅ | Starts that now and then got stuck before the title screen |
| ✅ | Laptops with a GeForce and AMD graphics run on the GeForce ([#155]); not confirmed on such a laptop yet |
| ✅ | Samus sinking through the floor after a Shinespark into a slope ([#135]) |
| ✅ | Saves and settings survive a crash, a full disk or a power cut in the middle of writing |
| ✅ | Crash messages and logs that name the mods, cheats and drivers involved ([#147]) |
| ✅ | Sound that no longer falls behind in long sessions and comes back after the sound device was unplugged |
| ✅ | Instant death loop ([#80]), fixed with the slow-motion change in 0.7.0 |
| ✅ | Updater that finishes by itself: automatic rebuild and restart, resumes cut-off updates and downloads, REPAIR ([#83], [#72]) |

### High frame rates
| | |
|---|---|
| ✅ | Gameplay at 90 / 120 / 144 / 240 / unlimited |
| ✅ | 30 and 40 FPS caps for handhelds ([#39]) |
| ✅ | Cutscenes and loading screens at the frame-rate limit |
| ✅ | Map panning and hit pauses (parries) at any frame rate |
| ✅ | Slow-motion sequences (E.M.M.I. counter and slide) at any frame rate ([#85]) |
| ✅ | Effects (explosions, impacts, splashes, smoke) at the full frame rate instead of 30 updates a second ([#144]) |
| ✅ | Cutscene picture and sound stay in sync above 60 ([#81]) |
| ✅ | Quick-time event timing above 60 ([#21]) |
| ✅ | Slowdown at boss rematches ([#58]): the game's own loading pauses, which the Fast loading option shortens |

### Graphics
| | |
|---|---|
| ✅ | OpenGL and Native Vulkan renderers |
| ✅ | Resolution scaling, 16:10, anisotropic filtering, sharpening, shadow resolution, bloom options |
| ✅ | Resolution presets up to 8K, story videos kept at 16:9 on wide screens ([#88]) |
| ✅ | NVIDIA DLAA |
| ✅ | NVIDIA DLSS upscaling, as an option (off by default), Native Vulkan ([#164]) |
| ✅ | TAA and ambient occlusion without flicker or lines ([#5]) |
| ✅ | Flash Shift black block on OpenGL ([#46]); checked on Intel, not on a GT 1030 |
| ✅ | Background computer screens flickering between two videos ([#74], [#96]) |
| ✅ | Line down the middle of the screen on OpenGL ([#33]) |
| ✅ | Hologram screens flickering in the E.M.M.I. zones ([#96]) |
| ✅ | Loading icon round at every picture shape |
| ✅ | Menus, HUD, background videos and gallery pictures in the right shape at 16:10, 21:9, 32:9 and any window |
| ✅ | E.M.M.I. walking through a closed door above 60 FPS ([#96]); one report of it at 60 FPS could not be reproduced |
| ⬜ | Door drawn with stray pieces on OpenGL ([#47]): one report (Radeon 660M, Linux), where Native Vulkan draws it right; OpenGL is correct on NVIDIA, Intel and the Steam Deck |
| ✅ | Save room glow staying on screen after leaving the room ([#150]) |
| ✅ | Optional: black out the area beyond the room at wide and tall picture shapes ([#151]) |
| ✅ | 21:9 and 32:9 out of experimental, Hor+ ([#19]) |
| ✅ | HDR output with OpenGL too, with menus and HUD at normal brightness ([#8]) |
| ✅ | HDR made from the game's own light instead of the finished picture, Native Vulkan ([#8]) |
| ⬜ | HDR out of experimental ([#8]) |
| ✅ | Ray-traced ambient occlusion (Native Vulkan on Windows, cards with ray tracing) |
| ✅ | Bounced light: screen-space global illumination, behind the game's fog ([#9]) |
| ✅ | Reflections on rough surfaces: screen-space, in place of the game's cube-map highlight ([#9]) |
| ✅ | TAA and ambient occlusion cheap enough for the Steam Deck at 1x |
| ✅ | AMD FSR upscaling, as an option (off by default) |
| ✅ | Internal resolution changes at once on Native Vulkan |

### Controls
| | |
|---|---|
| ✅ | SDL3 controllers (Switch 2 over USB, back buttons), keyboard remapping, mouse aim, button prompts |
| ✅ | Rumble and HD rumble (Switch Pro, Joy-Con, DualSense) |
| ✅ | RenHDrum for HD rumble: DualSense speaker and triggers, Switch 2 Pro Controller, optionally Xbox and DualShock 4 (next version) |
| ✅ | D-pad movement ([#79]) |
| ✅ | Stick snap-back filter that catches fast bounces ([#54]) |
| ✅ | Menus fully usable with a controller (side-by-side buttons, wrap-around, ZL/ZR pages, RETURN TO GAME) |
| ✅ | Mouse buttons in the key map ([#95]) |
| ✅ | In-game menu no longer closes at once after dropping into the game ([#91], since 0.6.0) |
| ✅ | Keyboard key prompts on screen instead of controller buttons ([#94]) |
| ✅ | Mouse cursor in the Esc / F1 menu in fullscreen ([#99]) |
| ✅ | Xbox / PlayStation icon packs with every game language ([#97]), icon packs added by hand ([#134]) |
| ✅ | Hold-to-toggle and auto-repeat per button, the right stick's own dead zone and sensitivity |
| ✅ | Controller button remapping, with prompts that follow it ([#129]) |
| ✅ | Switch 2 Pro Controller without re-plugging, on Windows and Linux ([#64]), with X and Y the right way round ([#139]) |
| ✅ | Gyro aim; the turn directions are not checked with a real controller yet |
| ✅ | Confirm / Back swap in conversations ([#141]) |
| ✅ | Newer controllers such as the 8BitDo Pro 3 in D mode ([#148]) |
| ✅ | Player 1 controller kept on every system, also after a Bluetooth dropout |

### Platforms and setup
| | |
|---|---|
| ✅ | Windows build with one-click updates, undo and repair |
| ✅ | Linux AppImage with updates, Add to Steam |
| ✅ | Bundled Clang compiler (fast setup), the only one since GCC left the packages |
| ✅ | One window from the Play screen to the game; shader preparation shown in the game picture |
| ✅ | Menus in every game language ([#123], [#128]) |
| ✅ | Every setting as a command-line flag, own save / log folders ([#130]) |
| ✅ | Linux: install on another drive or folder ([#137], [#142]) |
| ✅ | Steam Deck Game Mode fully checked |

### Player features
| | |
|---|---|
| ✅ | Skip cutscenes, FPS counter, AUTO-SET, REPORT button |
| ✅ | Mods and texture packs, Atmosphere cheats, amiibo, 5.1 audio |
| ✅ | Built-in cheats that work on the recompiled code, incl. infinite Aeion and a free camera ([#70], [#37]) |
| ✅ | In-game menu reopening with Esc ([#78]) |
| ✅ | Randovania 2.1.0 single-player seeds ([#77]) |
| ✅ | Randovania: import the Export Game output directly ([#117]) |
| ✅ | Randovania auto-tracker and multiworld |
| ✅ | Portuguese translation together with button-icon packs ([#41]) |
| ✅ | Mod store: browse, search and install mods from GameBanana; mod updates |
| ✅ | Code mods (plugin API) ([#118]) |
| ✅ | Accessibility: colour-blind filters, brightness / contrast, flash damping, damage taken, game speed |
| ✅ | Audio: music, fanfare, ambience and effects volume; mono |
| ✅ | Picture shape that fills any window |
| ✅ | Start straight in the newest save |
| ✅ | Freeze game: a Pause key (or controller button) stops the game where it is ([#129]) |
| ✅ | Photo mode: game held still, HUD hidden, free camera, PNG screenshots ([#129]) |
| ✅ | HUD off option |
| ✅ | One-hit kills cheat; free camera without zoom limits |
| ✅ | Button prompts follow swapped Confirm / Back, and the small L and R on the loading screen follow the chosen icons |
| ✅ | One cutscene skip for everything, story pages and ADAM's conversations included |
| ✅ | Performance overlay and input display |
| ✅ | Freeze when the window loses focus or the controller disconnects |
| ✅ | Enemy and boss health bars, damage numbers |
| ✅ | Practice tools, New Game+, Metroid Suit at any time |
| ✅ | Speedrun timer and LiveSplit splits |
| ✅ | Achievements, kept on the computer |
| ✅ | Discord status |
| ✅ | Back to the Play screen from the in-game menu, and a restart button for settings that need one ([#146]) |
| ✅ | Automatic save backups, with restore from the Play screen |
| ✅ | Arabic fan translation as a language option ([#154]); first start in the system's language |
| ✅ | Suit colours |
| ✅ | Mirror mode |
| ✅ | Screen shake: on, reduced or off |
| ✅ | Fast loading: an area's textures unpacked ahead on several CPU cores (tested on Windows and Steam Deck) |
| ✅ | Faster start at a station after opening a save (save and navigation stations tested, map stations not yet) |
| ✅ | Faster animations: map stations and trains tested in game; generators, thermal devices, elevators and teleporters not yet |
| ✅ | Faster map before a ride (elevators, trains, capsules and teleporters) |
| ✅ | Skip elevator and train rides: hold - (elevators, trains, capsules and teleporters, OpenGL and Native Vulkan) |
| ✅ | Mods with program code are asked about before they run |

## Android (0.9)

Finished once Windows and Linux are done, so the port builds on finished code.

| | |
|---|---|
| ⬜ | Android build on the Native Vulkan renderer, with setup on the phone ([#6], [#23]; a port is in progress) |
| ⬜ | Android: touch controls, controller support, Mali / Adreno GPUs |
| ⬜ | Android: one-click updates and the Play screen |

## 1.0
| | |
|---|---|
| ⬜ | Every item above done, and no known crash on any platform |

## After 1.0, maybe
| | |
|---|---|
| 💭 | Model and higher-resolution texture packs (work started) |
| 💭 | More languages ([#76]); Brazilian Portuguese and Arabic fan translations are supported |
| 💭 | Game version 1.0.0 ([#51]) |
| 💭 | macOS ([#29]): not planned[^mac] |
| 💭 | More graphics upgrades ([#9]), stereoscopic 3D ([#82]) |

[^mac]: There is no Mac to build and test on, and an untested port could not be called solid. It would also be a large job:
    macOS stops at OpenGL 4.1 and the game needs 4.3, so only Native Vulkan through MoltenVK would be left, and that
    renderer relies on Windows and Linux memory tracking that would have to be written again for macOS.

Something missing? [Open an issue](https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/new/choose).

[#5]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/5
[#6]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/6
[#8]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/8
[#9]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/9
[#12]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/12
[#19]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/19
[#21]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/21
[#23]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/23
[#29]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/29
[#33]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/33
[#37]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/37
[#39]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/39
[#41]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/41
[#45]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/45
[#46]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/46
[#47]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/47
[#49]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/49
[#51]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/51
[#54]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/54
[#55]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/55
[#58]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/58
[#64]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/64
[#65]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/65
[#66]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/66
[#68]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/68
[#69]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/69
[#70]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/70
[#71]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/71
[#72]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/72
[#73]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/73
[#74]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/74
[#75]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/75
[#76]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/76
[#77]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/77
[#78]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/78
[#79]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/79
[#80]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/80
[#81]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/81
[#82]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/82
[#83]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/83
[#85]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/85
[#86]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/86
[#88]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/88
[#91]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/91
[#94]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/94
[#95]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/95
[#96]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/96
[#97]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/97
[#99]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/99
[#102]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/102
[#117]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/117
[#118]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/118
[#123]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/123
[#127]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/127
[#128]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/128
[#129]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/129
[#130]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/130
[#131]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/131
[#133]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/133
[#134]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/134
[#135]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/135
[#136]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/136
[#138]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/138
[#137]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/137
[#139]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/139
[#141]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/141
[#142]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/142
[#143]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/143
[#144]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/144
[#145]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/145
[#146]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/146
[#147]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/147
[#148]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/148
[#149]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/149
[#150]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/150
[#151]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/151
[#152]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/152
[#153]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/153
[#154]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/154
[#155]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/155
[#164]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/164
[#165]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/165
[#166]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/166
[#168]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/168
[#170]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/170
[#171]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/171
