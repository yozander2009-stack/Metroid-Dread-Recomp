// Included by the two platform importers after their filesystem helpers.
// A Randovania seed is recognised by Open Dread Rando's files: its 2.1.0 executable patch (.ips), RDVHASH, or the
// randomizer_powerup actors every Open Dread Rando export adds. Both output layouts work: DreadRandovania/{romfs,exefs} (Export Game) and
// contents/010093801237c000/romfs + exefs_patches (command-line PKG export). Only romfs is copied; the executable
// patch is done by the rebuilt game code, so an export without the .ips gets the known 2.1.0 patch as its marker.
static bool randovania_import_info(const std::string& root, const std::string& romfs,
                                   std::string& patch, std::string* err) {
    std::string path;
    bool duplicate = false, seed = false, names = true;
    walk(root, "", [&](const std::string& relative, bool dir, long long) {
#ifndef _WIN32
        if (relative.find('\\') != std::string::npos) names = false;   // part of a name here, but join() makes it a "/": "..\..\x" would leave the mod's folder
#endif
        std::string up = "/" + relative;
        for (char& c : up) {
            if (c == '\\') c = '/';
            else if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
        }
        if (up.find("/RANDOMIZER_POWERUP/") != std::string::npos) seed = true;
        if (dir) return;
        const std::string leaf = up.substr(up.find_last_of('/') + 1);
        if (leaf == SWR_RANDOVANIA_BUILD_ID ".IPS" || leaf == "RANDOVANIA.IPS") {
            if (!path.empty()) duplicate = true;
            else path = join(root, relative);
        } else if (leaf == "RDVHASH") {
            seed = true;
        }
        // replacements.json and subsdk9 alone are not enough: other Exlaunch mods use them too.
    });
    auto fail = [&](const char* message) {
        if (err) *err = message;
        return false;
    };
    if (!names) return fail("This mod holds a file name that isn't allowed (\"..\" or a backslash): nothing was installed.");   // every import without a mod.json comes through here
    if (path.empty() && !seed) return true;
    if (duplicate) return fail("Multiple Randovania seeds found. Import one seed (one Randovania output folder) at a time.");
    if (romfs.empty()) return fail("The Randovania export is missing its romfs folder. Import the whole output folder.");
    if (path.empty()) {
        patch.assign(reinterpret_cast<const char*>(swr_randovania_ips()), SWR_RANDOVANIA_IPS_SIZE);
        return true;
    }
    if (file_size(path) == SWR_RANDOVANIA_IPS_SIZE) patch = read_text(path);
    if (!swr_randovania_validate_ips(reinterpret_cast<const unsigned char*>(patch.data()), patch.size()))
        return fail("The Randovania executable patch is incomplete or for another game version. Export the seed again for Metroid Dread 2.1.0.");
    return true;
}

// A seed imported as a plain mod by an older version gets its marker (randovania_patch.h); mods_list calls this.
void randovania_adopt(const std::string& mod) {
    const std::string marker = join(mod, SWR_RANDOVANIA_MARKER);
    if (file_exists(marker)) return;
    std::string actors = join(mod, "romfs");
    for (const char* part : {"actors", "items", "randomizer_powerup"}) actors = join(actors, part);
    if (dir_exists(actors))
        write_text(marker, std::string(reinterpret_cast<const char*>(swr_randovania_ips()), SWR_RANDOVANIA_IPS_SIZE));
}

bool mod_is_seed(const std::string& name) { return file_exists(join(join(mods_dir(), name), SWR_RANDOVANIA_MARKER)); }

// The game starts only with one seed on: a newly imported seed is switched on and the other seeds off.
static void randovania_only(std::vector<Mod>& mods, const std::string& keep) {
    for (auto& m : mods)
        if (m.name == keep) m.enabled = true;
        else if (mod_is_seed(m.name)) m.enabled = false;
}

