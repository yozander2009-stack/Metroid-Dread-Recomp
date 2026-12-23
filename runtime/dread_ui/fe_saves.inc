// Restoring a save backup (fe_sys.h), shared by fe_sys.cpp and fe_sys_linux.cpp. Those define before including it: walk, tree_link,
// crc32, backup_saves, save_write (the bytes are on the disk when it returns), save_move (renames a folder),
// save_real_dir (the folder behind a link), folders_in (the folders in one) and backup_time (a file's or folder's last change, as now_stamp writes it).
struct SwrModule;
extern "C" const SwrModule* g_mod;   // main.c, at global scope: set when the game's code is loaded (the Play screen is over)
namespace fe {

std::string backups_dir() {
    const char* o = getenv("SWR_SAVE_BACKUPS"); if (o && *o && strcmp(o, "0")) return o;   // tests, as save_guard.inc: never the player's folder
    return join(getenv("SWR_FE_TEST") ? P.data : P.appdata, "save-backups");
}
struct SaveFile { std::string rel, data; };   // rel: below the save folder, with '/'

// a name in a backup must stay inside the save folder: no "..", drive, root or empty part
static bool save_name_ok(const std::string& n) {
    if (n.empty() || n.find_first_of("\\:") != std::string::npos || n.find('\0') != std::string::npos) return false;
    for (size_t i = 0; i <= n.size();) {
        size_t e = n.find('/', i); if (e == std::string::npos) e = n.size();
        std::string part = n.substr(i, e - i); if (part.empty() || part == "." || part == "..") return false;
        i = e + 1;
    }
    return true;
}
// a zip made by backup_saves (stored, every name below save/): each entry's place, size and CRC must be right
static bool backup_read_zip(const std::string& path, std::vector<SaveFile>& out) {
    std::string z = read_text(path); if (z.size() < 22 || (long long)z.size() != file_size(path)) return false;
    auto u = [&](size_t p, int n) { unsigned v = 0; for (int i = 0; i < n; i++) v |= (unsigned)(unsigned char)z[p + i] << (8 * i); return (size_t)v; };
    size_t end = z.rfind(std::string("PK\5\6", 4)); if (end == std::string::npos || end + 22 > z.size()) return false;
    size_t n = u(end + 10, 2), p = u(end + 16, 4); if (!n || p > end || p + u(end + 12, 4) > end) return false;
    for (; n; n--) {
        if (p + 46 > end || u(p, 4) != 0x02014b50) return false;
        size_t flags = u(p + 8, 2), method = u(p + 10, 2), crc = u(p + 16, 4), csize = u(p + 20, 4), size = u(p + 24, 4), nl = u(p + 28, 2), off = u(p + 42, 4);
        size_t next = p + 46 + nl + u(p + 30, 2) + u(p + 32, 2); if (next > end || (flags & 1) || method || csize != size) return false;
        std::string name = z.substr(p + 46, nl); p = next;
        if (off + 30 > end || u(off, 4) != 0x04034b50) return false;
        size_t at = off + 30 + u(off + 26, 2) + u(off + 28, 2); if (at + size > end) return false;
        if (name.compare(0, 5, "save/")) return false;
        name.erase(0, 5); if (name.empty() || name.back() == '/') continue;   // a folder's own entry
        SaveFile f; f.rel = name; f.data = z.substr(at, size); if (!save_name_ok(name) || crc32(f.data) != (unsigned)crc) return false;
        out.push_back(f);
    }
    return true;
}
static bool backup_read_dir(const std::string& path, std::vector<SaveFile>& out) {
    bool ok = tree_link(path).empty();
    walk(path, "", [&](const std::string& r, bool dir, long long) {
        if (dir || !ok) return; std::string p = join(path, r); SaveFile f; f.rel = r; for (auto& c : f.rel) if (c == '\\') c = '/';
        f.data = read_text(p); if ((long long)f.data.size() != file_size(p)) { ok = false; return; } out.push_back(f); });
    return ok;
}

// save_guard.inc names a backup after the save folder it was made from: the same hash of the same path
bool backup_elsewhere(const std::string& name) {
    if (name.compare(0, 5, "auto-") || name.size() != 27) return false;
    std::string p = path_dir(1); while (p.size() > 1 && (p.back() == '/' || p.back() == '\\')) p.pop_back();
    unsigned long long h = 14695981039346656037ull; for (unsigned char c : p) h = (h ^ c) * 1099511628211ull;
    char tag[8]; snprintf(tag, sizeof tag, "%06x", (unsigned)(h & 0xFFFFFF)); return name.compare(21, 6, tag) != 0;
}
// the files from before a save that was interrupted, when the game could not tell which ones are right (save_guard.inc):
// <mount>.interrupted-<time>, next to the mount in the save folder. What it took away from a save it did undo is in
// <mount>.unfinished-<time>: often only a part of a save, so it is in the backups but never offered here
static const char INTERRUPTED[] = ".interrupted-";

std::vector<SaveBackup> backups_list() {
    std::vector<std::pair<std::string, SaveBackup>> v; std::string dir = backups_dir();
    auto add = [&](const std::string& n, long long bytes) {
        SaveBackup b; b.name = n; b.path = join(dir, n); b.bytes = bytes; std::string when;   // the time in the name, else the file's
        for (size_t i = 0; i + 15 <= n.size() && when.empty(); i++) { bool ok = true; for (size_t k = 0; k < 15 && ok; k++) ok = k == 8 ? n[i + k] == '-' : n[i + k] >= '0' && n[i + k] <= '9'; if (ok) when = n.substr(i, 15); }
        v.push_back({when.empty() ? backup_time(b.path) : when, b}); };
    for (auto& n : list_files(dir)) if (n.size() > 4 && n.compare(n.size() - 4, 4, ".zip") == 0) add(n, file_size(join(dir, n)));
    walk(dir, "", [&](const std::string& r, bool d, long long) { if (d && r.compare(0, 5, "auto-") == 0 && r.find_first_of("\\/") == std::string::npos) add(r, dir_size(join(dir, r))); });
    dir = P.saves;
    walk(dir, "", [&](const std::string& r, bool d, long long) { size_t i = r.rfind(INTERRUPTED); if (!d || i == std::string::npos || r.find_first_of("\\/", i) != std::string::npos) return;
        int n = 0; long long z = dir_size(join(dir, r), &n); if (n) add(r, z); });
    std::stable_sort(v.begin(), v.end(), [](const std::pair<std::string, SaveBackup>& a, const std::pair<std::string, SaveBackup>& b) { return a.first > b.first; });
    std::vector<SaveBackup> out; for (auto& e : v) out.push_back(e.second); return out;
}

// a value in a .bmssv: its name, an 8-byte type, the value
static size_t bm_value(const std::string& d, const char* key) {
    size_t p = d.find(std::string(key, strlen(key) + 1)); return p == std::string::npos || p + strlen(key) + 1 + 8 + 4 > d.size() ? 0 : p + strlen(key) + 1 + 8;
}
SaveInfo backup_info(const SaveBackup& b) {
    SaveInfo r; std::vector<SaveFile> v; r.ok = (dir_exists(b.path) ? backup_read_dir(b.path, v) : backup_read_zip(b.path, v)) && !v.empty(); if (!r.ok) return r;
    std::vector<std::string> seeds;
    for (auto& f : v) {
        if (f.rel.compare(0, 11, "randovania/") == 0) { size_t e = f.rel.find('/', 11); if (e == std::string::npos) continue; std::string s = f.rel.substr(11, e - 11); for (const char* x : {".undo", ".interrupted-", ".unfinished-"}) s = s.substr(0, s.find(x));
            bool have = false; for (auto& o : seeds) have = have || o == s; if (!have) seeds.push_back(s); continue; }
        int k = -1; char end = 0; if (sscanf(f.rel.c_str(), "user/profile%d/common.bmss%c", &k, &end) != 2 || end != 'v' || k < 0 || k > 2) continue;
        SaveSlot s; s.file = k + 1; s.seconds = 0; float t = 0; if (size_t p = bm_value(f.data, "TotalPlayTime")) memcpy(&t, &f.data[p], 4); if (t > 0 && t < 4e7f) s.seconds = (int)t;
        if (size_t p = bm_value(f.data, "ScenarioID")) for (; p < f.data.size() && s.area.size() < 40 && f.data[p] > 32 && f.data[p] < 127; p++) s.area += f.data[p];
        r.slots.push_back(s);
    }
    std::sort(r.slots.begin(), r.slots.end(), [](const SaveSlot& a, const SaveSlot& c) { return a.file < c.file; }); r.seeds = (int)seeds.size(); return r;
}
std::string backup_error() { return read_text(join(P.logs, "save-backup-error.txt")); }

void restore_recover() {   // see restore_backup below: <saves>.before-<time> is the old folder, .restore-<time> the new one
    std::string dst = P.saves; while (dst.size() > 3 && (dst.back() == '\\' || dst.back() == '/')) dst.pop_back();
    dst = save_real_dir(dst); int n = 0; if (dir_exists(dst)) { dir_size(dst, &n); if (n) return; }
    const size_t cut = dst.find_last_of("\\/"); const std::string name = dst.substr(cut + 1) + ".before-"; std::string old;
    for (auto& r : folders_in(dst.substr(0, cut))) if (r.size() == name.size() + 15 && r.compare(0, name.size(), name) == 0 && r > old) old = r;
    if (old.empty()) return; old = join(dst.substr(0, cut), old); int have = 0; dir_size(old, &have);
    if (have && (!dir_exists(dst) || (tree_link(dst).empty() && remove_tree(dst)))) save_move(old, dst);
}

// The saves as they are now, with the files from before an interrupted save over them. r: its folder below the save folder.
// 1 = done, 0 = a file can't be read, -1 = the save folder still has a save to undo or to check, which the game does at its next start
static int merge_interrupted(std::string r, std::vector<SaveFile>& files) {
    std::vector<SaveFile> part, now; if (!backup_read_dir(join(P.saves, r), part) || !backup_read_dir(P.saves, now)) return 0;
    for (auto& c : r) if (c == '\\') c = '/';
    const std::string mount = r.substr(0, r.rfind(INTERRUPTED)), undo = mount + ".undo/"; r += '/';
    for (auto& f : part) { f.rel = mount + "/" + f.rel; files.push_back(f); }
    for (auto& f : now) {
        if (!f.rel.compare(0, undo.size(), undo) && f.rel.compare(f.rel.size() - 4, 4, ".log") == 0) return -1;   // <n>.old is only a copy
        bool other = f.rel.compare(0, r.size(), r) != 0; for (auto& p : part) other = other && p.rel != f.rel;
        if (other) files.push_back(f);
    }
    return part.empty() ? 0 : 1;
}

// All or nothing: the backup is read and checked, then written to a new folder next to the saves and read back; only then
// the two folders change places by renaming, and a rename that fails is undone. The saves that were there are backed up first.
// The files from before an interrupted save are only its own: the others stay as they are
bool restore_backup(const std::string& path, std::string* err) {
    auto fail = [&](const std::string& m) { if (err) *err = m; return false; };
    if (::g_mod) return fail("The game is running. Close it, then restore from the Play screen.");
    std::vector<SaveFile> files;
    const std::string top = join(P.saves, ""); const bool part = !path.compare(0, top.size(), top) && path.rfind(INTERRUPTED) != std::string::npos;
    const int merged = part ? merge_interrupted(path.substr(top.size()), files) : 1;
    if (merged < 0) return fail("The last save is not finished yet. Start the game once and close it, then restore this one. Your saves were not changed.");
    if (!merged) return fail("The files of this save can't be read. Your saves were not changed.");
    if (!part && !(dir_exists(path) ? backup_read_dir(path, files) : backup_read_zip(path, files))) return fail("This backup is damaged or was not made by this game. Your saves were not changed.");
    if (files.empty()) return fail("This backup is empty. Your saves were not changed.");
    std::string dst = P.saves; while (dst.size() > 3 && (dst.back() == '\\' || dst.back() == '/')) dst.pop_back();
    dst = save_real_dir(dst);
    int have = 0; dir_size(dst, &have); std::string e;
    if ((have || !tree_link(dst).empty()) && !backup_saves(nullptr, &e)) return fail(trf("The current saves could not be backed up (%s). Your saves were not changed.", tr(e).c_str()));
    const std::string stamp = now_stamp(), fresh = dst + ".restore-" + stamp, old = dst + ".before-" + stamp;
    if (dir_exists(fresh) || dir_exists(old)) return fail("Another restore just ran. Try again in a moment.");
    bool ok = make_dirs(fresh);
    for (auto& f : files) {
        if (!ok) break;
        std::string p = join(fresh, f.rel);
#ifdef _WIN32
        for (auto& c : p) if (c == '/') c = '\\';   // make_dirs (the shell) takes no '/'
#endif
        ok = make_dirs(p.substr(0, p.find_last_of("\\/"))) && file_size(p) < 0 && save_write(p, f.data) && read_text(p) == f.data;
    }
    if (!ok) { remove_tree(fresh); return fail("The backup could not be unpacked next to the saves (is the disk full?). Your saves were not changed."); }
    const bool had = dir_exists(dst);
    if (had && !save_move(dst, old)) { remove_tree(fresh); return fail("The save folder is in use by another program. Your saves were not changed."); }
    if (!save_move(fresh, dst)) {
        if (had && !save_move(old, dst)) return fail(trf("The restore stopped halfway. Your saves are in %s: rename that folder to \"%s\".", old.c_str(), dst.substr(dst.find_last_of("\\/") + 1).c_str()));
        remove_tree(fresh); return fail("The restored saves could not be put in place. Your saves were not changed.");
    }
    if (had && !(recycle(old) && !dir_exists(old))) save_move(old, dst + ".replaced-" + stamp);   // its files are in the backup made above; under this name restore_recover leaves it alone
    return true;
}

} // namespace fe
