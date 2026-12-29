// Front end internals shared by fe.cpp (the screens) and fe_sys.cpp (files, processes, controllers).
#pragma once
#include "../lang_packs.h"
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include <map>
#include <functional>

// main.c paths.inc: whether a kind of file was moved by a flag or variable, and its folder (kinds: 0 game, 1 saves,
// 2 settings, 3 cache, 4 logs); path_env_kept: the variables that name those folders
extern "C" { int path_set(int kind); const char* path_dir(int kind); int path_env_kept(const char* name); }

namespace fe {

// ---------------------------------------------------------------- texts with something put in, translated where they are made
// (a whole sentence that comes with a blank for the name or number: put together first, it would never be found again).
// ui::T comes in through g_tr (fe.cpp): the files below have no ImGui, and their offline tests run without it, in English.
// Whole messages need none of this: the screens translate what they show
inline const char* (*g_tr)(const char* en) = nullptr;
inline std::string tr(const std::string& en) { return g_tr ? g_tr(en.c_str()) : en; }
__attribute__((format(printf, 1, 2))) inline std::string trf(const char* en, ...) {
    const char* f = g_tr ? g_tr(en) : en; va_list a, b; va_start(a, en); va_copy(b, a);
    int n = vsnprintf(nullptr, 0, f, a); va_end(a); std::string s(n > 0 ? n : 0, '\0');
    if (n > 0) vsnprintf(&s[0], (size_t)n + 1, f, b);
    va_end(b); return s;
}

// ---------------------------------------------------------------- line-preserving INI editor (keeps comments and unknown keys)
struct IniFile {
    std::string path; std::vector<std::string> lines;
    bool unreadable = false;   // the file is there but can't be read: nothing is written over it (save refuses)
    bool load(const std::string& p);
    bool save() const;
    std::string get(const char* key, const char* def = "") const;   // the runtime finds keys in any section
    bool has(const char* key) const;
    void set(const char* section, const char* key, const std::string& value);
};

// ---------------------------------------------------------------- paths
struct Paths {
    std::string exedir, exename, exe, ini, data, code, build, recompiler, setup_ok, appdata;
    // each kind of file's folder: where it always was (exedir, data) unless a flag or variable moved it (main.c paths.inc)
    std::string game, saves, cache, logs, cheats, captures;
    void init(const char* dir, const char* name);
};
extern Paths P;

// ---------------------------------------------------------------- files
bool file_exists(const std::string& p);
bool dir_exists(const std::string& p);
long long file_size(const std::string& p);
bool make_dirs(const std::string& p);
std::string read_text(const std::string& p);
bool write_text(const std::string& p, const std::string& s);
std::string join(const std::string& a, const std::string& b);
std::string utf8(const std::wstring& w);
std::wstring wide(const std::string& s);
std::string pick_folder(void* owner, const char* title);
std::string pick_file(void* owner, const char* title, const wchar_t* filter_name, const wchar_t* filter_spec);
void open_in_explorer(const std::string& p);
void open_in_notepad(const std::string& p);
long long dir_size(const std::string& p, int* files = nullptr);
bool copy_tree(const std::string& src, const std::string& dst, std::string* err, bool overwrite);
bool trees_equal(const std::string& a, const std::string& b);
bool recycle(const std::string& p);
std::string now_stamp();

// ---------------------------------------------------------------- game files
struct GameCheck {
    bool code_ok = false, data_ok = false, exefs_ok = false, romfs_ok = false, setup_ok = false;
    std::string summary;
};
GameCheck check_installed();

// ---------------------------------------------------------------- setup (compile) child process
struct SetupJob {
    std::string base, update;                 // folders chosen by the player
    bool import_from_old = false; std::string old_exe;
    bool verify = false;                      // "Check game files and rebuild": --verify, every installed file is checked again
    // progress, written by the reader thread
    volatile float pct = 0; volatile bool running = false, done = false, failed = false, cancelled = false;
    std::string stage, message, error; std::vector<std::string> log; double t0 = 0;
    std::string wrong;                        // the chosen folder at fault: "game" or "update" (@@W, for --setup)
    void* proc = nullptr;
};
bool setup_start(SetupJob& j);
void setup_cancel(SetupJob& j);
void setup_lock(); void setup_unlock();
std::string recompiler_python();
#ifndef _WIN32
// moving the AppImage's game folder to another folder or drive (linux/move_install.py, issues #137 #142); the move runs
// as a SetupJob, so the setup screen shows its progress
struct MoveCheck { std::string mode, dest, error; long long bytes = 0, free = 0; };   // mode: move, copy, use
bool install_move_available();   // an AppImage whose folder neither METROID_DREAD_HOME nor a --*-dir / SWR_*_DIR set
MoveCheck install_move_check(const std::string& picked);
bool install_move_start(SetupJob& j, const std::string& dest);
bool install_use(const std::string& dest, std::string* err);   // an installation already there: only remembered
long long free_bytes(const std::string& dir);   // -1 = unknown
#endif

// ---------------------------------------------------------------- migration from an existing installation
struct OldInstall {
    std::string exe, ini, saves, mods, shader_cache, vk_cache, sdl, json;   // what exists
    long long save_bytes = 0, mods_bytes = 0, cache_bytes = 0;
};
std::vector<OldInstall> find_old_installs();
OldInstall describe_old(const std::string& exe);
struct MigrateResult { bool ok = true; std::string text; };
MigrateResult migrate(const OldInstall& o, bool settings, bool saves, bool mods, bool caches);

// ---------------------------------------------------------------- saves
bool backup_saves(std::string* out_zip, std::string* err);
std::string cpu_name();
std::string reports_dir();
bool make_report(const std::string& info, std::string* out_zip, std::string* err);   // reports\\Metroid-Dread-report-<time>.zip: logs + settings
std::string backups_dir();
bool backup_elsewhere(const std::string& name);   // an automatic backup (auto-<time>-<install>) that another installation made

// ---------------------------------------------------------------- mods (LayeredFS folders + load_order.txt, same format as the Python launcher)
struct Mod { std::string name; bool enabled; int files; long long bytes; };
std::vector<Mod> mods_list();
void mods_write(const std::vector<Mod>& m);
bool mod_import_folder(const std::string& src, const std::string& name, std::string* err);
bool mod_import_zip(const std::string& zip, std::string* err);
std::string import_name(const std::string& path);   // the mod name for a folder the player picked (fe_import.inc)
// the import buttons: the same imports on a thread of their own, one at a time, so the window keeps answering while a big
// mod is unpacked and copied (fe_mods.cpp). stage 1 working, 2 finished (import_tick returns it once), 0 nothing
enum ImportKind { IM_FOLDER, IM_ZIP, IM_SEED_FOLDER, IM_SEED_ZIP, IM_LANG, IM_ICONS };
struct ImportState { int stage = 0, kind = IM_FOLDER, pack = 0; bool ok = false; std::string error; };
bool import_start(int kind, const std::string& path, int pack = 0);   // pack: IM_ICONS, an ICON_PACKS index; IM_LANG, the "language" setting; false: one is running
bool import_busy();
ImportState import_tick();   // every frame, on the screen's thread: a mod with program code is asked about here
bool import_leave();         // the front end wants to close: true when nothing runs (an open question is answered No)
// a mod with a mod.json: 1 installed, 0 failed (err), -1 not one (fe_mods.cpp). lang: a fan translation (lang_pack_import): its folder is name
int mod_import_code(const std::string& src, const std::string& name, std::string* err, bool lang = false);
// a fan translation (runtime/lang_packs.h; lang: the "language" setting): the mod svc_fs.c applies with that language. Not
// shipped with the game (its text, textures and fonts are edits of the game's own files): players add their download
bool lang_pack_installed(int lang);
bool lang_pack_import(int lang, const std::string& folder_or_zip, std::string* err);   // the download as it comes (Yuzu layout is fine)
bool mod_remove(const std::string& name);
// program code in mods (plugin/*.dll, *.so): none runs before the player allowed exactly these files (fe_mods.cpp).
// The mods that are on and still have to be asked about: files = those not allowed yet, changed = one of them replaces an allowed one
struct ModCode { std::string folder, title; std::vector<std::string> files, hashes; bool changed = false; };
std::vector<ModCode> mods_code_pending();
void mods_code_answer(const ModCode& m, bool allow);   // no: the mod is turned off
bool mod_is_seed(const std::string& name);   // a Randovania seed: randovania.ips next to its romfs (fe_randovania.inc)
const std::string& randovania_last_import();  // the seed the last mod import installed ("" if none)
void randovania_seeds_only(bool on);         // mod imports refuse anything that is not a Randovania seed while on
// cheats (runtime cheats.c): the built-in cheats, then <data>/cheats/*.txt in Atmosphere format; which run is cheats/enabled.txt.
// kind: 0 changes values, 1 its code patches switch a built-in game patch, 2 patches other game code (no effect here)
struct CheatEntry { std::string name, file, help; bool on, master, builtin; int kind; };
std::string cheats_dir();
std::string game_build_id();   // exefs/main's build id, 16 hex digits (Atmosphere's cheat file name)
unsigned game_text_size();     // exefs/main's code size: cheats that write below it patch instructions
std::vector<std::string> list_files(const std::string& dir);   // the files in a folder (no subfolders), sorted
void walk_files(const std::string& root, const std::function<void(const std::string& rel)>& f);   // every file below root (never links)
std::vector<CheatEntry> cheats_list();   // fe.cpp
void cheats_write(const std::vector<CheatEntry>& c);
bool cheat_import(const std::string& txt_or_folder, std::string* err, int* added = nullptr);
// button-icon packs (Controls > Button icons): fixed folder names the runtime picks from (svc_fs.c)
struct IconPack { const char* name; const char* label; const char* author; const char* url; };
extern const IconPack ICON_PACKS[3];
bool icon_pack_installed(int i);   // under its own name or another one of the same pack
int icon_pack_family(const char* name);   // which ICON_PACKS entry a mod folder is (-1: none); same rule as svc_fs.c
bool icon_pack_get(int i, std::string* err);   // downloads it from GameBanana and installs it
// NVIDIA DLSS: nvngx_dlss.dll is NVIDIA's and is not part of this release; fetched from NVIDIA after the player accepts NVIDIA's licence
extern const char* DLSS_LICENSE_URL;
bool dlss_installed();
void dlss_get_start();                          // background download + SHA-256 check into the game folder
int dlss_get_state(std::string* msg);          // 0 idle, 1 downloading, 2 done, 3 failed (msg = why); nullptr = acknowledge done
std::string sha256_file(const std::string& path);   // fe_update.cpp
#ifdef _WIN32
std::string acp_to_utf8(const char* s);   // fe_sys.cpp: the runtime's narrow paths
#endif
int steam_add_shortcut(const std::string& exe, const std::string& dir, std::string& msg);   // fe_steam.cpp: 1 added, 0 already there, -1 error
std::string mods_dir();
bool http_fetch(const std::string& url, std::string* body, const std::string& path, std::string* err);   // fe_update(_linux).cpp: https GET into *body or the file path
bool zip_write(const std::string& path, const std::vector<std::pair<std::string, std::string>>& files);    // fe_sys(_linux).cpp: stored zip of {name, bytes}
bool zip_extract(const std::string& zip, const std::string& dir, std::string* err);                       // fe_sys(_linux).cpp: names that leave dir are refused
void open_url(const std::string& url);   // https:// only, in the browser
bool ask_yes_no(const std::string& title, const std::string& text);   // a Yes / No question (No is the default); false when it cannot be asked
std::string url_encode(const std::string& s);
// a small JSON reader (fe_mods.cpp): mod.json, GitHub's and GameBanana's answers
struct Json {
    enum T { NUL, BOOL, NUM, STR, ARR, OBJ } t = NUL;
    std::string s; double n = 0; bool b = false; std::vector<Json> a; std::vector<std::pair<std::string, Json>> o;
    const Json& operator[](const char* k) const { static Json none; if (t == OBJ) for (auto& kv : o) if (kv.first == k) return kv.second; return none; }
    std::string str(const char* def = "") const { return t == STR ? s : t == NUM ? (n == (long long)n ? std::to_string((long long)n) : std::to_string(n)) : t == BOOL ? (b ? "1" : "0") : std::string(def); }
    long long num() const { return t == NUM ? (long long)n : t == STR ? atoll(s.c_str()) : 0; }
};
bool json_parse(const std::string& s, Json& out);
bool archive_extract(const std::string& arc, const std::string& dir, std::string* err);   // zip, rar, 7z (fe_sys(_linux).cpp); names that leave dir are refused
std::string md5_file(const std::string& path);   // lowercase hex, "" when it cannot be read (fe_update(_linux).cpp)
// an image file's pixels (JPEG, PNG, GIF, WebP where the system reads it): RGBA, rows top to bottom (fe_sys(_linux).cpp)
bool image_decode(const std::string& bytes, int* w, int* h, std::vector<unsigned char>* rgba);

// ---------------------------------------------------------------- the mod store: Metroid Dread mods on GameBanana (fe_store.cpp)
// Nothing goes over the network until the player opens the store. Every mod belongs to its author: the store shows the
// author and links to the mod's GameBanana page. Installing downloads one of the mod's files from GameBanana, checks its
// size and MD5 against GameBanana's, and puts it in through the same import as Mods > Add (a mod with program code asks
// first, naming those files). Saves, programs and other things the game can't load as a mod are never installed.
enum StoreKind { SK_TEXTURE, SK_MODEL, SK_AUDIO, SK_VIDEO, SK_ICONS, SK_TRANSLATION, SK_CODE, SK_GAMEPLAY, SK_OTHER, SK_COUNT };
extern const char* const STORE_KIND_NAMES[SK_COUNT];
enum StoreHow { SH_UNKNOWN, SH_ROMFS, SH_CODE, SH_SAVES, SH_PROGRAM, SH_RANDOVANIA, SH_RESHADE, SH_NESTED, SH_NONE };
struct StoreFile {
    long long id = 0, size = 0, added = 0, downloads = 0; std::string name, md5, note;
    bool archived = false, clean = true;
    int listed = 0;                      // its file list: 0 not asked, 1 loading, 2 known, 3 failed
    int kind = SK_OTHER, how = SH_UNKNOWN;
    std::vector<std::string> variants;   // the folders (in the archive) of the RomFS versions it holds; "" = its root
};
struct StoreMod {
    long long id = 0, added = 0, updated = 0, modified = 0, downloads = -1, likes = 0, views = 0;
    std::string name, author, author_url, category, url, version, thumb;   // thumb: the first screenshot, 220 px
    std::vector<std::string> images;     // screenshots, 530 px
    int details = 0;                     // 0 not asked, 1 loading, 2 loaded, 3 failed
    std::string text, license, error; std::vector<std::string> credits;   // "Role: Name" lines
    std::vector<StoreFile> files;        // newest first
    bool content_rated = false;
    int kind = -1;                       // its newest installable file's kind; -1 = not known yet
};
// the store's state for the screen (a copy): stage 0 not opened, 1 loading the list, 2 ready, 3 failed (error)
struct StoreState { int stage = 0; std::string error; std::vector<StoreMod> mods; int listing = 0; };
void store_open(bool reload = false);       // the first call reads the mod list (background); later calls keep it
StoreState store_state();
void store_details(long long mod);          // its description, credits and files (background, once per run)
// an image's pixels once downloaded and decoded (thumbnails, screenshots): true once, with the pixels; then false.
// The first call starts the download (cached on disk)
bool store_image_take(const std::string& url, int* w, int* h, std::vector<unsigned char>* rgba);
int store_image_state(const std::string& url);   // 0 not asked, 1 loading, 2 taken, 3 failed
// installing (one at a time, background). variant: an index into the file's variants
// stage 0 idle, 1 working, 2 done, 3 failed, 4 a mod with a mod.json is unpacked and checked: store_install_finish()
// imports it on the screen's thread (its "program code" question is a window of its own)
struct StoreInstall { int stage = 0; long long mod = 0, file = 0; float pct = -1; std::string what, error, folder; };
void store_install(long long mod, long long file, int variant);
StoreInstall store_install_state();
void store_install_finish();
void store_install_ack();                    // a finished install was shown: back to idle
// a mod installed from the store: its mod folder's .gamebanana record (mod and file id, the file's date)
struct StoreLocal { std::string folder; long long mod = 0, file = 0, added = 0; };
std::vector<StoreLocal> store_installed();
std::string store_html_text(const std::string& html);   // GameBanana's description (HTML) as plain text
// a file list's (RawFileList) RomFS layout and what it is; mod_category: GameBanana's category (a hint for the kind)
void store_classify(const std::vector<std::string>& paths, const std::string& mod_category, StoreFile& f);

// ---------------------------------------------------------------- a mod's mod.json: updates from its GitHub releases, options, bug reports (fe_mods.cpp)
struct ModOption { std::string key, type, label, help, def; std::vector<std::string> choices; };   // type: bool, choice, text
struct ModInfo {
    std::string folder, dir, title, version, description, author, license, repo, asset, changelog;
    std::vector<std::string> keep, logs; std::vector<ModOption> options;
    bool manifest = false;   // mod.json was found and read
};
ModInfo mod_info(const std::string& folder);
std::string mod_hooks_fingerprint();   // the installed mods' hook points, as setup.ok "hooks" records them (fe_mods.cpp)
std::string mod_option_get(const ModInfo& m, const ModOption& o);           // <mod>/settings.ini, else the default
void mod_option_set(const ModInfo& m, const std::string& key, const std::string& value);
enum ModUpStage { MU_IDLE, MU_CHECKING, MU_CURRENT, MU_AVAILABLE, MU_INSTALLING, MU_INSTALLED, MU_ERROR };
struct ModUpdate { ModUpStage stage = MU_IDLE; std::string latest, notes, error, channel; int changelog = 0; std::string changelog_text; };   // changelog: 0 not asked, 1 loading, 2 loaded, 3 failed
std::string mod_channel(const ModInfo& m);   // "Alpha" (release candidates too) or "Stable": the mod's update_channel option
void mod_update_check(const std::string& folder, bool force = false);   // background; once per folder per run unless forced
void mod_update_install(const std::string& folder);                      // background; the game must not be running
void mod_changelog_load(const std::string& folder);                      // background
ModUpdate mod_update_state(const std::string& folder);
bool mod_bug_report(const ModInfo& m, const std::string& system_info, std::string* zip, std::string* url, std::string* err);   // packs the logs; url = the issue form
extern const char* const RECOMP_REPO;   // this build's GitHub repository (crash reports)
bool crash_report_issue(const std::string& system_info, std::string* zip, std::string* url, std::string* summary, std::string* err);   // after a crash: logs packed, issue form

// ---------------------------------------------------------------- updates from the GitHub releases (fe_update.cpp)
enum UpStage { UP_IDLE, UP_CHECKING, UP_CURRENT, UP_AVAILABLE, UP_DOWNLOADING, UP_INSTALLED, UP_REBUILD, UP_ERROR };
struct UpdateState {
    UpStage stage = UP_IDLE; std::string installed, latest, what, error; float pct = 0; int files = 0;
    bool rebuild = false;   // a recompiler file changed: the game code must be rebuilt (setup with the game's own _data)
    bool restart = false;   // the EXE changed: start it again to use it
    bool compiler = false;  // the release's Clang (an extra package) is missing here: available even at the same version
    long long extra_mb = 0; // its download size
    int repair = 0;         // the same version, with this many files missing or damaged: its package puts them back
    bool manual = false;    // the release needs a newer updater than this one: offered as a download page instead
    bool resumed = false;   // an update stopped half way (closed, power cut) was finished at this start
};
std::string installed_version();
void update_check_async();
void update_install_async();
UpdateState update_state();
std::string update_notes_url();
bool update_rollback(std::string* msg, bool* rebuild, bool* restart);
bool update_restart();   // starts the game's EXE again; the caller then exits
void update_rebuilt();   // Windows: a setup finished, so an update's pending rebuild is done (Linux: rebuild_pending)
void update_resume();    // at start: finishes an update that was stopped while it replaced files (update_journal.txt)
int update_generation(); // moves when an update or undo replaced files in this process
// the installed game code was not made from the recompiler installed now (fe.cpp): a file setup.ok lists in "inputs"
// differs (an update, a newer package unpacked over this one, an update stopped half way), setup.ok is from 0.6.0 or
// older (no "inputs": made by an older recompiler, so rebuilt once; unchanged files keep their objects), or the code
// file is not the size setup made. The game code is then rebuilt before it runs
bool code_patches_stale();

// ---------------------------------------------------------------- controllers (front end only; the game has its own)
struct PadInfo { int index; std::string name; };
struct PadState { unsigned long long phys = 0; int lx = 0, ly = 0, rx = 0, ry = 0, lt = 0, rt = 0; std::string name; bool sdl = false;
                  unsigned paddles = 0, paddles_present = 0; bool gyro = false; };   // gyro: a pad SDL reads a gyro from (gyro aim)   // back buttons (sdl3.h): bit 0 right 1, 1 left 1, 2 right 2, 3 left 2
void pads_init();
void pads_shutdown();
bool pads_sdl_loaded();
std::vector<PadInfo> pads_list();
PadState pads_read(int api, int index);      // api 0 auto, 1 sdl, 2 xinput; index 0 = any
void pads_rumble(int percent);
void pads_rumble_off();

// ---------------------------------------------------------------- hardware recommendation
struct Hardware {
    std::string gpu, gpus; int w = 1920, h = 1080, hz = 60, cores = 4; std::string tier; bool rtx = false;
    int vram_mb = 0, ram_gb = 0; bool integrated = false;   // integrated: under 1 GB of dedicated video memory; gpus: every card, "A + B"
};
Hardware detect_hardware();
int vk_ray_queries();   // Windows: the Native Vulkan GPU has ray queries (-1 = still checking, 0 no, 1 yes)

} // namespace fe
