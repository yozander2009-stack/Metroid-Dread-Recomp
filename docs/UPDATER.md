# How updates work, and the rules that keep them working

The Play screen updates the game from this project's GitHub releases (Windows: `runtime/dread_ui/fe_update.cpp`,
Linux AppImage: `fe_update_linux.cpp`). This page lists what can go wrong and what handles it, and the rules every
release must follow so that copies installed years ago can still update.

## What a release publishes

| asset | read by |
|---|---|
| `update.txt` | every Windows updater since 0.2 (`releases/latest/download/update.txt`) |
| `update-<version>.zip` | the files `update.txt` lists as `file` lines |
| `clang-<version>.zip` | the compiler (`extra` / `xfile` lines), fetched only where it is missing or damaged: by setup (`dread/get_clang.py`), and by the updaters of 0.5.10 to 0.8.0 |
| `Metroid_Dread-x86_64.AppImage`, `update-linux.txt` | Linux updaters |
| `update.txt.sig`, `update-linux.txt.sig` | only once the project has a signing key: see [Signed updates](#signed-updates) |

`make_release.py release` writes the Windows ones, `linux/make_appimage.sh` the Linux ones. A release without them is invisible to installed copies, and one without
`clang-<version>.zip` can't be compiled by copies that have no Clang yet.

## Rules for every future release

1. **The `update.txt` line formats are frozen**: `version`, `tag`, `package NAME SHA SIZE`, `file SHA SIZE PATH`,
   `extra`, `xfile`. New information goes into new keywords: every updater skips lines it does not know.
2. **Keep `update.txt` under 900 KB.** Updaters of 0.5.9 to 0.6.0 refuse anything over 1 MiB, and would never update
   again. `make_release.py` stops the release when it is too big. (0.6.1+ accept 16 MB.)
3. **A release must stay installable by plain file replacement**, because 0.5.9-0.6.0 updaters can do nothing else.
   Anything more (moving saves, deleting old files, migrating settings) belongs in the new EXE's first start, never in
   the update step.
4. If a release ever cannot follow rule 3, set `MANIFEST_UPDATER` in `make_release.py` above 1: 0.6.1+ updaters then
   show "download it from its page" instead of installing. Older updaters skip the line, so publish such a release
   only after a stepping-stone release (that follows rule 3) has been out for a while.
5. Unpublishing a release: turn it into a draft **and** mark the previous one Latest, or `releases/latest/download/*`
   answers 404 and every updater says "no update information on the server yet". Updaters only ever move to a
   newer version, so copies that already took the unpublished one are not downgraded.
6. **Make every release in a new folder.** `make_release.py` refuses a folder with anything the game writes
   (`*.ini`, logs, `_data`, game code, caches): in an update it would replace every player's own. The 0.6.1+
   updater skips such paths too, but 0.5.9-0.6.0 updaters would install them.
7. The game code is rebuilt whenever any recompiler file differs from what built it (below), so a release never
   has to say "a rebuild is needed".
8. **Once a signing key is in use, every release is signed**, with a key the installed copies know
   ([below](#signed-updates)). An unsigned one reaches nobody through the updater.

## Signed updates

`update.txt` and `update-linux.txt` name every file with its SHA-256, so whoever can change a release can change both.
A signature closes that gap: `update.txt.sig` holds an Ed25519 signature over the exact bytes of `update.txt`, made with
a private key that is never on GitHub, and the updaters hold the public key (`UPDATE_KEYS` in
`runtime/dread_ui/fe_sign.h`). They check it before they read anything in the list. A missing or wrong signature shows
"This update isn't signed correctly", and nothing is downloaded or replaced.

**Both public keys are empty now: updates are not signed, and nothing is checked.** Turning it on, once:

1. `python dread/sign_update.py keygen` writes the private key to `~/.metroid-dread-recomp/update.key` (or to a file named
   after `keygen`; never inside a repository) and prints the public key. It never overwrites a key.
2. Copy that file to a second, offline place. **Without it no installed copy with a public key takes an update again**,
   and players would have to download the next release by hand. Whoever else has it can sign updates.
3. Put the public key into the first slot of `UPDATE_KEYS`, commit, and build the release from that. Copies with an
   older version install this first release as before (they check no signature); it checks all later ones.

For every release from then on:

1. `make_release.py release` signs `update.txt` by itself and stops when the private key is missing, is another key, or
   the EXE was built without the public key. `SWR_UPDATE_KEY` names a key file in another place.
2. `linux/make_appimage.sh` signs `update-linux.txt` when the private key is on that machine and says so when it is not.
   Then copy `update-linux.txt` to the machine with the key and run `python dread/sign_update.py sign update-linux.txt`.
3. Before publishing: `python dread/sign_update.py verify update.txt update-linux.txt`, on the files as they will be
   uploaded. Opening and saving a list, or changing its line ends, breaks the signature: sign again.
4. Upload both `.sig` files with the other assets while the release is still a draft: a list that is public before
   its `.sig` shows players the error above.

**Replacing a key:** make the new one (`keygen` with another file name) and put its public key into the free slot. Sign
that release with the old key or with both: copies that only know the old one must still accept it. Until the old copies
no longer matter, sign with both (`SWR_UPDATE_KEY` with two files, separated as in `PATH`, or `--key` twice): the `.sig`
then has two lines and one good line is enough. Empty the old slot in a later release. If the private key got into other
hands, do the same at once, with the old slot emptied in that very release, and tell players: copies that still know the
old key accept whatever it signs.

What a signature does not cover: the first download of the game, and an older release offered again. That one is
correctly signed, but updaters only move to a newer version, so it can only hold an update back.

`work-profiler/test_update_sign.py` checks the signing tool, the check in C and both updaters, with throw-away keys.

## What protects an install

| failure | what happens now (0.6.1+) |
|---|---|
| list changed by someone else | once a signing key is in use: refused before anything in it is read (above) |
| download stops (network) | retried 3 times, continuing where it stopped (HTTP range); a download from a stopped install is reused at the next attempt |
| damaged download | checked against the package SHA-256 and every file's SHA-256 before anything is replaced: "nothing was changed" |
| not enough disk space | checked first (package + unpacked size + 64 MB): clear message, nothing changed; a failed unpack (tar's exit code) is reported, not taken for a bad package |
| install fails half way | the files already replaced are put back (as before) |
| install **stopped** half way (window closed, power cut) | `update_journal.txt` + `update_tmp\`: the next start moves in what is still waiting, into the same backup folder (Undo stays complete), and restarts into the new EXE if it was among them |
| game code older than the recompiler | `setup.ok` lists every recompiler input with its SHA-256 (`inputs`) and the code file's size; any difference, a setup.ok from 0.6.0 or older, or a code file of another size means the game code is rebuilt **by itself** at the next start (progress page, then back to Play) |
| rebuild stopped half way | the game code is linked to `*_code.dll.new` and swapped in at the end, `setup.ok` written last (atomically): a stopped rebuild leaves the old code whole and the next start rebuilds again |
| an update with a new EXE | restarts into it by itself (no RESTART click); the new EXE then rebuilds if needed |
| files deleted or quarantined | the update check finds files of the installed version missing or of another size and offers **REPAIR** (the same version's package) |
| compiler missing or damaged (Windows) | setup compares `recompiler\clang` with the `xfile` lines and starts it once before anything else. If something is wrong it downloads `clang-<version>.zip` (continued after a break, every file checked) and swaps the whole folder in. No GCC fallback: without internet, with too little space or with a virus scanner in the way it stops with a message that says what to do. The old game code and the old compiler are still there then, so UNDO works |
| compiler doesn't start (Linux) | it is inside the AppImage with the libraries it needs; if it still fails, setup stops and shows the system's own error |
| a release needing a newer updater | offered as its download page, never half-installed |

What is still not covered: the EXE itself is renamed aside and the new one renamed in, two steps a few microseconds
apart; a power cut exactly between them leaves no EXE (the old one is in `update_backup\`). Files a release no longer
ships are left in place.

## Old installs

0.5.9, 0.5.10 and 0.6.0 updaters install a 0.6.1+ release as before (UPDATE, REBUILD, RESTART). If the player closes
the window instead of rebuilding, the new EXE sees the setup.ok without `inputs` and rebuilds by itself.

**GCC installs move to Clang by themselves.** Up to 0.8.0 the packages also had GCC, and installs from before 0.5.9 had
only that. The first setup of a newer version (the rebuild every update brings) gets Clang if it isn't there, compiles
the game with it, and only then deletes `recompiler\gcc`: that folder alone, and not when it is a link to another place.
If the rebuild fails, GCC and the old game code are still there, and UNDO goes back to the version before. After a good
rebuild, UNDO to a version that only knows GCC (before 0.5.9) is refused with an explanation; later ones work with Clang.

## Tests

`work-profiler/scratchpad-copy-20261203/updater/` (local working folder, not in this repository): `updtest.py` on
Windows and `deck_upd.sh` on the Steam Deck (packages served locally, test installs on E:): old updater to
new, UPDATE-only flow, installs killed before and after the first file, Undo, a release needing a newer updater,
REPAIR, a damaged package, a nearly full disk, a download cut off half way (continued with a range). Deck: the
v0.5.10 and v0.6.0 AppImages updating themselves to a new one (rebuild by itself, next start clean), a damaged
AppImage download, then the regression route on both renderers at 1x and 1.85x. Test hooks (with `SWR_FE_TEST=1` only): `SWR_FE_AUTOUPDATE=install` presses UPDATE and nothing else,
`SWR_TEST_UPDATE_KILL_AFTER=N` ends the process after N files were moved in.
