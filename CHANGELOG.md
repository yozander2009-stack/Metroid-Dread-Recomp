# Changelog

Full notes for each version are on the [releases page](https://github.com/yozander2009-stack/Metroid-Dread-Recomp/releases).

## Unreleased

- **Fixed: thin dotted lines along walls and ledges while moving, with DLAA, DLSS or FSR 3** ([#182]): on both renderers. Each time a
  wall piece came into view or left it, the others could be mixed up for one frame, and their edges showed.
- **Fixed: achievements given by a new game** ([#178]): a new game started over a finished save file gave The Hard Way Home, Home by
  Dinner, Express Route, No Time for Scenery and Light Luggage within the first minute. Such a file now has to be finished itself.
  Loading it takes the wrong ones back, and they can then be earned. Everything else stays, and the save files are not changed.
- **HD rumble by RenHDrum**: [RenHDrum](https://github.com/trzz1214/RenHDrum) by Three-Dola now plays the game's vibration on DualSense
  and Switch Pro Controllers, and for the first time on the Switch 2 Pro Controller (USB, experimental). On a DualSense the
  controller's speaker adds short clicks and L2 / R2 kick with hits while you hold them; both can be turned down or off under
  Controls > Rumble, also during the game. Xbox controllers and DualShock 4 keep their normal rumble; HD rumble on Xbox
  and DualShock 4 (off by default) gives them finer but much softer rumble. Joy-Con and the Steam Deck's trackpads work as before.
- **Fixed: W, A, S and D did nothing while the arrow keys still worked** ([#179]): with Stick sensitivity below about 50%, or with mouse
  aim on (right mouse button, or the "Aim button toggles" setting after a right click), the keys no longer picked anything in the
  menus and Samus did not walk or crouch. Stick sensitivity and the snap-back filter now only change a real stick, mouse aim no longer
  acts in the game's menus and ends there when it was switched on, and a movement key pressed while aiming takes over until the mouse moves.
- **Fixed: no crouching or Morph Ball with the stick after changing its settings** ([#180]): the game wants the stick pushed down to
  about 92%. With Stick sensitivity below about 93 it never got there, and with a large dead zone many sticks fell just short.
  A full push now counts as full at every setting. A low sensitivity still makes small movements finer, and the default settings
  feel exactly as before. Free aim only follows the stick's direction, so it does not change.
- **Controls > Keyboard: a click no longer becomes a key by accident** ([#179]): after SET, a click on CANCEL or anywhere else leaves the
  key as it was. To use the left mouse button, click the text of the row that is waiting.
- **Fixed: a DualSense that did not rumble at all** ([#43]): HD rumble plays through the controller's own sound device over USB. Where
  that device was set to stereo, muted or turned far down, the vibration went nowhere and the normal rumble stayed off too. The
  controller now gets the normal rumble whenever HD rumble can't be felt: also when Steam Input has the controller, and when it
  refuses HD rumble over Bluetooth. HD rumble comes back by itself once the cause is gone.
- **The log says how each controller rumbles** ([#43]): HD or normal, and for a DualSense why not HD.

## 0.8.1 (2026-12-31)

- **Fixed: no Phantom Cloak after Corpius** ([#175], in 0.8.0 with Gameplay > Practice tools on): turning the practice tools on
  also turned on game changes meant only for Randovania seeds, one of which takes the Phantom Cloak out of Corpius's reward. The
  message showed, but the cloak was missing and the game could not be finished. A save made after such a fight gets it back with
  PRACTICE > Phantom Cloak, then PRACTICE > Save.
- **Practice tools: single upgrades work at once** ([#175]): Phantom Cloak, Storm Missile and Speed Booster switched on alone
  showed in the inventory but did nothing until the save was loaded again, and Pulse Radar and Flash Shift kept working after
  being switched off.
- **Space jumps** ([#172]): Space is now the default key for Jump (Z still works too), and X alone is A. In the game's menus,
  conversations and photo mode Space still confirms and Z goes back, and the key prompts follow. Keys you changed yourself stay as
  they are. To go back, set the keys on the Play screen under Controls.
- **Keyboard and mouse settings are easier to find** ([#174]): the Play screen and the top of its Controls page have a button that goes
  straight to them, and in the in-game menu mouse aim is near the top of Controls.
- **Mouse aim with more mice** ([#176]): mice that report a position instead of a movement (virtual machines, remote desktop, some
  tablets) now aim too, and so does the mouse when another program takes over Windows' raw mouse input. The log names the mice Windows
  has (without serial numbers) and says whether they reach the setup screen and the game.
- **Linux: a native Wayland window, and HDR on Native Vulkan** ([#173]): the game's window is made by SDL3 now, on Wayland where the
  desktop has it and on X11 otherwise. On a scaled desktop the picture keeps the screen's full resolution. With HDR turned on in
  the desktop's display settings, Graphics > HDR output works with Native Vulkan as it does on Windows. `SDL_VIDEO_DRIVER=x11` puts the
  window on X11 (Steam's overlay needs that), `SWR_NO_SDL_WINDOW=1` brings back the old window. By
  [@ReillyBrogan](https://github.com/ReillyBrogan).
- **Gyro aim is free from the start** ([#177]): with only L held, small turns jumped between straight up, down, left and right until the
  left stick was pushed once. The aim now starts on the side Samus faces and glides from there. Turning the controller sideways still
  aims that way at once.
- **Bounced light (SSGI)** (Graphics > Bounced light, off by default, [#9]): lit surfaces, lamps and glowing things now colour what is
  near them: the save station warms its own underside, an energy fall tints the wall beside it blue. Low, Medium or High, on
  OpenGL and Native Vulkan, and it changes at once in the in-game menu. The light goes in before the game's fog, so foggy backgrounds
  stay as they are. It only knows what is on the screen: light from outside the picture is not there.
- **Reflections on rough surfaces** (Graphics > Reflections on rough surfaces, off by default, [#9]): the game reflects only in
  mirror-smooth surfaces; now metal and floors with some roughness show the lights, doors and glowing things around them, blurrier the
  rougher they are. The game's own highlight is taken out where a reflection replaces it, so nothing shines twice. Low, Medium or
  High, on OpenGL and Native Vulkan; turning it on needs a restart. Only what is on the screen can be reflected.
- **Ambient occlusion no longer darkens fog** ([#9]): in foggy rooms, such as the E.M.M.I. zones, distant objects had dark
  outlines. AO now shades only the surface behind the fog, on both renderers and with ray-traced AO.
- **Ray-traced AO without grain** ([#9]): each ray-traced pixel is now averaged with its neighbours on the same surface. Standing
  still, shaded areas are about as smooth as with normal AO; moving, there is clearly less noise than before, and least with TAA or
  FSR 3. It keeps nothing from earlier frames, so nothing can trail.
- **Adjust HDR** ([#8]): in the in-game menu, Graphics > Adjust HDR opens a panel beside the paused game, so changes show
  on the picture right away. Paper white, peak and UI brightness are there now, and on Native Vulkan five new sliders:
  exposure, highlights, shadows, contrast and saturation. "Reset grading" brings back the original picture. In a
  cutscene the game keeps running while the panel is open. By [@Errantt](https://github.com/Errantt).
- **Photo mode: faster and slower camera**: hold R to move and fly four times faster, or L to move, fly and turn at a quarter of
  the speed, to line up a shot. The controls bar shows both.
- **In-game menu with a keyboard**: Up and Down now move between the rows; before, only a mouse or controller could.
- **NVIDIA DLSS upscaling** (Display > Upscaling, off by default, [#164]): draws the 3D picture smaller and lets DLSS make
  the full-size one, for RTX cards with Native Vulkan. Native, Ultra quality, Quality, Balanced and Performance, as with
  FSR 3; the HUD, text and menus keep their full size. It uses the same file from NVIDIA as DLAA (GET). With OpenGL, or where DLSS
  can't run, FSR 1 does the upscaling. AUTO-SET never turns it on.
- **DLAA on Native Vulkan costs less** ([#164]): it no longer switches off the renderer's recording thread. On an RTX 5070 at
  3200x1800 and a 240 FPS cap: 224 -> 234 FPS on average while moving (237 with TAA). [DLSS.md](DLSS.md) lists what NVIDIA's part
  takes and which model settings in the NVIDIA App make it several times slower.
- **Memory in the log**: every 2 minutes `Metroid Dread.log` gets a line with the memory the game uses and what is left on the
  PC, and one at once when almost nothing is left. A report about a crash after a long session then shows whether memory ran out.
  On Windows, a handle that every finished game thread left open (about 20 per video, no effect on play) is closed now.
- **Linux and Steam Deck: memory no longer creeps up in long sessions.** Decoded video pictures left gaps in the memory that were
  never given back. After an hour of play on a Steam Deck the game now takes 4.8 GB instead of 5.3 GB.
- **Ray-traced AO: protection against "the GPU device was lost"** ([#165]). Broken or far too large vertices and rays can no
  longer reach the GPU's ray tracing: on an AMD GPU, putting such vertices in on purpose crashed the driver before, and no
  longer does. Draws that the GPU may skip are left out of the ray tracing. After a lost device the log now names the pass
  or draw the GPU was busy with, and the next 5 starts note every draw.
- **RX 9000 cards on Windows: a possible cause of "the GPU device was lost" is avoided** ([#170], [#165]). All three losses with a log
  came from sessions where Native Vulkan recorded the vertices of the scene on the GPU, for FSR 3 or ray-traced AO; without that,
  one of these cards ran for 29 minutes. It is not proven, as no such card was here to test on. On these cards FSR 3 now uses only
  the camera's motion, so the edges of moving characters are a little rougher, and ray-traced AO is normal AO. `vk_vertex_capture=1`
  under `[Graphics]` in `Metroid Dread.ini` brings both back.
- **Confirm / back swap in all of Boss Rush** ([#12]): with Controls > Confirm / back in menus set to Swapped, the bottom button
  now also confirms on the results of Survival Rush, practice and a finished run, and on the Start / Quit screen when another
  run follows. The button icons on those screens follow.
- **After a crash or a lost graphics card the game can start again** ([#165], [#166], [#170]): the crash message now has "Start again"
  next to "Report it" and "Close". It goes straight back into the file you were playing, from its last save. After a report it asks
  the same. Nothing restarts without asking.
- **Native Vulkan that can't start on a Radeon no longer turns into OpenGL without a word** (Windows): AMD's OpenGL driver
  crashes for many players. The game now tries again for a few seconds, then says so and asks before it uses OpenGL.
- **FSR 3 and ray-traced AO switched on in the in-game menu**: the first shaders made while both were off lacked a mode the recording
  of vertices needs, which Vulkan does not allow, and a buffer could be written again before the last frame had finished reading
  it. No crash was traced to either.
- **Crash reports say more on their own** ([#166]): after "the GPU device was lost", the GitHub form opened by the crash
  message now also has what the GPU was doing and the graphics settings, so a report is useful even without its zip.
- **AMD's OpenGL driver crash** ([#12]), not fixed yet, but it now happens only once: after a crash in AMD's OpenGL driver the
  next start uses Native Vulkan and says so. OpenGL can be chosen again under Graphics > Renderer. The crash log also lists the
  shaders that were drawn for the first time just before the crash, with times counted from the crash itself.
  For players who want to help find the cause: a new AMD test of 7 runs, among them the game with nothing changed and one that
  draws every known shader once before the game needs it.
- **Native Vulkan: three spots where the driver was used outside the rules** ([#168]), found while looking for a lost graphics card
  after loading a save; none of them is known to be its cause. FSR 3 cleared a picture twice without waiting in between on its
  first frame and took its descriptors from a pool not made for them, and very large pictures (more than 256 MB, from about 6x
  resolution) got their memory on the graphics queue while another thread could be using it.
- **A lost graphics card on NVIDIA now leaves a trace** ([#168]): after "the GPU device was lost", the log and the GitHub
  form name the pass the card was busy with, and in the next 5 starts the exact draw (AMD cards had this already). No measurable
  cost on an RTX 5070; `vk_gpu_markers=0` turns it off. And when the picture stands still for 10 seconds, the log says what the
  graphics thread waits for and how far the card got.
- **Reports of a lost graphics card name what was on** ([#165], [#170]): upscaling, TAA, AO, reflections, the recording thread and how
  many draws were being recorded, and how far the card really got (it often said 0). For a test someone asks for in an issue,
  `vk_vertex_capture=2` in `Metroid Dread.ini` prepares the shaders for the recording without ever recording.
- **RecompLauncher: Easy Setup** ([#169]): the launcher can now do the whole first-time setup. Pick the extracted game folder
  (exefs and romfs, version 2.1.0) in it, and the files are checked and the game is compiled without opening the game's own
  setup window; a wrong folder is refused with the reason. Play then goes straight into the game, with settings picked for the
  PC at the first start. The same setup works from a command line: `--setup --setup-base=FOLDER` (`--help`).
- **Crash after a long time in an E.M.M.I. zone** ([#171]): an enemy's route to its goal is kept in a list of 250 steps, and the game
  never checks that it fits. A longer route, possible in Artaria from one end of the map to the other, wrote past the
  end of the list and the game crashed. Such a route now counts as "no route", an answer the enemies already
  know: the E.M.M.I. waits and goes on as soon as a shorter one exists. Routes of up to 250 steps are the same as before. The game code
  is compiled again once.
- **Crash reports: the calls before the crash** even when the game has overwritten its own call chain ([#171]).
- **Metroid Dread.exe says what it is** (Windows): its Properties show the version and that this is an unofficial fan project, it
  carries its build date, and it states that it needs no administrator rights.
- **Smaller `Metroid Dread.exe`**: 12 MB instead of 15 MB. The table of function names and the build folder names are no longer in it.
- **zlib 1.4** (Windows): the `zlib1.dll` next to the game is now built from zlib's official source, with zlib's latest
  security fixes.
- **RecompLauncher: Play starts the game directly**, without the Play screen, and its page says what the PC needs (contributed by
  [@Xarishark](https://github.com/Xarishark), #161).
- **Updates and mod zips in folders with other letters**: with a Japanese, Cyrillic or other name in the game folder's path that
  Windows' own language can't spell, UPDATE and adding a mod's zip always failed ("could not unpack").
- **Mods in very deep folders** (Windows): a mod file whose whole path is 260 characters or longer was read as empty data. Now the game
  keeps its own file, and the log names the path and says to shorten the mod's folder name.
- **The mod list is not reset** when another program (OneDrive, a virus scanner) holds `load_order.txt` for a moment: mods that were
  switched off came back on.
- **Going back to the previous version** no longer leaves a file missing when one of them is in use: it stops and changes nothing.
- **Linux: moving the game** to another folder on the same drive puts everything back if it is interrupted, and never deletes what an
  earlier attempt moved.
- **Reports have no user name in them**: REPORT and the crash report write `%USERPROFILE%` or `~` in place of the home folder.
- **Settings that did nothing are hidden** where the renderer doesn't use them (dynamic resolution and the shader and CPU settings on Native
  Vulkan). A wide picture shape chosen in the in-game menu switches to docked, which it needs. The surround setting takes effect
  at once.
- **Controllers and keyboard**: a rumbling pad no longer keeps rumbling when another one takes over; the Steam Deck's trackpad rumble
  works with HD rumble off; the fast forward buttons (L3 + R3) no longer trigger when the menu, freeze or photo button uses them.
  Linux: number and letter keys work on keyboards such as French and Russian ones.
- **Windows**: Alt + F4 works while the in-game menu is open, a fullscreen game follows a change of the screen's resolution, and the
  mouse is left alone while another window is in front.
- **Native Vulkan**: ray-traced AO in the settings no longer slows down cards that can't do ray tracing.
- **One compiler: Clang** ([#67]). Setup now always builds the game with Clang, and GCC is no longer in the download, which is
  smaller for it. Installs that still build with GCC move over by themselves with this update: setup downloads Clang once if it
  isn't there (72 MB), builds the game with it and then removes the old compiler, which frees about 300 MB. Damaged compiler files, or ones
  an antivirus took away, are downloaded again the same way; without internet or space setup says what to do. On Linux the
  compiler brings the libraries it needs, so it no longer depends on how new the system's are.
- **Two texts are translated again**: the help for Confirm / back in menus, and the message that photo mode only works while playing.
- **Lights stay within their depth range**, as on the console: the game gives each light a near and a far depth, and the renderers
  shaded pixels outside of it too. Now the GPU skips them, on Native Vulkan and on OpenGL where the driver offers it.
- **Native Vulkan: lighter pixel shaders.** Each one carried a transparency test the game has switched off. Shaders are made again
  once after the update.
- **Native Vulkan on GeForce cards up to the GTX 10 series**: the renderer asked for more uniform buffers than these cards allow.
- **Native Vulkan: large upload buffers stay out of video memory** on PCs with resizable BAR too: some NVIDIA drivers make writing to
  them very slow.
- **Native Vulkan: a lost GPU is noticed at once**, and the report in the log shows how full the memory was.
  These five come from or follow [ScarletNX](https://github.com/scarletnx/ScarletNX), by AO55, AF52, Maty, fuddlesworth and gidoly.

## 0.8.0 (2026-12-25)

Requests from [#129]. Installs rebuild their game code once.

- **Smooth effects** ([#144]): explosions, beam and missile impacts, splashes, sparks, steam and smoke now move on every
  frame. The game updates about 95% of its effects only 30 times a second, at any frame rate; now everything between
  two of those updates is worked out for the exact time of each frame. How long effects last, where they appear and
  gameplay are unchanged.
- **Mods with program code are asked about before they run**, also when their folder was copied into `mods` by hand or
  their program files changed: the Play screen names the files, and "Don't allow" (the default) turns the mod off. Mods
  with program code that you already use are asked about once after this update.
- **Menu labels**: the SCREEN resolution button fits in German and Japanese, and the stick names in the controller test no
  longer overlap in Portuguese.
- **Performance overlay**: Gameplay > FPS counter is now Off / FPS only / Simple / Full. Simple is a box in the
  top-left corner with the frame rate, frame time and 1% low; Full adds the average, highest and lowest frame rate of
  the last 5 seconds, frame-rate and frame-time graphs, and how busy the game's main thread and the render thread are.
- **Input display** (Gameplay > Input display, off by default): a small on-screen controller in the bottom left or right
  corner that shows the buttons and sticks the game sees, for streams and runs.
- **Freeze game**: the Pause key stops the game where it is, sound included, with no pause menu; press it again to go
  on. Another key: Play screen, Controls > Keyboard. A controller button can do it too (Controls > Freeze game button:
  Home, - and + together, or L3 + R3), and the in-game menu has FREEZE under Gameplay. It can also freeze by itself when
  the window goes to the background or the controller disconnects (Controls, both off by default).
- **One-hit kills** (Cheats): any hit from Samus (beam, missile, melee counter) defeats an ordinary enemy. Bosses and
  E.M.M.I. keep the game's normal damage, so their fights and the E.M.M.I. Omega sequences play as usual.
- **Health bars and damage numbers** (Gameplay > HEALTH AND DAMAGE, off by default): the game's own hidden display of a
  boss's health, each enemy's health, and the damage dealt and taken. Applies at the next start.
- **Free camera without zoom limits**: ZR flies the camera forward, also past Samus and through the play plane, and ZL
  back, as far as you like.
- **Menu button prompts with Confirm / Back swapped**: the game's prompts (for example in Samus Files) now show A and B
  the way the swapped menus use them.
- **Photo mode**: holds the game still, hides the HUD and frees the camera. Left stick moves, right stick turns, ZR / ZL
  fly forward and back, D-pad up / down changes the field of view, A saves a PNG to `Metroid Dread_data/screenshots`,
  Y shows or hides the HUD, X puts the camera and the field of view back and B leaves. Screenshots can be 1x, 2x or 4x
  the render resolution: D-pad left / right, or Gameplay > Photo mode screenshot size (the game is drawn again at that
  size for the shot). The game's sound is muted while photo mode is on. Start it from the in-game menu (Gameplay >
  PHOTO MODE), or turn on the shortcut (Gameplay > Photo mode shortcut) to use F9 (Controls > Keyboard) or a controller
  button (L3 + R3, Home, or - and + together).
- **Practice tools** (Gameplay > Practice tools, off by default, needs a restart): a PRACTICE tab in the in-game menu.
  It shows Samus's area, position, energy and missiles; goes to any area start, save station or checkpoint through the
  game's own loading; starts a boss again (the game's Boss Rush fights); goes back to the last save or checkpoint; saves
  with the game's own save (you start again at the restart point shown); turns upgrades on and off; and reveals the map.
  Practise on a copy of your save: going somewhere directly can skip story events.
  On the Game Over screen the tools wait until you choose CONTINUE.
- **New Game+** (Gameplay > New Game+, with practice tools on): a new file starts with every upgrade. The PRACTICE tab
  can also unlock Hard and Dread mode without finishing the game.
- **Metroid Suit** (Cheats, with practice tools on): puts the suit on at any time. Scripted events may break with it;
  turning it off gives back the beams and missiles it takes away.
- **Screen shake** (Graphics > Screen shake: On / Reduced / Off, accessibility): Reduced keeps about a third of the
  game's camera shake from explosions, boss slams and hits, Off removes it. Only the view changes: Samus, enemies,
  physics and timing are the game's own. The game's own logic also reads the view, so with Reduced or Off a fight can
  play out slightly differently from the same inputs with the shake on. On, the default, plays exactly as before.
- **Back to the Play screen from the game** ([#146]): the in-game menu (F1 / Home) has a **PLAY SCREEN** button that
  saves the settings and starts the game again on the Play screen, so mods, controls and every other page can be
  changed without closing the game; PLAY then continues. When a setting marked NEXT START was changed in the menu, a
  **RESTART** row at the top restarts straight into the game with it. Progress since the last save is lost (press twice).
- **The small L and R on the loading screen** (beside the page number of the tips) now follow live button icons, keyboard
  keys, changed controller buttons, and icon packs used with a fan translation. They kept the Switch look, because small
  text has its own button pictures. Merged button pictures from an older version are made again once.
- **Internal resolution changes at once on Native Vulkan** too (it used to wait for the next start).
- **HUD off** (Gameplay > HUD): plays without the energy, missile and minimap display. Menus and the map still show.
  HUD size isn't offered: the game places each HUD element itself.
- **One cutscene skip** (Gameplay > Skip cutscenes): the game's own + then - and holding - now go through the same
  skip with one prompt in the top-left corner, on OpenGL and Native Vulkan (the game's skip prompt no longer opens next
  to it, and a skip is never done twice). The same hold, or "by themselves", also skips the story pages of a new game
  and conversations with ADAM at Navigation Stations; the game still ends the conversation itself, so what it gives
  (map, objectives, upgrades) is kept.
- **Faster animations** (Gameplay > Faster animations, all off by default): map stations, blackout generators, thermal
  devices with the lava they drain, and elevator / train / teleporter rides each play 2 to 4 times faster, only while
  the sequence lasts. Tested in game: map stations (the saved game is the same afterwards) and trains.
  Not tested in game yet: generators, thermal devices and lava drains, elevators, capsules and teleporters.
- **Faster map before a ride** (Gameplay > Faster animations, off by default; contributed by
  [@7akeem0](https://github.com/7akeem0), as are the next three, [#158]): the map shown before an elevator, train,
  capsule or teleporter asks to travel keeps its movements and drops the pauses (elevators: 4.0 to 1.4 s). Tested in
  game: elevators, trains, capsules and teleporters. The first map to a region keeps the game's extra 3 seconds.
- **Skip elevator and train rides** (Gameplay > Skip elevator and train rides, off by default): hold - while Samus gets
  into or out of an elevator, train, capsule or teleporter, and only the loading is left (between Dairon and Ferenia, with
  Fast loading: under 5 s instead of 16). They can also skip by themselves. Story rides play in full until their cutscene
  has been seen, and the elevator to the last boss always does. Tested in game on OpenGL and Native Vulkan: elevators,
  trains, capsules and teleporters (a teleporter's arrival always plays).
- **Fast loading** (Gameplay > Fast loading, off by default) also shortens area loads: the area's textures are read and
  unpacked ahead on several CPU cores while the game loads the rest, and the fixed second at the end of a load is 0.4 s.
  Unpacking ahead needs a CPU with 4 threads or more and uses at most a quarter of the free memory (640 MB at most) for
  that moment; the shorter end works everywhere.
- **Faster start at a station** (Gameplay > Faster start at a station, off by default): after a save is opened at a save,
  navigation or map station, Samus leaves it at once instead of standing there until the music ends (about 8 seconds).
- **Mirror mode** (Graphics > Mirror mode, off by default): the game world and the minimap are drawn mirrored left to
  right, and left and right on the stick, D-pad, free aim, mouse aim and gyro aim are swapped to match. The HUD, text,
  menus, the map screen and videos stay as they are; the game's own health and damage numbers move with their enemy.
  Sound and HD rumble sides follow the picture. OpenGL and Native Vulkan.
- **Black out beyond the room** (Display > Picture shape, off by default, [#151]): with 21:9, 32:9, 16:10 or a Window
  shape, the scene fades softly to black past the room's own edges, so the backs of walls, loose scenery and half-drawn
  rooms next door stay hidden. The fade follows the boundary the game's camera uses for each room; open areas, and all
  that a 16:9 picture can show, stay as they were. The HUD, menus, videos and cutscenes are never touched. OpenGL and
  Native Vulkan.
- **HDR output** (still experimental, Windows, [#8]): works with OpenGL too (shown through Vulkan), not only Native
  Vulkan. Only the game's 3D picture is expanded: the HUD, menus, text, title screen and videos stay at paper white,
  and blacks stay black. Paper white follows Windows' "SDR content brightness" by default; HDR paper white and HDR
  peak brightness can be changed in the menu while playing. Without "Use HDR" in Windows the picture stays SDR.
  Photo mode's bar, on-screen notices, the speedrun timer, the performance overlay and the input display are at paper
  white on Native Vulkan too.
- **HDR from the game's own light** (Native Vulkan, with HDR on; contributed by [@Errantt](https://github.com/Errantt), [#156], [#157]):
  the game's step that squeezes its bright light into a normal picture is replaced by one for HDR screens, so lava, beams,
  explosions and lamps keep the brightness and colour the game gives them, up to the screen's peak. Before, highlights
  were estimated from the finished picture (OpenGL still does that). New: **HDR UI brightness** for the HUD, menus and
  text, by default the same as paper white. Bright colours look the same on every display, whatever its peak, and the
  darker half of the picture is exactly the game's. Flash damping, brightness, contrast and sharpening work on it too.
  Uses parts of RenoDX (MIT). With HDR off nothing changes.
- **AMD FSR upscaling** (Display > Upscaling, off by default): the 3D picture is drawn smaller and enlarged to the internal
  resolution; the HUD, text and menus keep their full size. FSR 1 works with OpenGL and Native Vulkan, on Windows and
  Linux: a boss fight at 2x on an Intel Iris Xe laptop went from 12.5 to 9.6 ms a frame (Quality), or 7.5 ms (Performance).
  Leave it off when the game holds your frame rate: the full-size picture always looks better, and at 1x that laptop and
  the Steam Deck hold 60 without it. AUTO-SET never turns it on. FSR 3 (Native Vulkan, needs a restart) builds the
  picture from several frames and has smoother edges, but costs far more: for desktop graphics cards. It can also run at
  full size as anti-aliasing (Upscaling quality > Native).
- **Ray-traced ambient occlusion** (Graphics, off by default, needs a restart): Native Vulkan on Windows, on cards with
  ray tracing. Softer, wider shading in corners than the normal ambient occlusion.
- **Achievements** (on by default; the ACHIEVEMENTS page of the Play screen and tab of the in-game menu): 49 of them, for
  bosses, E.M.M.I., abilities, items, finishing the game and a few challenges, each with its own picture, and a small
  message when one is earned.
  What an existing save already shows as done is added when it is loaded. The list is this port's own: it stays on the
  computer and the game's save files are only read. Cheats, damage taken at 50%, the practice tools, New Game+ files and
  Randovania seeds don't earn any. The messages, or the whole feature, can be turned off. See
  [docs/achievements.md](docs/achievements.md).
- **Speedrun timer and LiveSplit** (Gameplay > SPEEDRUN, off by default): a timer in the top-left corner with real
  time, time without loads, or both, on OpenGL and Native Vulkan. It starts with a new game (or, for practice, at each
  save load and Boss Rush fight) and ends at Raven Beak X. Automatic splits at bosses, items, areas or every room, sent
  to LiveSplit through its own TCP server (right-click > Control > Start TCP Server), with LiveSplit's game time kept
  equal to the time without loads. The splits come from the game's own events, not from memory addresses. On Linux the
  same events reach companion apps (`state` message of the companion hook). See [docs/speedrun.md](docs/speedrun.md).
- **Discord status** (Gameplay > DISCORD, off by default): Discord shows the area, the boss being fought and the time
  played. It talks to the Discord app on the same computer directly (Windows and Linux, also Flatpak and Snap Discord);
  no Discord SDK is included and nothing is sent while the setting is off. See [docs/discord.md](docs/discord.md).

- **Randovania seeds are easier to add** ([#117]): Mods > RANDOVANIA is always shown, with **Add a seed** (folder or
  .zip), a COPY button for the RomFS path Randovania asks for, the export settings to use and a link to the
  [guide](docs/RANDOVANIA.md). A seed in Randovania's default `DreadRandovania` folder is named after its seed code,
  so a second one no longer fails with "A mod with this name already exists". An incomplete export is refused (it used
  to install and then hang on a black screen after the difficulty screen). Saves left by an earlier seed of the same
  name are moved aside instead of being reused. Seeds are labelled in the INSTALLED list.
- **Randovania auto-tracker and multiworld**: while a seed exported with Randovania's game connection plays, the game
  opens it by itself (port 6969, this PC only). In Randovania pick **Dread**, then **Ryujinx**. The game shows
  "Randovania connected", and the in-game menu (Gameplay > Randovania) shows whether it is connected, waiting, or the
  port is taken by another program. It reconnects by itself after a restart.
- **Randovania game fixes**: seeds' "item pop-ups off" (a short message at the top instead), debug logging, and the
  fixes the console version carries: no crash with global teleport, demolition blocks hit by bombs, Samus's effects
  after a suit change, the spin-jump effect of split beams, and the map and sound functions seeds call.
- **Gyro aim** (Controls > GYRO AIM, off by default): a DualSense, DualShock 4, Switch Pro, Joy-Con, Switch 2
  controller or the Steam Deck aims Samus's free aim by turning and tilting it while free aim (L) is held, like mouse
  free aim. Sensitivity and invert left/right and up/down are offered. On the Steam Deck, turn Steam Input off for
  the game: with it on, the game gets Steam's own controller, which has no gyro.
  The turn directions have not been checked with a real controller yet: if the aim moves the wrong way, use the
  invert options.
- **Automatic save backups** (Play screen, SAVES; on by default): the saves are copied to the backups folder when the
  game starts, after a save while you play (at most every 30 minutes) and when it ends, and only if they changed. The last
  10 automatic ones are kept (3 to 50); backups you made yourself are never deleted. If a backup fails, the game goes on
  and the Play screen says why.
- **Restore a save backup** (Play screen, SAVES): lists the backups with the date and the area and play time of each save
  file, and puts one back, after a backup of the current saves.
- **First start in your language**: without a settings file, setup, the menus and the game start in the system's
  language where they have it, and the setup screen has a language row.
- **Arabic** ([#154]): Display > Language has an entry for the Arabic fan translation by Hesham, which you add yourself from
  its .zip or a folder, like the Brazilian Portuguese one. It applies only while Arabic is chosen, its plugin included, and the menus
  of this program stay in English. A mod with program code is still asked about before it is installed.
- **Suit colours** (Mods > SUIT COLOURS, off by default): recolour the Power, Varia, Gravity and Metroid suits with
  presets or hue, saturation and brightness per part, with a preview. The suits are recoloured from your own game files
  when the game starts; nothing is downloaded. Lights and glowing parts stay as the game draws them, and suit skins from
  mods keep their own colours. Cutscene close-ups use one helmet for the Power, Varia and Gravity suits: Close-up helmet
  follows picks whose colours it gets. Boss Rush probably still shows the game's colours (its maps carry their own copies
  of the suit textures).
- **A start that got stuck before the title screen now and then** (rare, no error message): on some starts the memory for
  textures was placed over the memory that holds the controllers' state, so the game saw no controller and kept asking for one.
- **Crash or freeze when reloading after a death** ([#153]), in rooms with a wall screen that plays a video (for example
  the two Chozo soldiers in Burenia), while a button is pressed: the game saw two connected controllers with the same
  input and kept opening the system's controller screen, which pauses every video. On a loading screen that could hit a
  video that was just being closed ("Unsupported instruction 00000000 at 0"). The game now sees one controller.
- **Rare crash on a loading screen** (seen after about 15 reloads in a row): the loading screen could make its own graphics
  buffers at the moment the game gave back those of the old room, and both changed the same list. That now goes one at a
  time. The game code is rebuilt once after the update.

### Fixes
- **Rare crash when a video starts** (title screen, cutscenes, Game Over): the game hands a closing video to two helper
  threads and frees it right after, which is only safe with the Switch's thread priorities. On a slow or busy PC a late
  helper used the freed video. The helpers now go first, as on the console, and a video is freed only when nothing uses it
  any more. All platforms; the game code is rebuilt once after the update.
- **Rare 1-3 second stall at a death or reload on Windows**: the option `serialize_media_threads` made the video threads
  take turns, and a turn held too long could keep the next video from starting. The freeze it was made for has another
  cause, fixed long ago, so the option is gone. Linux had it off already, for the same stall.
- **A video that never starts, with a 1.5-2.5 second stall** (rare, mostly at a death or reload): the game's video decoder
  read a value that nobody had set, and about once in a few thousand video starts it refused the first picture. The game
  then waited its full time-out. The value is set now. All platforms; the game code is rebuilt once after the update.
- **Glow staying on screen after leaving a room** ([#150]): with the Window picture shape and an internal resolution above
  1x, the bloom and lens flare of the first bright room (for example a save room) could stay on screen in every room
  after it. The glow now always comes from the current picture. Both renderers.
- **Anti-aliasing and shadows at the Window picture shape**: at most window sizes, TAA, DLAA, ambient occlusion and
  ReShade's depth did nothing on OpenGL. They work at every window size now. Mirror mode shifted the picture a little to
  the side there, on both renderers.
- **Spinning loading icon at 16:10, 21:9, 32:9 and other picture shapes**: its rings were stretched into ovals and wobbled
  (with the Window shape they also circled around the wrong spot). They are round and turn in place now, on loading
  screens and on the amiibo screen.
- **Black bars at 16:10 on the title screen, Samus Files, its pages and Game Over**: the background video was only as high
  as a 16:9 picture. At 16:10 and in tall windows it now fills the screen, cut a little at the sides instead of stretched.
  With "Story videos at 16:9" on, the story pages at 16:10 are as wide as the screen (they had bars on all four sides);
  off, they fill it. The GAME OVER text is no longer cut off at the top at 32:9 and in very wide windows. 16:9 and
  21:9 are unchanged.
- **Gallery artwork in its own shape**: an opened gallery picture was stretched at every picture shape except 16:9. It is
  shown whole in 16:9 now, with the menu background around it.
- **Menus and HUD at 16:10, 21:9 and 32:9 keep their 16:9 shape**, as they already did in the Window shape: icons, boxes
  and bars were squeezed at 16:10 and stretched wide at 21:9 and 32:9, with letters too large for them. At 16:10 the HUD
  lost the second number of three-digit missile counts ("275 /").
- **More fixes for the Window shape**: the credits no longer overlap in tall windows, the title and button prompts of the
  difficulty box (with Dread mode unlocked) are inside the box again, and the map's item count is no longer printed over
  the label under it. In wide windows the mission log's frame, the lines beside menu titles and the Boss Rush results
  stay in the middle.
- **Energy number cut off in Samus Files at 16:10**: the file select and the file page showed only the first digit of
  Samus's energy ("7" for 79). Menu text boxes are narrower at 16:10 but the letters are not, so the game split the
  number over two lines. Numbers and words that fit at 16:9 now stay in one piece in every menu.
- **Linux: install on another drive** ([#137], [#142]): first-time setup has an **Install folder** row, and the
  Play screen **Folders > MOVE**, to put the game on another drive or folder. Saves, settings and mods go with it;
  the old copy is removed only after the new one is checked, and the AppImage starts the game from the new folder.
  A drive that can't run programs (FAT32, `noexec`) or lacks space is refused before anything is copied.
- **In-game menu crash on Linux systems such as Bazzite or Fedora** ([#138]): opening the menu (F1 / Home) after
  starting from the Play screen crashed the game when none of the menu's usual fonts was installed. The menu now also
  finds Noto Sans and DejaVu Sans in Fedora's font folders.
- **Switch 2 controllers and back buttons** ([#64]): controllers (and sound on Linux) now use SDL3 3.4 with libusb, on
  Windows and in the Linux AppImage, so a Switch 2 Pro Controller works over USB without re-plugging. Back buttons (Switch 2 GR / GL, Xbox Elite and DualSense Edge paddles, Steam Deck R4 / L4 / R5 / L5) can
  press any button: Play screen, Controls > Back buttons. On Linux the controller's USB device must be writable: if it
  isn't, the Controls page says so and the log names the udev rule that allows it.
  SDL3 also knows newer controllers the old SDL2 2.30 did not, such as the 8BitDo Pro 3 in D mode ([#148]: "no
  controller found" in 0.7.0; X mode works there through XInput).
- **Confirm / back swap in conversations** ([#141]): with Controls > Confirm / back in menus set to Swapped, the
  bottom button now also turns the page in ADAM's and other conversations, as it does in menus.
- **Confirm / back swap after the credits** ([#141]): with the same setting, the title and Samus Files kept the normal
  buttons after finishing the game until a restart. They stay swapped now, and so do the credits and the clear screen.
- **Switch 2 Pro Controller X / Y swapped on Linux** ([#139]): with the controller on the Linux kernel's own Switch 2
  driver (Linux 7.4 and later) the face buttons followed their printed letters, so X and Y did each other's job. They
  now work by position, as on any other controller.
- **Ambient occlusion outlines on far backgrounds**: ambient occlusion no longer draws dark outlines around carvings and
  machinery far behind the play area (for example the statue rooms and boss arenas); nearby objects keep it.
- **Line down the middle of the screen on OpenGL** ([#33]): on NVIDIA cards some shiny surfaces were brighter on one
  side of the screen than the other, split by a vertical line at the centre. The OpenGL shaders now write one kind of
  multiplication so that NVIDIA's driver compiles it correctly. Native Vulkan was not affected.
- **Hologram screens flickering** ([#96]): where two hologram videos play at once (the E.M.M.I. zones), each screen
  sometimes showed a picture from the other video. Each video now always shows its own pictures. Both renderers.
- **Crash at start with a damaged translation file** ([#145]): a mod's language text file that the game can't read
  (for example one saved by a text editor, which turns its zero bytes into spaces) is no longer used, so the game
  starts with its own text instead of crashing. The log names the file.
- **TAA and ambient occlusion cheaper on the Steam Deck and other integrated GPUs**: ambient occlusion is worked out at
  half resolution with fewer samples, and TAA uses a lighter blend. On the Steam Deck at 1x with both on the game now
  runs about as fast as with both off. The picture stays close to before. TAA is a little cheaper on every GPU.
- **Cutscene picture and sound drifting apart** ([#81]): with cutscenes at the frame-rate limit, every hitch put the
  sound further ahead of the picture. The picture now follows the music at any frame rate.
- **Samus sinking through the floor after a Shinespark into a slope** ([#135]): when the Shinespark carried her past the
  top of the slope, the game put her slightly inside the floor there. She sank further during the run and the slide, and
  died past the tunnel in Dairon. She now lands on the floor.
- **Black block during Flash Shift on OpenGL** ([#46]): seen on Intel graphics. Checked on Iris Xe; the GT 1030 from the
  report was not available.
- **Lines and dots on characters on older AMD cards** ([#143], [#127]): Native Vulkan on RX 400 / 500 and Vega drew edges
  wrongly. Found and fixed from the reports' logs; no such card was available to confirm it.
- **Clearer message when a mod or cheat makes the game crash** ([#147]): it says what happened and lists the mods and
  cheats that were on.
- **AMD OpenGL driver crash, two possible workarounds** ([#12], [#39], [#49], [#55], [#71], [#152]): on AMD's Windows OpenGL
  driver the finished picture is now copied before it goes to the window, and shader loops have a lower limit. Not
  confirmed yet on the cards that crash (RX 7000 / RX 9000, Radeon 700M / 800M), so AMD cards still start on Native Vulkan.
- **Laptops with a GeForce and AMD graphics** ([#155]): the game could run OpenGL on the processor's Radeon instead of the
  GeForce and crash in AMD's OpenGL driver a few minutes in. It now asks for the GeForce, and if OpenGL
  still lands on the Radeon it starts on Native Vulkan, which picks the GeForce. Laptops with Intel graphics and a
  GeForce use the GeForce for OpenGL too. Not confirmed yet on such a laptop. Problem reports now name every graphics card
  and the one the game really used.
- **Crash logs say more**: a crash on Windows now logs the calls that led to it, the overlays and other programs' files
  loaded into the game, which program or driver started the thread that crashed, and how long the last frames took to
  show. If AMD's OpenGL driver crashed, the message says so and points to Native Vulkan. The log of the last run that
  crashed is kept as `Metroid Dread.crash.log` even after more starts, and **REPORT** adds it to the zip.
- **Shorter stalls on Intel integrated graphics** (OpenGL on Windows): Intel's driver compiles each shader pair at its
  first draws, which held up play for 0.2-0.3 s when a new scene started. Those pairs are now drawn once out of sight
  while the game boots, and a new scene's textures and models reach the driver in ways that don't make the game wait
  for each one. On an Iris Xe laptop the longest frame in play went from 0.2-0.3 s to 0.05-0.1 s, the four shorter ones
  are gone, and the title screen comes 1-2 s later. What is left of that frame is mostly the game's own work (two videos
  start in it). Other graphics cards run as before.
- **Shorter hitch when a video starts**: the small videos (hologram screens, ability demos, Game Over, loading screens)
  and the menus' files are read once in the background after the game starts, so the first time one plays the game no
  longer waits for the disk in that frame.
- **Saves are written safely**: when the game closes, the disk is full or the power goes in the middle of a save, the last
  complete save is still there at the next start. Files something else has changed since are left alone, and the other
  version is kept. The game also keeps automatic copies of earlier saves.
- **Settings are written safely**: a full disk or locked file no longer wipes them, a change made just before quitting is
  kept, and settings no longer get lost once the file holds more than 128.
- **OpenGL shader cache after an update**: updated installs translated all shaders again at every start, and the cache
  grew each time. Files of older versions are now removed.
- **A broken mod no longer stops the game code from being rebuilt**: a mod's unreadable `mod.json` is skipped or named in
  a clear message, and a rebuild works again once the mod is removed.
- **Setup never deletes your own RomFS files**, also when the base game's folder is the install's own data folder and an
  update folder is added.
- **Free-space check**: a rebuild asks for the space it needs (1 GB, not 3), and copies are checked with their real size.
- **Sound slowly falling behind the picture on Windows** in long sessions, and short cuts on some sound devices.
- **Sound comes back** after the only sound device is unplugged and plugged in again, or appears after the start.
- **Player 1 controller** is respected on Linux and the Steam Deck, and for Xbox controllers on Windows. It stays player 1
  after a Bluetooth dropout, only it vibrates, and while it is away every controller plays.
- **Controls are read every 4 ms at 60 FPS too**, so buttons react a little sooner. Windows no longer keeps searching for
  Xbox controllers that aren't there, which cost processor time.
- **DualSense rumble over USB** works again after the controller is unplugged and plugged back in.
- **Folder and mod names with any characters on Windows**: the game now finds its files in a folder with, for example,
  Japanese characters, and mods with accents in their name are applied.
- **AMD on Native Vulkan** ([#68]): the setting that is changed automatically after a graphics crash at start is changed
  back when it doesn't help or the driver is updated; it gives some cards a black picture.
- **Fast forward, slow motion and Freeze game** could, rarely, stop the game clock for good when pressed at the wrong
  moment, and did nothing any more once a video had been recorded with F7.
- **Randovania connection**: web pages and other programs that try the port are refused, and can no longer run
  anything in the game or cut off the tracker.
- **Particle effects**: a very large burst above 60 FPS can no longer run past the game's effect list and crash.
- **F11 and Alt+Enter are remembered**, and the menu shows the right state.
- **Save backups** report a file they could not read instead of storing it empty.
- **F7 (video) and F8 on Native Vulkan** no longer do nothing without a word.
- **TAA, ambient occlusion and DLAA** come back after graphics memory ran out once (for example in a 4x photo); they
  stayed off until a restart. DLAA on OpenGL no longer keeps the memory of earlier resolutions.
- **`performance.txt`** is written in the background, so a slow disk can't cause a stutter, and Native Vulkan writes it
  too.
- **Frame rate and Picture shape** texts fit their box in every language.
- **Photo mode** shows its controls on Native Vulkan even when the menu wasn't opened before, holds the game still at any
  frame rate, and saves pictures in folders with a very long path.
- **Check game files and rebuild** reads every installed game file again, names the damaged ones and builds all of the
  game code again. Setup also names a code file of the game that is missing or from another version.
- **Adding mods** no longer freezes the Play screen, and a newer version of a mod replaces the old one completely. A mod
  update that adds program code asks first. Two plugins in one mod keep separate settings, and a plugin that doesn't
  start leaves nothing behind.
- **Keys and buttons** let go in the in-game menu or in another window no longer stay held, and a very short tap of a
  movement key always counts at 60 FPS.
- **Sound follows a change of the output device** with 5.1 sound, and a room's echo no longer starts with the sound of the
  previous room.
- **Videos**: a damaged video file of a mod can't crash the game.
- **No first-time stutter on Native Vulkan**, also after a fresh install or a graphics driver update: everything the game
  draws in is now prepared at the start, worked out from the game's own materials and models instead of only from rooms
  a test had visited. This matters most on AMD cards on Windows, where a tour of the game still built up to 127 pieces
  during play. TAA, FSR, ambient occlusion, ray-traced ambient occlusion and smooth bloom are prepared in the background
  at the start too; they used to cost 0.15 to 0.35 s in the first gameplay frame. The first start with an empty driver
  cache prepares for a few seconds longer.
- **Force VSync** applies at once on Native Vulkan and Vulkan output, and **Smooth bloom** goes on after the resolution is
  changed on Native Vulkan.
- **165 FPS** is a frame rate choice. A value written by hand in the settings file shows as "Custom" and stays.
- **Messages in the menu's language**: errors and notices of updates, mods, saves, Steam and photo mode too.
- **Speedrun timer and Discord status**: a second run in the same session no longer starts with a wrong split, and
  turning the Discord status on during play shows the right area and time at once. Discord no longer
  mixes up Escue and Golzuna.
- **Cheats**: a file with a malformed line can't damage the game's memory.
- **Add to Steam** changes nothing when Steam's shortcut list can't be read. On Linux, Undo works after the AppImage was
  renamed, and the AppImage needs glibc 2.35 or newer (SteamOS 3.5, Ubuntu 22.04), not 2.38.
- **60 FPS in a window on Intel graphics** (OpenGL, Windows): the automatic V-Sync added in 0.7.0 held the game at about
  33 FPS in a window on an Iris Xe laptop. It now applies only in fullscreen; in a window, Windows itself prevents tearing.
  Force VSync slowed a window down there too.

## 0.7.0 (2026-12-13)

### Menus and controls
- **Menus in every language the game has** ([#123], [#128]): the Play screen and the in-game menu follow the game's
  language (Display > Language, or a menu language of their own): Japanese, Simplified and Traditional Chinese, Korean,
  Russian, French, Spanish (Spain and Latin America), German, Italian, Dutch and Brazilian Portuguese. Chinese,
  Japanese and Korean use the fonts Windows or Linux already has; without one the menus stay in English.
- **Controller buttons per action** ([#129]): Controls > GAME BUTTONS lists each action (Jump, Shoot, Missile Mode,
  Grapple Beam, ...); SET takes the next button pressed; RESET goes back to the default buttons and APPLY matches the
  Xbox face letters. The game's menus keep Confirm / Back on the usual buttons unless **Remapped buttons in menus too**
  is on. The game's button icons show the buttons as remapped.
- **Mod store**: Mods > GET MODS lets you browse, search and install Metroid Dread mods from GameBanana. Nothing is
  fetched until the store is opened.
- **Free camera turns all the way around** (Cheats): hold L3 and use the right stick to turn the camera around what it
  looks at or tilt it; ZR moves it closer, ZL farther; turning the cheat off brings the game's camera back. Installs
  rebuild their game code once.

### New

Contributed by [@simonwjackson](https://github.com/simonwjackson) ([#103] to [#116], [#119] to [#130]). All new options are off by default.

- **Volume per type of sound**: Music, Fanfares, Ambience and Effects/voices rows ([#103]); **Mono** on the Speakers
  row ([#104]).
- **Controls**: the right stick's own dead zone and sensitivity ([#105]), hold-to-toggle ([#106]) and auto-repeat
  ([#107]) for any button.
- **Every setting as a one-launch `--key=value` flag**, plus `--help` ([#108]).
- **Start in the newest save**: `continue=1` or `--continue` ([#109]). Installs rebuild their game code once.
- **Skip any cutscene: By themselves**, a third choice that skips without holding a button ([#110]).
- **Picture**: colour filter for colour-blind players ([#111]), brightness and contrast ([#112]), flash damping that
  limits full-screen flashes ([#113]).
- **Live button icons**: prompts follow the connected controller and the remapped buttons, no icon pack needed
  ([#114], [#116]).
- **Picture shape: Window**: the picture takes the window's own shape at start; wider windows show more at the
  sides, taller ones more above and below ([#119]). Story videos fill a tall window's width ([#120]); the HUD, menus
  and dialogs keep their 16:9 shape at the window's edges ([#121]); every GUI screen is classed for window shapes,
  with a test ([#122]). Restart after resizing. Installs rebuild their game code once.
- **Game speed**: slow motion from 50% to 100%, the sound keeps its pitch; **fast forward only while held** (Tab or
  L3+R3) ([#124]).
- **Damage taken**: Half, Normal, Double or Quadruple, on the Cheats page ([#125]). Installs rebuild their game code
  once.
- **Companion hook** for second-screen apps: read-only game state through a module you install yourself in
  `Metroid Dread_data/companion/` (Linux only for now); without one nothing is loaded ([#126]).
  Guide: [Companion hook](docs/companion-hook.md).
- **A folder flag for each kind of file**: `--saves-dir`, `--settings-dir`, `--cache-dir`, `--logs-dir`,
  `--game-dir`, `--runtime-dir`, `--user-dir` (also as `SWR_*_DIR` variables) and `--paths`. Nothing moves unless a
  flag or variable is set ([#130]).

### Code mods
Contributed by [@anarqz](https://github.com/anarqz) ([#118]), for mods such as online co-op.
- **Plugin API for code mods** (Windows `.dll`, Linux `.so`): a mod in `Metroid Dread_data/mods/<mod>/plugin/` can hook
  game functions it names in its `mod.json`, filter the controller, add its own tab to the in-game menu, draw on the
  HUD, show notices and hold prompts, and use images. Nothing loads without such a mod. Header:
  `runtime/plugin/swr_plugin.h`, example: `tools/plugin/example_plugin.c`. A mod with hooks makes the Play screen
  rebuild the game code once; without one the game code is the same as before.
- **Mods page**: a page per mod with its options, update channel, What's New, About and **Found a bug?** (packs the
  mod's and the game's logs into a zip and opens a prefilled GitHub issue; nothing is sent by itself). Mods that name
  their GitHub repository get an **UPDATE** button; checks follow "Check for a new version when this screen opens".
- **Importing a code mod**: Add a .zip / Add a folder take a mod with a `mod.json`; a mod with program code lists its
  files and asks first.
- **Controller on-screen keyboard** for text fields in the menus, and the right stick scrolls the menus.
- **Menus use the game's buttons** (Controls > MENUS, off by default): Confirm / Back and the prompts follow the game's
  layout and icons.
- After a crash the error box offers to report it: the logs are packed into a zip and a prefilled GitHub issue opens.

### Keyboard and mouse
- **Keyboard keys in the game's prompts**: while you play with the keyboard or mouse, the button prompts show your keys
  (Controls > Keyboard) instead of controller buttons; a controller button switches them back. On by default
  (Controls > Show keyboard keys in prompts) ([#94]).

### Fixed
- **Starting through RecompLauncher when the game code needs a rebuild** (after an update or a code mod): the game
  now starts by itself once the rebuild is done, instead of waiting on the Play screen for another click.
- Code mods are told the installed version (`runtime_version`, "0.7.0"); release builds reported "dev".
- **Elevators, trains and loading screens at the frame-rate limit with no cap too:** with no FPS cap they stayed at
  60; now they run as fast as they draw, as they already did at 90-240 caps. The option is now called "Elevators and
  loading screens at the frame-rate limit". Loading takes as long as before.
- **Slow motion at any frame rate** ([#85], [#80], [#21]): above 60 FPS the E.M.M.I. counter and slide now run at
  your frame cap instead of dropping to 60 while they last, and the slide still gets Samus clear. The small
  doors the E.M.M.I. crawls through in cutscenes open again above 60 FPS ([#96]). Installs rebuild their game code
  once.
- **Randovania's Export Game output imports directly** ([#117]): the folder Randovania's Export Game button writes
  (or a zip of it) is a seed in Mods & Texture Packs, and seeds already imported as plain mods switch to seed
  mode by themselves ("invalid game version" before). The files it lists in `replacements.json` are read from the
  seed, as Randovania's Exlaunch module does on a Switch. Separate save slots no longer refuse the import. Installs
  rebuild their game code once. Guide: [Randovania seeds](docs/RANDOVANIA.md).
- The mouse cursor shows in the Esc / F1 menu in fullscreen ([#99]).
- **Xbox and PlayStation button icons in every language**: the icon packs only cover the Latin font, so Chinese,
  Japanese, Korean and Russian text and the Portuguese translation kept the Switch icons. The runtime now draws the
  chosen pack's icons into the font those texts use ([#97], [#41]). Live button icons and keyboard keys also find
  the right font in those languages.
- **The game starts on Windows N and KN editions**: Windows refused to open it without the Media Feature Pack. Only
  F7 recording needs Media Foundation now.
- **No more "Not responding" at start**: the controller search, which takes many seconds on some PCs, no longer
  freezes the Play screen, and it no longer runs a second time after PLAY.
- **One window from the Play screen to the game**: no second window, no second switch to fullscreen, focus stays.
- **OpenGL start**: loading the shader cache before the game starts is limited to 4 seconds (it took 22-45 s with
  AMD's OpenGL driver); the rest load when first used. The window title shows the progress.
- **On Intel graphics, V-Sync turns on by itself when the frame cap fits the screen, so laptops no longer tear**
  (OpenGL). Other graphics cards pace as before.
- A frame of a background computer-screen video could flash on the title or Game Over screen.
- **Video playback**: the colour conversion of each video picture costs 5-6x less CPU time (same pictures).
- **Icon packs (Xbox / PlayStation buttons) now also work with the Portuguese (Brazil) translation** ([#41]): both
  replace the same font picture; the translation's now gets the pack's button glyphs.
- **Shader preparation shows in the game picture**: "Preparing shaders" with a bar, on OpenGL and Native Vulkan, so a
  first start in fullscreen no longer looks like a black screen.
- **Starting through RecompLauncher** ([#136]): the game no longer asks Windows for 3.7 GB more memory than it uses at
  start, and when Windows refuses memory it tries again, then shows a clear message instead of hanging until Windows
  closes it.
- **Native Vulkan on AMD's Windows driver**: no black picture or lost device after the vertex input mode changed
  between versions (the driver reused shaders it had cached for the other mode) ([#102]).
- **Native Vulkan on AMD's Windows driver** ([#68], [#69]): vertex strides are fixed in each pipeline instead of set per
  draw, as other emulators do on that driver; square texture arrays are only made cube-compatible when they hold whole
  cubes; the compiled pipelines are kept between starts (the driver kept none, so every start compiled them again).
- **Native Vulkan on AMD and Intel**: no dark lines on object edges in shadow filtering (texture gathers round as on the
  Switch's GPU), and no undefined colours in render targets a shader doesn't write.
- **Native Vulkan on older AMD drivers** (Vega integrated graphics): no dots along triangle edges on Samus or lines
  across minimap rooms ([#127]).
- **Linux, Native Vulkan on Mesa 26.3.0 / 26.3.1** (RADV): no crash at the first draw that writes depth from a fragment
  program ([#131]). A crash on the recording thread now names the Vulkan call.
- **Linux**: the runtime builds with GCC 14 and newer ([#133]); button-icon packs added by hand (any folder name, a
  `RomFS` folder) are found, and GET installs them ([#134]).

## 0.6.1 (2026-12-04)

### New
- **Updater that keeps working**: after UPDATE the game restarts and rebuilds its code by itself; an update cut short
  (closed game, power loss) is finished at the next start; a dropped download continues where it stopped; a damaged
  download or a nearly full disk gives a clear message and changes nothing; REPAIR puts back missing files. Settings,
  logs and saves are never replaced.
- **Menus with a controller** (Play screen and in-game menu): left/right moves between side-by-side buttons, lists
  wrap around, ZL/ZR page through long lists, holding left/right speeds up sliders; RESUME is now RETURN TO GAME and
  + also returns to the game. Options are grouped the same way in both menus.
- **Mouse buttons** can be bound in the keyboard map ([#95]).

### Fixes
- Game crash at start when a RomFS file can't be read: now a clear message saying which files ([#86]).
- Native Vulkan: F11 / resizing the window no longer crashes with the FPS counter, FXAA, sharpening or HDR on.
- Parries above 60 FPS: the hit pause stays at your frame cap (it dropped to 60); the E.M.M.I. slide still runs at 60.
- Linux: the window is named "Metroid Dread" and groups with the game's icon.

## 0.6.0 (2026-11-27)

### New
- **Randovania 2.1.0 single-player seeds** ([#77]): import through Mods & Texture Packs, pick a seed on the Play screen
  or in the in-game menu (restarts the game); each seed has its own saves. Patch definitions from Open Dread Rando.
- **Resolution presets** 720p to 8K, plus SCREEN; internal resolution up to 9.6x, capped to the GPU's memory above 4x.
- **21:9 and 32:9 are no longer experimental**: a Hor+ view that shows more to the sides at the same height as 16:9
  ([#19]).
- **30 and 40 FPS caps** for handhelds ([#39]).
- **Story videos keep their 16:9 shape** at 21:9, 32:9 and 16:10 ([#88]).
- **Cheats page** on the Play screen: built-in cheats (infinite energy and ammo, E.M.M.I. counter always succeeds,
  moon jump), Atmosphere cheat files with what each one can do, import from a file or folder ([#70]).
- Infinite energy and ammo show the infinity sign on the HUD.
- **Infinite Aeion** cheat: Phantom Cloak, Pulse Radar and Flash Shift never drain the gauge.
- **Free camera** cheat: the right stick moves the camera around (hold L3 to move it closer or farther); turning it off
  brings the camera back.
- In-game menu: cheats have their own CHEATS tab, and Gameplay > Startup can skip the Play screen ([#83]).
- **D-pad movement** option ([#79]).
- Setup names the compiler it uses.

### Fixes
- TAA no longer makes textures jitter when shooting; ambient occlusion no longer draws a line at Samus's height or
  copies textures. TAA and AO are no longer experimental ([#5]).
- Energy recharge station crash ([#73]).
- 16:10: the camera keeps following Samus ([#83]).
- Esc reopens the in-game menu reliably ([#78]).
- Above 60 FPS, slow-motion moments (the E.M.M.I. counter and slide) are paced at 60 from their first frame, so they
  no longer fail ([#85], [#80], [#21]).
- Stick snap-back filter catches fast bounces and lets full-tilt turns through ([#54]).
- Loading screens and cutscenes run at the frame rate however the game is started.
- After a rebuild, the Play screen no longer asks to rebuild again.
- Videos decode on several threads on Windows: the Game Over and title videos start without a dropped frame, and the
  boot video's pictures are decoded correctly (some came out wrong before).
- Above 60 FPS, the acid enemy's acid balls no longer stay on the ground and flood the screen with splashes: they burst as
  at 60, and the fight holds 120 / 240 FPS (it dropped to 75-100).
- Native Vulkan on GPUs without dynamic vertex input (AMD's driver): the game's pipeline list now builds the pipelines
  draws use at the start, so far fewer stutters the first time a scene appears.
- Native Vulkan on AMD's Windows driver: dynamic vertex input off by default (black picture on an RX 6700 and AMD
  handhelds), and no crash when TAA starts ([#68]).
- A renamed copy of the game EXE uses the game's own settings, saves and game code ([#68]).
- Native Vulkan: SHFL within a pixel quad runs as a quad operation (ScarletNX 3963d78b), which fixes Samus's plug-in
  animation on AMD's driver; with dynamic vertex input the vertex layout is set before the buffers are bound.
- Controller vibration no longer buzzes forever after the first Omega Blaster, and stops when the game closes or is in
  the background; holding a button fast-forwards videos at 2x at any frame rate ([#93]).
- Title screen: releasing A as the intro ends no longer leaves the game stuck.
- Hologram screens show their own video ([#74]).
- Esc reopens the in-game menu after it was closed with Esc ([#91]).
- Setup works from a folder with accented letters ([#89]).
- Fast loading waits for a loaded save on Windows too (it could stall the title).
- Fewer texture re-uploads and video conversions at high frame rates.
- Linux: crash logs name the runtime thread and list its calls ([#45]).

## 0.5.10 (2026-11-19)
- AMD Radeon cards start on Native Vulkan; Native Vulkan fixes for AMD ([#68], [#69]).
- PLAY rebuilds outdated game code before starting ([#75]).
- Update buttons no longer share an ID ([#72]); offer of the faster Clang compiler for older installs ([#67]).

## 0.5.9 (2026-11-12)
- New: amiibo ([#63]), NVIDIA DLAA, TAA and ambient occlusion ([#5]), ReShade depth, shadow resolution, bloom options,
  stick sensitivity ([#35]), snap-back filter ([#54]), in-game menu on Native Vulkan, Esc opens the menu ([#38]),
  HD rumble, cutscenes and loading screens at the frame-rate limit, mod videos at any size ([#31]), RecompLauncher,
  Native Vulkan on Linux.
- Faster: Clang setup, Native Vulkan pipeline list and yuzu cache import, 240 FPS on OpenGL, heavy scenes on OpenGL.
- Fixes: Z-57 at 16:10 ([#56], [#59]), ultrawide pop-in ([#61]), map panning ([#53]), minimap ([#52]), ADAM's room audio
  ([#34], [#36]), acid enemy at high frame rates, game FXAA off by default, setup compiler errors ([#57]), small windows
  ([#48]), Linux screen dimming ([#50]) and dead zone ([#40]), Steam Deck pacing and audio.

## 0.5.0 (2026-10-30)
- Linux build and AppImage ([#3], [#22]), keyboard remapping ([#25], [#14]), menu button swap ([#13]), 5.1 audio ([#28]),
  cheats ([#11]), 32:9 ([#27]), Brazilian Portuguese fan translation ([#15]), 90 FPS.
- Fixes: no sound on some PCs ([#16]), AMD crash after loading a save ([#12], [#7]), Windows display scaling ([#17]),
  acid enemy crash, keyboard L3/R3 ([#32]), Chinese text ([#30]), rumble ([#20]).

## 0.4.0 (2026-10-24)
- REPORT button, previous log kept, crash logs name the file that crashed, Native Vulkan shaders prepared at start.
- Portuguese setting no longer breaks the menus.

## 0.3.1 (2026-10-24)
- Setup stuck at 22%, cutscene music cut halfway, first-time effect stutter, slow OpenGL fallback.

## 0.3.0 (2026-10-23)
- One-click updates with undo, AUTO-SET, sharpening; setup finds dumps a few folders down.

## 0.2.0 (2026-10-23)
- Skip cutscenes, FPS counter, Add to Steam, program icon, mouse aim; even 30 FPS cutscenes, 4x lighting, reverb.

## 0.1.0 (2026-10-22)
- First preview: setup, Play screen, in-game menu, OpenGL and Native Vulkan.

[#3]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/3
[#5]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/5
[#7]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/7
[#8]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/8
[#9]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/9
[#11]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/11
[#12]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/12
[#13]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/13
[#14]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/14
[#15]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/15
[#16]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/16
[#17]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/17
[#19]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/19
[#20]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/20
[#21]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/21
[#22]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/22
[#25]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/25
[#27]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/27
[#28]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/28
[#30]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/30
[#31]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/31
[#32]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/32
[#33]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/33
[#46]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/46
[#34]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/34
[#35]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/35
[#36]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/36
[#38]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/38
[#39]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/39
[#40]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/40
[#45]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/45
[#48]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/48
[#49]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/49
[#50]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/50
[#52]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/52
[#53]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/53
[#54]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/54
[#55]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/55
[#56]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/56
[#57]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/57
[#59]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/59
[#61]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/61
[#63]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/63
[#67]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/67
[#68]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/68
[#69]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/69
[#70]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/70
[#71]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/71
[#72]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/72
[#73]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/73
[#74]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/74
[#75]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/75
[#77]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/77
[#78]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/78
[#79]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/79
[#80]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/80
[#81]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/81
[#83]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/83
[#85]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/85
[#88]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/88
[#89]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/89
[#91]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/91
[#93]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/93
[#86]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/86
[#94]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/94
[#95]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/95
[#96]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/96
[#99]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/99
[#97]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/97
[#41]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/41
[#103]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/pull/103
[#104]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/pull/104
[#105]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/pull/105
[#106]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/pull/106
[#107]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/pull/107
[#108]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/pull/108
[#109]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/pull/109
[#110]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/pull/110
[#111]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/pull/111
[#112]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/pull/112
[#113]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/pull/113
[#114]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/pull/114
[#116]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/pull/116
[#119]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/pull/119
[#120]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/pull/120
[#121]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/pull/121
[#122]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/pull/122
[#124]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/pull/124
[#125]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/pull/125
[#126]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/pull/126
[#130]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/pull/130
[#118]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/pull/118
[#117]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/117
[#102]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/102
[#123]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/123
[#127]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/127
[#128]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/128
[#129]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/129
[#131]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/131
[#133]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/133
[#134]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/134
[#135]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/135
[#136]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/136
[#137]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/137
[#138]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/138
[#139]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/139
[#141]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/141
[#142]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/142
[#143]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/143
[#144]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/144
[#145]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/145
[#146]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/146
[#150]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/150
[#151]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/151
[#152]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/152
[#153]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/153
[#155]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/155
[#164]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/164
[#165]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/165
[#166]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/166
[#168]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/168
[#170]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/170
[#43]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/43
[#175]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/175
[#169]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/169
[#171]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/171
[#156]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/pull/156
[#157]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/pull/157
[#158]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/pull/158
[#154]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/154
[#148]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/148
[#64]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/64
[#147]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/147
[#172]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/172
[#174]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/174
[#176]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/176
[#179]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/179
[#180]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/180
[#182]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/182
[#173]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/pull/173
[#177]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/177
[#178]: https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/178
