// Adding mods, shared by fe_sys.cpp and fe_sys_linux.cpp (included after their file helpers and fe_randovania.inc).
// A .zip or a download is unpacked in a folder of its own next to the mods folder: the same drive, so its files are moved
// into place instead of copied again, and never listed as a mod. What a stopped import left there goes at the next one.
static std::string u8s(const std::filesystem::path& p) { auto s = p.u8string(); return std::string(s.begin(), s.end()); }
static void import_leftovers() {
    std::error_code ec; std::vector<std::string> old;
    for (std::filesystem::directory_iterator it(std::filesystem::u8path(P.data), ec), end; !ec && it != end; it.increment(ec)) {
        std::string n = u8s(it->path().filename());
        if (n.rfind("mod-import-", 0) == 0 || n.rfind("randovania-import-", 0) == 0) old.push_back(join(P.data, n));
    }
    for (auto& d : old) remove_tree(d);
}
struct ImportDir {
    std::string path;
    ImportDir() { import_leftovers(); path = join(P.data, "mod-import-" + now_stamp()); make_dirs(path); }
    ~ImportDir() { remove_tree(path); }
};

// The mod's name for a folder the player picked: the folder's own. One called "romfs" goes by the folder it is in: that
// name says nothing, and a second mod added the same way would replace the first
std::string import_name(const std::string& path) {
    std::string p = path;
    auto last = [&p] {
        while (!p.empty() && (p.back() == '\\' || p.back() == '/')) p.pop_back();
        size_t s = p.find_last_of("\\/"); std::string n = s == std::string::npos ? p : p.substr(s + 1); p.resize(s == std::string::npos ? 0 : s);
        return n.size() == 2 && n[1] == ':' ? std::string() : n;   // a drive has no name
    };
    std::string n = last(), low = n; for (auto& c : low) c = (char)tolower((unsigned char)c);
    if (low == "romfs") { std::string up = last(); if (!up.empty()) n = up; }
    return n;
}

static bool has_links(const std::string& dir) {   // or can't be read: then it is copied (copy_tree leaves links out), not moved
    std::error_code ec; const std::filesystem::path d = std::filesystem::u8path(dir);
    if (std::filesystem::is_symlink(d, ec) || ec) return true;
    for (std::filesystem::recursive_directory_iterator it(d, ec), end; !ec && it != end; it.increment(ec)) if (it->is_symlink(ec)) return true;
    return (bool)ec;
}
static bool move_dir(const std::string& from, const std::string& to) {   // tried again for a moment: a virus scanner may still hold new files
    for (int i = 0; i < 15; i++) { if (i) std::this_thread::sleep_for(std::chrono::milliseconds(100)); if (publish_randovania_stage(from, to)) return true; }
    return false;
}
// The files in rf become the mod's romfs, all of it: files only the version before had are gone. They go to romfs.new
// first, and the old romfs to the Recycle Bin only when they are all there, so a copy that fails (a full disk) leaves the
// mod as it was. own: rf is in our own folder
static bool romfs_replace(const std::string& rf, const std::string& mod, bool own, std::string* err) {
    const std::string now = join(mod, "romfs"), next = join(mod, "romfs.new"); const bool had = dir_exists(mod);
    std::error_code ec; const std::filesystem::path src = std::filesystem::u8path(rf);
    for (std::filesystem::path p = std::filesystem::u8path(mod);; p = p.parent_path()) {   // a folder can't be copied into itself
        if (std::filesystem::equivalent(p, src, ec)) { if (err) *err = "This folder is in the mods folder already, or holds it: nothing was installed."; return false; }
        if (p == p.parent_path()) break;
    }
    remove_tree(next);   // of an import that was stopped
    bool ok = own && !has_links(rf) && make_dirs(mod) && publish_randovania_stage(rf, next);
    if (!ok) ok = copy_tree(rf, next, err, true);
    if (ok && dir_exists(now) && (!recycle(now) || dir_exists(now))) {
        ok = false; if (err) *err = "The installed version of this mod could not be moved to the Recycle Bin (is the game running?): nothing was changed.";
    }
    if (ok && !move_dir(next, now) && !copy_tree(next, now, nullptr, true)) {
        ok = false; if (err) *err = "The mod's files could not be put in place: add it again. The version you had is in the Recycle Bin.";
    }
    remove_tree(next);
    if (!ok && !had) remove_tree(mod);
    return ok;
}

