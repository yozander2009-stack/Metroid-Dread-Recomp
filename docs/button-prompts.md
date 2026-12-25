# Button prompts: every place the game draws a button

The reviewed list of the places where Metroid Dread 2.1.0 draws a controller button. The last column says what the
live button icons (`live_button_icons=1`, runtime/prompts.c, a separate change) do with each site.
`work-profiler/test_button_prompts.py --romfs <romfs>` fails when the game's files have a button site that is not
listed here, and, once runtime/prompts.c exists, when the table and its list of redrawn glyphs disagree.

With the live icons on, each redrawn icon resolves in four steps: the console button the game names, then the
physical position bound to it (`controller_map`, and A/B exchanged in menus with `menu_buttons=swap`), then that
position's icon in the family of the controller in use (`button_icons`; Automatic = SDL's controller type of the pad
the game reads). Nintendo icons are the game's own glyphs. Xbox and PlayStation icons are drawn in code from the
game's own glyph shapes and font; no icon art ships with the runtime.

## Text glyphs

The game's texts (`system/localization/*.txt`) name buttons with the characters U+1800 to U+1841. The glyph table
(`system/fonts/symbols/<lang>_glyphtable.buct`) maps each to a cell of the language's font atlas
(`textures/system/fonts/textures/<lang>_atlas.bctex`, cells in `system/fonts/<lang>_32.bfont`). The runtime redraws
the cells in the game's GPU copy of the atlas, so a prompt that is already on screen changes with it. This covers
dialogs, menus, the map, tutorials, loading tips, the Samus menu and every language.

A language has one font file per text size, and each size has its own cells in the same atlas. Of the other sizes only
`occ_20.bfont` has buttons: a small L and R. The game's `digital_small` text style uses that font in every language, also
in those with a font set of their own, so the runtime redraws both the language's atlas and `occ_atlas`.

