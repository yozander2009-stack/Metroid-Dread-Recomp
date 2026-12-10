// Included by the two platform importers after their filesystem helpers.
// A Randovania seed is recognised by Open Dread Rando's files: its 2.1.0 executable patch (.ips), RDVHASH, or the
// randomizer_powerup actors every Open Dread Rando export adds. Both output layouts work: DreadRandovania/{romfs,exefs} (Export Game) and
// contents/010093801237c000/romfs + exefs_patches (command-line PKG export). Only romfs is copied; the executable
// patch is done by the rebuilt game code, so an export without the .ips gets the known 2.1.0 patch as its marker.
static bool randovania_import_info(const std::string& root, const std::string& romfs,
                                   std::string& patch, std::string* err) {
    std::string path;
    bool duplicate = false, seed = false;
    walk(root, "", [&](const std::string& relative, bool dir, long long) {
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