static bool import_from(const std::string& src, const std::string& name, bool own, std::string* err, bool lang = false) {
    g_rando_last.clear();
    if (!g_rando_only) {
        int code = mod_import_code(src, name, err, lang);   // a mod with a mod.json (a code mod) goes in whole
        if (code >= 0) return code == 1;
    }
    std::string rf = find_romfs(src);
    std::string patch;
    if (!randovania_import_info(src, rf, patch, err)) return false;
    if (patch.empty() && g_rando_only) {   // the Randovania section's buttons take seeds only
        if (err) *err = RANDOVANIA_NOT_A_SEED;
        return false;
    }
    if (rf.empty()) { if (err) *err = "No 'romfs' folder in this mod. Import a RomFS mod or a Randovania output folder."; return false; }
    if (!patch.empty()) return randovania_install(src, rf, patch, name, err);   // a Randovania seed (fe_randovania.inc)
    if (name.empty()) { if (err) *err = "This mod's folder name can't be used: nothing was installed."; return false; }
    const std::string target = join(mods_dir(), name);
    if (file_exists(join(target, SWR_RANDOVANIA_MARKER))) {
        if (err) *err = "A Randovania seed already uses this mod name. Remove it or use a different name.";
        return false;
    }
    if (!romfs_replace(rf, target, own, err)) return false;
    auto m = mods_list(); mods_write(m); return true;
}
bool mod_import_folder(const std::string& src, const std::string& name, std::string* err) { import_leftovers(); return import_from(src, name, false, err); }
bool mod_import_zip(const std::string& zip, std::string* err) {
    std::string name = zip.substr(zip.find_last_of("\\/") + 1); name = name.substr(0, name.find_last_of('.'));
    ImportDir d; return zip_extract(zip, d.path, err) && import_from(d.path, name, true, err);
}
static std::string lang_text(const std::string& mod) { return join(join(join(join(join(mods_dir(), mod), "romfs"), "system"), "localization"), "us_english.txt"); }
bool lang_pack_installed(int lang) { const LangPack* k = lang_pack_of(lang); return k && file_exists(lang_text(k->folder)); }
// a fan translation's download as it comes: anything else is refused before it can replace an installed one
bool lang_pack_import(int lang, const std::string& src, std::string* err) {
    const LangPack* k = lang_pack_of(lang); if (!k) return false;
    std::string low = src; for (auto& ch : low) ch = (char)tolower((unsigned char)ch);
    bool zip = low.size() > 4 && low.compare(low.size() - 4, 4, ".zip") == 0, right = false;
    ImportDir d; if (zip && !zip_extract(src, d.path, err)) return false;
    const std::string from = zip ? d.path : src, rf = find_romfs(from);
    if (!rf.empty()) walk_files(rf, [&](const std::string& f) {   // walked: this layout nests past 260 characters
        std::string r = f; for (auto& c : r) { if (c == '\\') c = '/';
#ifdef _WIN32
            c = (char)tolower((unsigned char)c);
#endif
        }
        if (r == "system/localization/us_english.txt") right = true; });
    if (right && !import_from(from, k->folder, zip, err, true)) return false;
    if (right && lang_pack_installed(lang)) {   // the same text added as an ordinary mod before stays installed, but off: it would show with every language
        auto m = mods_list(); const std::string t = read_text(lang_text(k->folder)); bool ch = false;
        for (auto& x : m) if (x.enabled && !lang_pack_named(x.name.c_str()) && read_text(lang_text(x.name)) == t) { x.enabled = false; ch = true; }
        if (ch) mods_write(m);
        return true;
    }
    if (err) *err = "That isn't the Metroid Dread translation: no system/localization/us_english.txt inside.";
    return false;
}

// the home folder in a text that goes into a public report: %USERPROFILE% (~ on Linux), so the user name isn't in it
std::string no_home(const std::string& s) {
#ifdef _WIN32
    const wchar_t* w = _wgetenv(L"USERPROFILE"); const std::string home = w ? utf8(w) : "", to = "%USERPROFILE%";
    std::string fwd = home, esc; for (char& c : fwd) if (c == '\\') c = '/';
    for (char c : home) esc += c == '\\' ? "\\\\" : std::string(1, c);
    const std::string forms[] = {home, fwd, esc};   // as is, with /, and with \\ (Python's messages)
    auto same = [](char a, char b) { return tolower((unsigned char)a) == tolower((unsigned char)b); };
#else
    const char* h = getenv("HOME"); const std::string home = h ? h : "", to = "~"; const std::string forms[] = {home};
    auto same = [](char a, char b) { return a == b; };
#endif
    if (home.size() < 5) return s;   // none, or as short as "/" or "C:\\"
    std::string o; o.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        size_t n = 0;
        for (auto& f : forms) { size_t k = 0; while (k < f.size() && i + k < s.size() && same(s[i + k], f[k])) k++;
            if (k == f.size() && !(i + k < s.size() && (isalnum((unsigned char)s[i + k]) || (s[i + k] & 0x80)))) { n = k; break; } }   // not a longer name
        if (n) { o += to; i += n; } else o += s[i++];
    }
    return o;
}