// The seed's code (configuration_identifier in the patcher.json Randovania writes next to its output, e.g. "LLH2UKAG"):
// Randovania and the game's difficulty screen show the same code. Looked for in the chosen folder, its parent (when the
// player picked the DreadRandovania folder inside the output) and a few levels down (a zip of the output folder).
static std::string randovania_seed_id(const std::string& root) {
    std::vector<std::string> at{join(root, "patcher.json")};
    size_t s = root.find_last_of("\\/");
    if (s != std::string::npos && s > 0) at.push_back(join(root.substr(0, s), "patcher.json"));
    walk(root, "", [&](const std::string& relative, bool dir, long long) {
        if (dir || at.size() > 8) return;
        size_t depth = 0; for (char c : relative) depth += c == '\\' || c == '/';
        if (depth <= 3 && relative.size() >= 12 && relative.compare(relative.size() - 12, 12, "patcher.json") == 0) at.push_back(join(root, relative));
    });
    for (auto& p : at) {
        if (!file_exists(p) || file_size(p) > (64 << 20)) continue;
        std::string t = read_text(p), key = "\"configuration_identifier\"";
        size_t k = t.find(key); if (k == std::string::npos) continue;
        size_t q = t.find('"', t.find(':', k + key.size())); if (q == std::string::npos) continue;
        std::string id;
        for (size_t i = q + 1; i < t.size() && t[i] != '"' && id.size() < 32; i++) {
            char c = t[i];
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) id += c; else { id.clear(); break; }
        }
        if (!id.empty()) return id;
    }
    return {};
}

// Folder names that say nothing about the seed: Randovania's suggested output name (DreadRandovania) and the layout's own
// folders. Every seed exported the default way would get the same name, so such a seed is named after its code instead.
static bool randovania_generic_name(std::string n) {
    for (char& c : n) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    while (!n.empty() && (n.back() == ' ' || n.back() == '.')) n.pop_back();
    if (n.rfind("dreadrandovania", 0) == 0) return true;   // also "DreadRandovania (2)" or "DreadRandovania.zip" copies
    for (const char* g : {"", "romfs", "exefs", "exefs_patches", "contents", "010093801237c000", "atmosphere", "titles", "mods",
                          "randovania", "dread", "metroid dread", "export", "output", "new folder"})
        if (n == g) return true;
    return false;
}

// A partly copied or partly unpacked export starts but then hangs on a black screen after the difficulty screen (the
// scripts listed in replacements.json are missing), so the import checks for every file the export says it holds.
static bool randovania_complete(const std::string& romfs) {
    if (!file_exists(join(join(join(romfs, "packs"), "system"), "system.pkg"))) return false;
    const std::string rj = join(romfs, SWR_RANDOVANIA_REPLACEMENTS);
    if (!file_exists(rj)) return true;   // the PKG layout (no Exlaunch): the changed files are all inside the packs
    std::string t = read_text(rj);
    size_t a = t.find('['), b = t.find(']', a == std::string::npos ? 0 : a);
    if (a == std::string::npos || b == std::string::npos) return false;
    for (size_t i = t.find('"', a); i != std::string::npos && i < b; i = t.find('"', i + 1)) {
        size_t e = t.find('"', i + 1); if (e == std::string::npos || e > b) return false;
        std::string path = t.substr(i + 1, e - i - 1); i = e;
        if (!path.empty() && !file_exists(join(romfs, path))) return false;
    }
    return true;
}

// The Randovania section's buttons were given something that is not a seed (mod_import_folder)
static const char* const RANDOVANIA_NOT_A_SEED = "No Randovania seed there. Choose the folder you exported the seed to (it holds patcher.json and a DreadRandovania or contents folder), or a .zip of it.";

static std::string g_rando_last;   // the name of the seed the last import installed ("" if it was not a seed)
const std::string& randovania_last_import() { return g_rando_last; }
static bool g_rando_only;          // the Mods page's Randovania buttons: anything that is not a seed is refused
void randovania_seeds_only(bool on) { g_rando_only = on; }