| Glyph | The game draws | Live button icons |
|---|---|---|
| U+1800 | A (disc) | redrawn: face button |
| U+1801 | B (disc) | redrawn: face button |
| U+1802 | X (disc) | redrawn: face button |
| U+1803 | Y (disc) | redrawn: face button |
| U+1804 | L (tab) | redrawn: shoulder |
| U+1805 | R (tab) | redrawn: shoulder |
| U+1806 | ZL (tab) | redrawn: shoulder |
| U+1807 | ZR (tab) | redrawn: shoulder |
| U+1808 | SL (Joy-Con side, no text uses it) | kept: no SL on other controllers |
| U+1809 | SR (Joy-Con side, no text uses it) | kept: no SR on other controllers |
| U+180A | - (bare) | redrawn: View / Create, bare |
| U+180B | - (disc, no text uses it) | redrawn: View / Create, disc |
| U+180C | + (bare) | redrawn: Menu / Options, bare |
| U+180D | + (disc, no text uses it) | redrawn: Menu / Options, disc |
| U+180E | Capture (no text uses it) | kept |
| U+180F | HOME (system error texts) | kept: the Switch's own HOME menu |
| U+1810 | d-pad up (disc) | redrawn only when remapped (d-pad looks alike) |
| U+1811 | the four face buttons (no text uses it) | kept |
| U+1812 | d-pad right (disc) | redrawn only when remapped |
| U+1813 | d-pad left (disc) | redrawn only when remapped |
| U+1815 | d-pad down (disc) | redrawn only when remapped |
| U+1816 | d-pad right (no text uses it) | redrawn only when remapped |
| U+1817 | d-pad (no text uses it) | kept |
| U+1818 | d-pad up (no text uses it) | redrawn only when remapped |
| U+1819 | d-pad left (no text uses it) | redrawn only when remapped |
| U+181A | d-pad down (no text uses it) | redrawn only when remapped |
| U+181B | d-pad left/right (no text uses it) | kept |
| U+181C | d-pad up/down (no text uses it) | kept |
| U+181D | left stick | kept: sticks look alike |
| U+181E | left stick, turn (no text uses it) | kept |
| U+181F | left stick, turn (no text uses it) | kept |
| U+1820 | left stick press (no text uses it) | redrawn only when remapped |
| U+1821 | right stick (no text uses it) | kept |
| U+1822 | right stick, turn (no text uses it) | kept |
| U+1823 | right stick, turn (no text uses it) | kept |
| U+1824 | right stick press | redrawn only when remapped |
| U+1825 | stick (no text uses it) | kept |
| U+1826 | stick, turn (no text uses it) | kept |
| U+1827 | stick, turn (no text uses it) | kept |
| U+1828 | stick press (no text uses it) | kept |
| U+1829 | small down arrow (not a button) | kept |
| U+182A | A, large (no text uses it) | redrawn: face button |
| U+182B | no glyph (missing-glyph box) | kept |
| U+182C | no glyph (missing-glyph box) | kept |
| U+182D | no glyph (missing-glyph box) | kept |
| U+182E | L, small (`occ_20`: beside the page number of the loading tips, put there by the game's code) | redrawn: shoulder |
| U+182F | left stick, small | kept: sticks look alike |
| U+1830 | left stick press, small | redrawn only when remapped |
| U+1831 | no glyph (missing-glyph box) | kept |
| U+1832 | R, small (`occ_20`: beside the page number of the loading tips, put there by the game's code) | redrawn: shoulder |
| U+1833 | no glyph (missing-glyph box) | kept |
| U+1834 | right stick press, small | redrawn only when remapped |
| U+1835 | no glyph (missing-glyph box) | kept |
| U+1836 | no glyph (missing-glyph box) | kept |
| U+1837 | ZL, small | redrawn: shoulder |
| U+1838 | ZR, small | redrawn: shoulder |
| U+1839 | small up arrow (not a button) | kept |
| U+1840 | up arrow (not a button) | kept |
| U+1841 | down arrow (not a button) | kept |

## Other sites

| Site | Where | The game draws | Live button icons |
|---|---|---|---|
| gui/textures/texturetext_a.bctex | sprite `A_ALT` in gui/scripts/sprites_texturehudopaque.lc | an A button, 32x32 | nothing to do: that sheet's own texture (gui/textures/texturehudopaque.bctex) is in neither the 2.1.0 RomFS nor a pack, and no composition or text names `A_ALT`. With the icons on, the runtime logs any button picture the game reads |
| gui/textures/nxcontrols.bctex | Options > Controls (gui/scripts/controlsmenucomposition.bmscp, sprites_nxcontrols.bmsss) | a drawing of the Switch with lines to the button labels | kept: the labels are text glyphs and follow; another controller's drawing would be new art, with the lines moved to its buttons |
| `{Sprites:Y }` | GUI_MAPMENU_LABEL_ICON_LIST (map menu, "ICON LIST") | a Y sprite inside the text | not redrawn, not seen yet: the map offers its icon list only once it has icons (Y is greyed out at the start of the game), and no sprite script in the RomFS is named `Sprites` |
| `{Sprites:LOCKED }` | GUI_DIFSELECTOR_GAMEMODE_HARD_LOCKED (difficulty select) | a lock, not a button | nothing to do |
| gui/textures/texturetext_*.bctex, other than texturetext_a | no GUI script names them | button pictures, unused | nothing to do |
| system/video/**/*.webm | ability, story, loading, title and hologram videos | no button prompts in the 28 ability videos (the ones that show play, sampled every 2 s); the story, loading, title and hologram videos were not sampled | nothing to do |
| "Hold - to skip" | the runtime's own prompt (gpu_gl.c skip prompt, snxvk hdr.c), skip_cutscenes and skip_rides | the game's - disc | redrawn: the button that now does -, as a disc (prompts_icon_rgba) |
| Play screen and F1 menu | dread_ui (launcher_prompts) | the runtime's own prompts | upstream's own choice, unchanged |

## Not covered

- On Linux the runtime reads one controller, the first connected one; Automatic follows that controller and changes
  when it is unplugged and another is read. On Windows it follows the pad that last sent input.
- A remap in the Switch's system settings does not exist here; `controller_map` is the only remap.
- The keyboard has no icon set: with a keyboard the icons stay those of the last controller.