static bool import_randovania(const std::string& romfs, const std::string& patch,
                              const std::string& target, std::string* err);

// A seed's import: names it (see above), checks it is whole, keeps its saves apart from an earlier seed that had the same
// name, copies it in and turns it on (every other seed off).
static bool randovania_install(const std::string& src, const std::string& romfs, const std::string& patch,
                               std::string name, std::string* err) {
    g_rando_last.clear();
    if (!randovania_complete(romfs)) {
        if (err) *err = "This Randovania export is incomplete: files it lists are missing. Export the seed again into a new, empty folder (or unpack the whole .zip) and add it again.";
        return false;
    }
    const std::string id = randovania_seed_id(src);
    if (name.find_first_of("\\/") != std::string::npos) {   // it becomes a folder in mods and one in the saves
        if (err) *err = "This mod's folder name can't be used: nothing was installed.";
        return false;
    }
    if (randovania_generic_name(name)) name = id.empty() ? "Randovania " + now_stamp() : "Randovania " + id;
    std::string target = join(mods_dir(), name);
    auto seed_of = [](const std::string& n) { return read_text(join(join(join(P.saves, "randovania"), n), "seed.txt")); };
    if ((dir_exists(target) || file_exists(target)) && !id.empty() && mod_is_seed(name) && seed_of(name) == id) {
        if (err) *err = "This seed is already installed. Pick it under RANDOVANIA > Seed.";   // the same export added again
        return false;
    }
    if ((dir_exists(target) || file_exists(target)) && !id.empty() && name.find(id) == std::string::npos) {
        name += " " + id; target = join(mods_dir(), name);   // another seed already uses the folder's name
    }
    if (dir_exists(target) || file_exists(target)) {
        if (err) *err = mod_is_seed(name) ? "This seed is already installed. Pick it under RANDOVANIA > Seed."
                                          : "A mod with this name already exists. Remove it in Mods & Texture Packs before importing this Randovania seed.";
        return false;
    }
    // Saves left from an earlier seed of this name (removed since) belong to that seed: moved aside, never deleted
    const std::string saves = join(join(P.saves, "randovania"), name), tag = join(saves, "seed.txt");
    if (dir_exists(saves) && (id.empty() || read_text(tag) != id)
        && !publish_randovania_stage(saves, saves + " (earlier seed " + now_stamp() + ")")) {
        if (err) *err = "The saves of an earlier seed with this name could not be moved aside. Close the game and try again.";
        return false;
    }
    if (!import_randovania(romfs, patch, target, err)) return false;
    if (!id.empty() && make_dirs(saves)) write_text(tag, id);
    auto m = mods_list(); randovania_only(m, name); mods_write(m);
    g_rando_last = name;
    return true;
}

static bool import_randovania(const std::string& romfs, const std::string& patch,
                              const std::string& target, std::string* err) {
    if (dir_exists(target) || file_exists(target)) {
        if (err) *err = "A mod with this name already exists. Remove it in Mods & Texture Packs before importing this Randovania seed.";
        return false;
    }
    // Stage away from mods so a failed copy cannot be loaded as a partial seed.
    std::string staging = join(P.data, "randovania-import-" + now_stamp());
    if (!create_randovania_stage(staging)) {
        if (err) *err = "Could not create the Randovania import folder.";
        return false;
    }
    bool ok = copy_tree(romfs, join(staging, "romfs"), err, true);
    if (ok && (!write_text(join(staging, SWR_RANDOVANIA_MARKER), patch)
               || !make_dirs(mods_dir()) || !publish_randovania_stage(staging, target))) {
        if (err) *err = "Could not finish installing the Randovania seed.";
        ok = false;
    }
    if (!ok) clean_randovania_stage(staging);
    return ok;
}
