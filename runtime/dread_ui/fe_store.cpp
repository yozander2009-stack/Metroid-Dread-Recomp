// Front end: the mod store, Metroid Dread mods on GameBanana (gamebanana.com, game 14275).
//
// Opened by the player from the MODS page; before that nothing goes over the network. One worker thread asks GameBanana
// one thing at a time (the mod list, then each mod's files and what they contain), at most a few requests a second;
// thumbnails and the mod the player opens go first. What never changes is kept in <cache>/gamebanana: a file's list
// of contents (by file id) and a mod's details (by mod id and its last change), and the images.
//
// GameBanana's public API (apiv11, as HedgeModManager and Reloaded-II use it):
//   Mod/Index?_aFilters[Generic_Game]=14275   the mods: name, author, category, screenshots, dates
//   Mod/<id>/ProfilePage                     description, credits, licence, files (size, MD5, virus scan result)
//   File/<id>/RawFileList                    the paths inside a file's archive, without downloading it
//   api.gamebanana.com Core/Item/Data        download counts, many mods in one request
// Installing (its own thread, one at a time): the file is downloaded from GameBanana (https only), its size and MD5 must
// be GameBanana's and its virus scan clean, then it goes in through the importer of Mods > Add (archive_extract,
// mod_import_folder: find_romfs; a mod.json mod through mod_import_code, which asks before installing program code).
// A file that is not a mod for this game (save files, programs, Randovania files, a ReShade add-on) is never installed:
// the store says what it is and links to its page. <mod folder>/.gamebanana records what was installed, for "update".
#include "fe.h"
#include <cstdio>
#include <cstring>
#include <cctype>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <set>
#include <thread>
#include <chrono>

namespace fs = std::filesystem;

namespace fe {

const char* const STORE_KIND_NAMES[SK_COUNT] = {"Textures", "Models", "Music and sound", "Videos", "Button icons", "Translation", "Code mod", "Gameplay changes", "Other"};

static const long long GAME_ID = 14275;
static std::string env_or(const char* name, const char* def) { const char* e = getenv(name); return e && *e ? e : def; }
// tests: a local server for each (http://127.0.0.1 is the only non-https address the fetchers take)
static std::string api() { return env_or("SWR_STORE_API", "https://gamebanana.com/apiv11"); }
static std::string old_api() { return env_or("SWR_STORE_OLD_API", "https://api.gamebanana.com"); }

static std::string lower(std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; }
static std::string slashes(std::string s) { for (auto& c : s) if (c == '\\') c = '/'; return s; }
static bool ends(const std::string& s, const char* e) { size_t n = strlen(e); return s.size() >= n && s.compare(s.size() - n, n, e) == 0; }
static std::string cache_dir() { return join(P.cache, "gamebanana"); }

// ---------------------------------------------------------------- HTML (descriptions, licences) to text
std::string store_html_text(const std::string& h) {
    std::string o; size_t i = 0;
    auto ent = [&](size_t at, size_t& len) -> std::string {
        static const char* const E[][2] = {{"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&#39;", "'"}, {"&apos;", "'"}, {"&nbsp;", " "}};
        for (auto& e : E) { size_t n = strlen(e[0]); if (!h.compare(at, n, e[0])) { len = n; return e[1]; } }
        if (h.compare(at, 2, "&#") == 0) {   // &#123; / &#x1F;
            size_t k = at + 2; bool hex = k < h.size() && (h[k] == 'x' || h[k] == 'X'); if (hex) k++;
            size_t s = k; while (k < h.size() && isxdigit((unsigned char)h[k]) && k - s < 8) k++;
            if (k > s && k < h.size() && h[k] == ';') {
                unsigned c = (unsigned)strtoul(h.substr(s, k - s).c_str(), nullptr, hex ? 16 : 10); len = k + 1 - at; std::string u;
                if (c == 0 || c > 0x10FFFF) return "";
                if (c < 0x80) u += (char)c; else if (c < 0x800) { u += (char)(0xC0 | c >> 6); u += (char)(0x80 | (c & 63)); }
                else if (c < 0x10000) { u += (char)(0xE0 | c >> 12); u += (char)(0x80 | (c >> 6 & 63)); u += (char)(0x80 | (c & 63)); }
                else { u += (char)(0xF0 | c >> 18); u += (char)(0x80 | (c >> 12 & 63)); u += (char)(0x80 | (c >> 6 & 63)); u += (char)(0x80 | (c & 63)); }
                return u;
            }
        }
        len = 1; return "&";
    };
    while (i < h.size()) {
        char c = h[i];
        if (c == '<') {
            size_t e = h.find('>', i); if (e == std::string::npos) break;
            std::string tag = lower(h.substr(i + 1, e - i - 1)); size_t sp = tag.find_first_of(" /\t\n"); std::string name = tag.substr(0, sp == 0 ? tag.find_first_of(" \t\n", 1) : sp);
            if (name == "br" || name == "br/" || name == "/p" || name == "/div" || name == "/h1" || name == "/h2" || name == "/h3" || name == "/li" || name == "/tr") o += '\n';
            else if (name == "li") o += "\xE2\x80\xA2 ";
            else if (name == "p" || name == "h1" || name == "h2" || name == "h3") { if (!o.empty() && o.back() != '\n') o += '\n'; }
            i = e + 1; continue;
        }
        if (c == '&') { size_t n; o += ent(i, n); i += n; continue; }
        if (c == '\r') { i++; continue; }
        if (c == '\n') { if (!o.empty() && o.back() != ' ' && o.back() != '\n') o += ' '; i++; continue; }   // HTML: a line break in the source is a space
        o += c; i++;
    }
    // at most one empty line in a row, no spaces at line ends
    std::string r; int nl = 0;
    for (char c : o) { if (c == '\n') { while (!r.empty() && r.back() == ' ') r.pop_back(); if (++nl <= 2) r += c; } else { if (nl || r.empty()) { if (c == ' ') continue; } nl = 0; r += c; } }
    while (!r.empty() && (r.back() == '\n' || r.back() == ' ')) r.pop_back();
    return r;
}

// ---------------------------------------------------------------- what a file holds (its RawFileList)
static bool program_ext(const std::string& l) { return ends(l, ".exe") || ends(l, ".dll") || ends(l, ".pyd") || ends(l, ".so") || ends(l, ".bat") || ends(l, ".cmd") || ends(l, ".ps1") || ends(l, ".sh") || ends(l, ".msi") || ends(l, ".jar"); }
static bool doc_ext(const std::string& l) { return ends(l, ".txt") || ends(l, ".md") || ends(l, ".pdf") || ends(l, ".png") || ends(l, ".jpg") || ends(l, ".jpeg") || ends(l, ".gif") || ends(l, ".ods") || ends(l, ".xlsx") || ends(l, ".docx") || ends(l, ".url") || ends(l, ".html"); }
// a RomFS root's folder in the archive without the console layout around it: "x/contents/010093801237C000/" -> "x"
static std::string strip_layout(std::string prefix) {
    while (!prefix.empty() && prefix.back() == '/') prefix.pop_back();
    const char* const tails[] = {"atmosphere/contents/010093801237c000", "atmosphere/titles/010093801237c000", "contents/010093801237c000", "titles/010093801237c000", "010093801237c000"};
    for (const char* t : tails) {
        std::string l = lower(prefix); size_t n = strlen(t);
        if (l.size() >= n && l.compare(l.size() - n, n, t) == 0 && (l.size() == n || l[l.size() - n - 1] == '/')) { prefix.resize(prefix.size() - n); break; }
    }
    while (!prefix.empty() && prefix.back() == '/') prefix.pop_back();
    return prefix;
}
static bool implicit_top(const std::string& c) {   // the game's own top folders: a RomFS laid out without a "romfs" folder
    static const char* const T[] = {"packs", "textures", "sounds", "system", "gui", "actors", "config.ini"};
    std::string l = lower(c); for (const char* t : T) if (l == t) return true; return false;
}
void store_classify(const std::vector<std::string>& paths, const std::string& category, StoreFile& f) {
    bool modjson = false, saves = false, program = false, rdv = false, reshade = false, nested = false, icons = false, model = false, players = false;
    std::string modjson_dir; int cnt[SK_COUNT] = {};
    std::set<std::string> roots; std::vector<std::pair<std::string, std::string>> files;   // original, lowercase
    for (auto& p0 : paths) {
        std::string p = slashes(p0); while (!p.empty() && (p.back() == '\r' || p.back() == ' ')) p.pop_back();
        while (!p.empty() && p[0] == '/') p.erase(0, 1);
        if (p.empty() || p.back() == '/') continue;
        files.push_back({p, lower(p)});
    }
    auto count = [&](const std::string& rel) {   // a RomFS path (lowercase)
        if (rel == "textures/gui/textures/nxcontrols.bctex" || rel == "textures/system/fonts/textures/occ_atlas.bctex") icons = true;
        if (ends(rel, ".bcmdl")) model = true;
        if (rel.rfind("packs/players/", 0) == 0 && ends(rel, ".pkg")) players = true;
        std::string base = rel.substr(rel.find_last_of('/') + 1);
        if (rel.rfind("system/localization/", 0) == 0 && ends(rel, ".txt") && base != "credits.txt") cnt[SK_TRANSLATION]++;
        else if (ends(rel, ".bctex")) cnt[SK_TEXTURE]++;
        else if (ends(rel, ".bfstm") || ends(rel, ".bwav") || ends(rel, ".bfwav") || ends(rel, ".bnk") || rel.rfind("sounds/", 0) == 0) cnt[SK_AUDIO]++;
        else if (ends(rel, ".webm")) cnt[SK_VIDEO]++;
        else if (!doc_ext(rel)) cnt[SK_GAMEPLAY]++;   // packs, config.ini, scripts, actor and map data
    };
    for (auto& fp : files) {
        const std::string &p = fp.first, &l = fp.second; std::string base = l.substr(l.find_last_of('/') + 1);
        if (base == "mod.json" && std::count(l.begin(), l.end(), '/') <= 1) { modjson = true; modjson_dir = p.find('/') == std::string::npos ? "" : p.substr(0, p.find('/')); }
        if (ends(l, ".bmssv")) saves = true;
        if (ends(l, ".rdvgame") || ends(l, ".rdvpreset")) rdv = true;
        if (ends(l, ".addon64") || ends(l, ".addon32") || base == "reshade64.dll" || base == "reshade32.dll") reshade = true;
        if (l.find(".zip/") != std::string::npos || l.find(".7z/") != std::string::npos || l.find(".rar/") != std::string::npos) { nested = true; continue; }   // an archive in the archive
        size_t r = l.rfind("romfs/", std::string::npos);
        while (r != std::string::npos && r > 0 && l[r - 1] != '/') r = r ? l.rfind("romfs/", r - 1) : std::string::npos;   // a whole folder name
        if (r != std::string::npos) { roots.insert(strip_layout(p.substr(0, r))); count(l.substr(r + 6)); }
        else if (program_ext(l)) program = true;
    }
    if (roots.empty() && !nested)   // no "romfs" folder: the game's own folders at the root or under one top folder
        for (auto& fp : files) {
            const std::string &p = fp.first, &l = fp.second; size_t s = l.find('/');
            std::string c0 = s == std::string::npos ? l : l.substr(0, s);
            if (implicit_top(c0)) { roots.insert(""); count(l); continue; }
            if (s == std::string::npos) continue;
            size_t s2 = l.find('/', s + 1); std::string c1 = s2 == std::string::npos ? l.substr(s + 1) : l.substr(s + 1, s2 - s - 1);
            if (implicit_top(c1)) { roots.insert(p.substr(0, s)); count(l.substr(s + 1)); }
        }
    f.variants.assign(roots.begin(), roots.end());
    if (modjson) { f.how = SH_CODE; f.kind = SK_CODE; f.variants = {modjson_dir}; return; }
    // saves are never installed (they would replace the player's); programs are not mods, even when they carry RomFS
    // files of their own (Randovania's open_dread_rando); a ReShade add-on goes next to the game, not in mods
    if (saves) f.how = SH_SAVES;
    else if (reshade) f.how = SH_RESHADE;
    else if (program) f.how = SH_PROGRAM;
    else if (!roots.empty()) f.how = SH_ROMFS;
    else if (rdv) f.how = SH_RANDOVANIA;
    else if (nested) f.how = SH_NESTED;
    else f.how = SH_NONE;
    if (f.how != SH_ROMFS) f.variants.clear();
    bool skins = lower(category) == "skins";
    int others = cnt[SK_TEXTURE] + cnt[SK_AUDIO] + cnt[SK_VIDEO] + cnt[SK_GAMEPLAY];
    if (icons && cnt[SK_TEXTURE] <= 2 && cnt[SK_TRANSLATION] == 0) f.kind = SK_ICONS;
    else if (model || (players && skins)) f.kind = SK_MODEL;
    else if (cnt[SK_TRANSLATION] > 0 && others == 0) f.kind = SK_TRANSLATION;   // text alone; with other files it is part of a bigger change
    else if (skins && cnt[SK_TEXTURE] > 0) f.kind = SK_TEXTURE;
    else {
        cnt[SK_GAMEPLAY] += cnt[SK_TRANSLATION];
        f.kind = SK_OTHER; int best = 0;
        for (int k : {SK_TEXTURE, SK_AUDIO, SK_VIDEO, SK_GAMEPLAY}) if (cnt[k] > best) { best = cnt[k]; f.kind = k; }
    }
    // a program's own data files say nothing about the mod (Randovania carries models): a plando is a gameplay change
    if (f.how == SH_PROGRAM || f.how == SH_RESHADE || f.how == SH_NESTED) f.kind = SK_OTHER;
    else if (f.how == SH_RANDOVANIA) f.kind = SK_GAMEPLAY;
}

// ---------------------------------------------------------------- state
struct Img { int state = 0, w = 0, h = 0; std::vector<unsigned char> px; };
static std::mutex g_mu; static std::condition_variable g_cv;
static StoreState g_st; static std::map<std::string, Img> g_img;
static std::deque<std::function<void()>> g_hi, g_lo;   // the screen's requests first, then the background's
static bool g_worker;
static StoreMod* find_mod(long long id) { for (auto& m : g_st.mods) if (m.id == id) return &m; return nullptr; }

static void worker() {
    auto last = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    for (;;) {
        std::function<void()> job;
        { std::unique_lock<std::mutex> l(g_mu); g_cv.wait(l, [] { return !g_hi.empty() || !g_lo.empty(); });
          if (!g_hi.empty()) { job = std::move(g_hi.front()); g_hi.pop_front(); } else { job = std::move(g_lo.front()); g_lo.pop_front(); } }
        // a little time between requests: GameBanana is a community site (images come from its CDN, they don't wait)
        auto now = std::chrono::steady_clock::now(); if (now - last < std::chrono::milliseconds(150)) std::this_thread::sleep_for(std::chrono::milliseconds(150) - (now - last));
        job(); last = std::chrono::steady_clock::now();
    }
}
static void post(bool hi, std::function<void()> f) {
    std::lock_guard<std::mutex> l(g_mu);
    if (!g_worker) { g_worker = true; std::thread(worker).detach(); }
    (hi ? g_hi : g_lo).push_back(std::move(f)); g_cv.notify_one();
}
static bool get_json(const std::string& url, Json& j, std::string* err) {
    std::string body; if (!http_fetch(url, &body, "", err)) return false;
    if (!json_parse(body, j)) { *err = "GameBanana's answer was not understood"; return false; }
    return true;
}
// a cached answer that never changes for this key (file lists, a mod's details at its last change)
static std::string cached(const std::string& name) { return read_text(join(cache_dir(), name)); }
static void cache_put(const std::string& name, const std::string& data) { make_dirs(cache_dir()); write_text(join(cache_dir(), name), data); }

static void parse_files(const Json& arr, StoreMod& m) {
    std::vector<StoreFile> old = m.files; m.files.clear();
    for (auto& x : arr.a) {
        if (x.t != Json::OBJ) continue;
        StoreFile f; f.id = x["_idRow"].num(); f.name = x["_sFile"].str(); f.size = x["_nFilesize"].num(); f.added = x["_tsDateAdded"].num();
        f.downloads = x["_nDownloadCount"].num(); f.md5 = lower(x["_sMd5Checksum"].str()); f.archived = x["_bIsArchived"].b;
        f.note = store_html_text(x["_sDescription"].str());
        // GameBanana scans every upload: only files it found clean are installed
        f.clean = x["_sAvResult"].str() == "clean" && x["_sAnalysisResult"].str() == "ok";
        if (!f.id) continue;
        for (auto& o : old) if (o.id == f.id && o.listed == 2) { f.listed = 2; f.kind = o.kind; f.how = o.how; f.variants = o.variants; }
        m.files.push_back(f);
    }
    std::sort(m.files.begin(), m.files.end(), [](const StoreFile& a, const StoreFile& b) { return a.added > b.added; });
}
static void mod_kind(StoreMod& m) {   // the newest installable file's kind, else the newest file's; -1 until known
    m.kind = -1;
    for (auto& f : m.files) if (!f.archived && f.listed == 2 && (f.how == SH_ROMFS || f.how == SH_CODE)) { m.kind = f.kind; return; }
    for (auto& f : m.files) if (!f.archived && f.listed == 2) { m.kind = f.kind; return; }
}

static void list_file(long long mod, long long file) {   // what one file holds (cached forever: a file id's contents never change)
    std::string name = "files-" + std::to_string(file) + ".txt", t = cached(name), err;
    bool ok = !t.empty();
    if (!ok) { ok = http_fetch(api() + "/File/" + std::to_string(file) + "/RawFileList", &t, "", &err) && !t.empty() && t[0] != '{' && t[0] != '<'; if (ok) cache_put(name, t); }
    std::vector<std::string> paths; size_t i = 0;
    while (ok && i < t.size()) { size_t e = t.find('\n', i); if (e == std::string::npos) e = t.size(); paths.push_back(t.substr(i, e - i)); i = e + 1; }
    std::lock_guard<std::mutex> l(g_mu); StoreMod* m = find_mod(mod); if (!m) return;
    for (auto& f : m->files) if (f.id == file) { if (ok) { store_classify(paths, m->category, f); f.listed = 2; } else f.listed = 3; }
    mod_kind(*m);
}
static void queue_lists(StoreMod& m, bool hi) {   // under g_mu
    for (auto& f : m.files) if (!f.archived && f.listed == 0) { f.listed = 1; long long mid = m.id, fid = f.id; (hi ? g_hi : g_lo).push_back([mid, fid] { list_file(mid, fid); }); }
    g_cv.notify_one();
}
// a mod's page (ProfilePage): description, credits, licence, files. Cached by its last change; the download counts
// stay those of the mod list
static void load_details(long long id, bool hi) {
    long long modified; { std::lock_guard<std::mutex> l(g_mu); StoreMod* m = find_mod(id); if (!m) return; modified = m->modified; }
    std::string name = "mod-" + std::to_string(id) + "-" + std::to_string(modified) + ".json", body = cached(name), err;
    Json j; bool ok = !body.empty() && json_parse(body, j) && j.t == Json::OBJ;
    if (!ok) { ok = http_fetch(api() + "/Mod/" + std::to_string(id) + "/ProfilePage", &body, "", &err) && json_parse(body, j) && j.t == Json::OBJ && j["_aFiles"].t == Json::ARR;
               if (ok) cache_put(name, body); else if (err.empty()) err = "GameBanana's answer was not understood"; }
    std::lock_guard<std::mutex> l(g_mu); StoreMod* m = find_mod(id); if (!m) return;
    if (!ok) { m->details = 3; m->error = err; return; }
    m->text = store_html_text(j["_sText"].str()); if (m->text.empty()) m->text = store_html_text(j["_sDescription"].str());
    m->license = store_html_text(j["_sLicense"].str());
    for (auto& y : j["_aLicenseChecklist"]["yes"].a) if (y.t == Json::STR) m->license += (m->license.empty() ? "" : "\n") + std::string("\xE2\x9C\x93 ") + y.s;
    m->credits.clear();
    for (auto& g : j["_aCredits"].a) for (auto& a : g["_aAuthors"].a) {
        std::string n = a["_sName"].str(), role = a["_sRole"].str(); if (n.empty()) continue;
        m->credits.push_back(n + (role.empty() ? "" : " (" + role + ")"));
    }
    if (j["_nDownloadCount"].t == Json::NUM && m->downloads < 0) m->downloads = j["_nDownloadCount"].num();
    parse_files(j["_aFiles"], *m); m->details = 2; mod_kind(*m);
    queue_lists(*m, hi);
}

static void parse_mod(const Json& r, StoreMod& m) {
    m.id = r["_idRow"].num(); m.name = store_html_text(r["_sName"].str()); m.url = r["_sProfileUrl"].str();
    m.author = r["_aSubmitter"]["_sName"].str(); m.author_url = r["_aSubmitter"]["_sProfileUrl"].str();
    m.category = r["_aRootCategory"]["_sName"].str(); m.version = r["_sVersion"].str();
    m.added = r["_tsDateAdded"].num(); m.modified = r["_tsDateModified"].num(); m.updated = r["_tsDateUpdated"].num(); if (!m.updated) m.updated = m.added;
    m.likes = r["_nLikeCount"].num(); m.views = r["_nViewCount"].num(); m.content_rated = r["_bHasContentRatings"].b;
    for (auto& im : r["_aPreviewMedia"]["_aImages"].a) {
        std::string base = im["_sBaseUrl"].str(), big = im["_sFile530"].str(), small = im["_sFile220"].str(), full = im["_sFile"].str();
        if (base.rfind("https://", 0) != 0 && base.rfind("http://127.0.0.1", 0) != 0) continue;
        if (m.thumb.empty()) m.thumb = base + "/" + (!small.empty() ? small : !big.empty() ? big : full);
        if (m.images.size() < 12) m.images.push_back(base + "/" + (!big.empty() ? big : full));
    }
    if (m.url.rfind("https://", 0) != 0) m.url = "https://gamebanana.com/mods/" + std::to_string(m.id);
}
static void load_list() {
    std::vector<StoreMod> mods; std::string err; bool ok = true;
    for (int page = 1; page <= 20; page++) {
        Json j; if (!get_json(api() + "/Mod/Index?_nPage=" + std::to_string(page) + "&_nPerpage=50&_aFilters%5BGeneric_Game%5D=" + std::to_string(GAME_ID) + "&_sSort=Generic_Newest", j, &err)) { ok = false; break; }
        const Json& recs = j["_aRecords"]; if (recs.t != Json::ARR) { ok = false; err = "GameBanana's answer was not understood"; break; }
        for (auto& r : recs.a) {
            if (r.t != Json::OBJ || r["_sModelName"].str() != "Mod" || r["_bIsObsolete"].b || r["_bIsPrivate"].b || r["_bIsTrashed"].b || r["_bIsWithheld"].b) continue;
            StoreMod m; parse_mod(r, m);
            if (m.id && !m.content_rated) mods.push_back(m);   // rated content (GameBanana's content ratings) is left out
        }
        if (j["_aMetadata"]["_bIsComplete"].b || recs.a.size() < 50) break;
    }
    if (ok) {   // download counts: the old API takes many mods in one request
        for (size_t i = 0; i < mods.size(); i += 40) {
            std::string q;
            for (size_t k = i; k < mods.size() && k < i + 40; k++) q += "itemtype[]=Mod&itemid[]=" + std::to_string(mods[k].id) + "&fields[]=downloads&";
            Json j; std::string e2;
            if (!get_json(old_api() + "/Core/Item/Data?" + q + "return_keys=1", j, &e2) || j.t != Json::ARR) continue;   // the counts are a nicety: the list works without them
            for (size_t k = 0; k < j.a.size() && i + k < mods.size(); k++) if (j.a[k]["downloads"].t == Json::NUM) mods[i + k].downloads = j.a[k]["downloads"].num();
        }
    }
    std::lock_guard<std::mutex> l(g_mu);
    if (!ok) { g_st.stage = 3; g_st.error = err; return; }
    // what is already known (details, file lists) stays
    for (auto& m : mods) if (StoreMod* o = find_mod(m.id)) if (o->modified == m.modified) { m.details = o->details == 1 ? 0 : o->details; m.text = o->text; m.license = o->license; m.credits = o->credits; m.files = o->files; m.kind = o->kind; for (auto& f : m.files) if (f.listed == 1) f.listed = 0; }
    g_st.mods = mods; g_st.stage = 2; g_st.error.clear();
    // in the background: every mod's files and what they hold, for its type (cached: only new or changed mods ask)
    for (auto& m : g_st.mods) if (m.details == 0) { m.details = 1; long long id = m.id; g_lo.push_back([id] { load_details(id, false); }); }
    g_cv.notify_one();
}

void store_open(bool reload) {
    { std::lock_guard<std::mutex> l(g_mu); if (g_st.stage == 1 || (g_st.stage != 0 && !reload)) return; g_st.stage = 1; }   // a failure waits for "Try again"
    post(true, load_list);
}
StoreState store_state() {
    std::lock_guard<std::mutex> l(g_mu); StoreState s = g_st;
    s.listing = (int)(g_hi.size() + g_lo.size());
    return s;
}
void store_details(long long id) {
    std::lock_guard<std::mutex> l(g_mu); StoreMod* m = find_mod(id); if (!m) return;
    if (m->details == 2) { queue_lists(*m, true); return; }
    if (m->details == 1) {   // waiting in the background queue: ask it now
        g_hi.push_back([id] { load_details(id, true); }); g_cv.notify_one(); m->details = 1; return; }
    m->details = 1; g_hi.push_back([id] { load_details(id, true); }); g_cv.notify_one();
    if (!g_worker) { g_worker = true; std::thread(worker).detach(); }
}

// ---------------------------------------------------------------- images
static void load_image(std::string url) {
    std::string base = url.substr(url.find_last_of('/') + 1), safe;
    for (char c : base) safe += (isalnum((unsigned char)c) || c == '.' || c == '-' || c == '_') ? c : '_';
    std::string name = "img-" + safe, bytes = cached(name), err;
    if (bytes.empty() && http_fetch(url, &bytes, "", &err) && !bytes.empty()) cache_put(name, bytes);
    Img im; im.state = 3;
    if (!bytes.empty() && image_decode(bytes, &im.w, &im.h, &im.px) && im.w > 0 && im.h > 0) im.state = 2;
    std::lock_guard<std::mutex> l(g_mu); Img& d = g_img[url]; d = std::move(im); if (d.state == 2) d.state = 4;   // 4: decoded, not taken yet
}
bool store_image_take(const std::string& url, int* w, int* h, std::vector<unsigned char>* rgba) {
    if (url.empty()) return false;
    std::lock_guard<std::mutex> l(g_mu);
    auto it = g_img.find(url);
    if (it == g_img.end()) { g_img[url].state = 1; g_hi.push_back([url] { load_image(url); }); g_cv.notify_one(); if (!g_worker) { g_worker = true; std::thread(worker).detach(); } return false; }
    if (it->second.state != 4) return false;
    *w = it->second.w; *h = it->second.h; rgba->swap(it->second.px); it->second.state = 2; it->second.px.clear();
    return true;
}
int store_image_state(const std::string& url) { std::lock_guard<std::mutex> l(g_mu); auto it = g_img.find(url); return it == g_img.end() ? 0 : it->second.state == 4 ? 1 : it->second.state; }

// ---------------------------------------------------------------- installed mods: <mod folder>/.gamebanana
std::vector<StoreLocal> store_installed() {
    std::vector<StoreLocal> out;
    for (auto& m : mods_list()) {
        std::string t = read_text(join(join(mods_dir(), m.name), ".gamebanana")); if (t.empty()) continue;
        StoreLocal s; s.folder = m.name; size_t i = 0;
        while (i < t.size()) { size_t e = t.find('\n', i); if (e == std::string::npos) e = t.size(); std::string l = t.substr(i, e - i); i = e + 1;
            size_t q = l.find('='); if (q == std::string::npos) continue; std::string k = l.substr(0, q); long long v = atoll(l.c_str() + q + 1);
            if (k == "mod") s.mod = v; else if (k == "file") s.file = v; else if (k == "added") s.added = v; }
        if (s.mod) out.push_back(s);
    }
    return out;
}
static void write_record(const std::string& folder, const StoreMod& m, const StoreFile& f) {
    write_text(join(join(mods_dir(), folder), ".gamebanana"),
               "# Installed from GameBanana by the Play screen's mod store\nmod=" + std::to_string(m.id) + "\nfile=" + std::to_string(f.id) +
               "\nadded=" + std::to_string(f.added) + "\nname=" + m.name + "\nauthor=" + m.author + "\nfilename=" + f.name + "\nurl=" + m.url + "\n");
}

// ---------------------------------------------------------------- installing
static std::mutex g_imu; static StoreInstall g_in; static std::string g_in_part; static long long g_in_expect;
static std::string g_code_root, g_code_tmp, g_code_name; static StoreMod g_code_mod; static StoreFile g_code_file;   // a mod.json mod waiting for store_install_finish
static void in_set(int stage, const std::string& what, const std::string& error = "") { std::lock_guard<std::mutex> l(g_imu); g_in.stage = stage; g_in.what = what; g_in.error = error; if (stage != 1) g_in_part.clear(); }
StoreInstall store_install_state() {
    std::lock_guard<std::mutex> l(g_imu); StoreInstall s = g_in;
    if (!g_in_part.empty() && g_in_expect > 0) { long long n = file_size(g_in_part); s.pct = n > 0 ? (float)std::min(1.0, (double)n / (double)g_in_expect) : 0.0f; }
    return s;
}
void store_install_ack() { std::lock_guard<std::mutex> l(g_imu); if (g_in.stage == 2 || g_in.stage == 3) { g_in = StoreInstall(); } }

static std::string folder_name(const StoreMod& m, const StoreFile& f, const std::string& variant) {
    for (int i = 0; i < 3; i++) if (std::string(ICON_PACKS[i].url) == "https://gamebanana.com/dl/" + std::to_string(f.id)) return ICON_PACKS[i].name;   // Controls > Button icons finds it by name
    std::string n = m.name;
    if (f.variants.size() > 1 && !variant.empty()) n += " - " + variant.substr(variant.find_last_of('/') + 1);
    std::string o;   // characters Windows can't name a folder with become a space; runs of spaces become one ("Suit: Slight" -> "Suit Slight")
    for (unsigned char c : n) { char k = (c < 32 || strchr("\\/:*?\"<>|", c)) ? ' ' : (char)c; if (!(k == ' ' && !o.empty() && o.back() == ' ')) o += k; }
    size_t a = o.find_first_not_of(' '); o = a == std::string::npos ? "" : o.substr(a);
    while (!o.empty() && (o.back() == ' ' || o.back() == '.')) o.pop_back();
    if (o.size() > 80) { o.resize(80); while (!o.empty() && ((unsigned char)o.back() & 0xC0) == 0x80) o.pop_back(); if (!o.empty() && (unsigned char)o.back() >= 0xC0) o.pop_back(); }
    if (o.empty() || o == "." || o == "..") o = "gamebanana-" + std::to_string(m.id);
    return o;
}
static long long record_mod(const std::string& folder) {
    std::string t = read_text(join(join(mods_dir(), folder), ".gamebanana")); size_t i = t.find("\nmod="); return i == std::string::npos ? 0 : atoll(t.c_str() + i + 5);
}

static std::string u8s(const fs::path& p) { auto s = p.u8string(); return std::string(s.begin(), s.end()); }
static bool icon_pack_name(const std::string& n) { for (int i = 0; i < 3; i++) if (n == ICON_PACKS[i].name) return true; return false; }
static const char* const OLD_PREFIX = ".store-old-";   // the previous version of a mod while its update goes in
// the load order as it was, with the mods added since at its end and the store's temporary folders left out
static void order_keep(const std::vector<Mod>& before) {
    std::vector<Mod> now = mods_list(), out;
    for (auto& b : before) for (auto& n : now) if (n.name == b.name) { Mod k = n; k.enabled = b.enabled; out.push_back(k); }
    for (auto& n : now) if (std::none_of(out.begin(), out.end(), [&](const Mod& o) { return o.name == n.name; })) out.push_back(n);
    out.erase(std::remove_if(out.begin(), out.end(), [](const Mod& o) { return o.name.rfind(OLD_PREFIX, 0) == 0; }), out.end());
    mods_write(out);
}
static void install_thread(StoreMod m, StoreFile f, int variant) {
    std::error_code ec; fs::path t = fs::temp_directory_path(ec);
    static std::atomic<int> seq{0};   // two installs of one file in the same second must not share a folder (the first one's is being removed)
    std::string tmp = join(ec ? mods_dir() : u8s(t), "dreadstore-" + std::to_string(f.id) + "-" + now_stamp() + "-" + std::to_string(++seq));
    make_dirs(tmp);
    struct Clean { std::string d; bool keep = false; ~Clean() { if (!keep) { std::error_code e; fs::remove_all(fs::u8path(d), e); } } } clean{tmp};
    size_t dot = f.name.find_last_of('.'); std::string ext = dot == std::string::npos ? ".bin" : lower(f.name.substr(dot));
    for (char c : ext) if (!isalnum((unsigned char)c) && c != '.') { ext = ".bin"; break; }
    std::string part = join(tmp, "download" + ext), err;
    { std::lock_guard<std::mutex> l(g_imu); g_in_part = part; g_in_expect = f.size; g_in.what = "Downloading..."; }
    const char* dl = getenv("SWR_STORE_DL");   // tests: a local server
    std::string url = (dl && *dl ? std::string(dl) : std::string("https://gamebanana.com/dl")) + "/" + std::to_string(f.id);
    bool got = false;   // a slow answer from GameBanana's file servers (a timeout) is tried again twice
    for (int i = 0; i < 3 && !got; i++) { if (i) std::this_thread::sleep_for(std::chrono::seconds(2 * i)); err.clear(); got = http_fetch(url, nullptr, part, &err); }
    if (!got) { in_set(3, "", trf("Download failed: %s", tr(err).c_str())); return; }
    in_set(1, "Checking the download...");
    if (file_size(part) != f.size) { in_set(3, "", "The download is not the file GameBanana lists (its size differs): nothing was installed."); return; }
    if (f.md5.size() != 32 || md5_file(part) != f.md5) { in_set(3, "", "The download is not the file GameBanana lists (its MD5 checksum differs): nothing was installed."); return; }
    in_set(1, "Unpacking...");
    std::string x = join(tmp, "x");
    if (!archive_extract(part, x, &err)) { in_set(3, "", err.empty() ? "The download could not be unpacked." : err); return; }
    fs::remove(fs::u8path(part), ec);   // the archive is not needed any more (big mods: less space at once)
    std::string v = variant >= 0 && variant < (int)f.variants.size() ? f.variants[variant] : "", src = v.empty() ? x : join(x, v);
    if (("/" + v + "/").find("/../") != std::string::npos || !dir_exists(src)) {   // the list's folder names come from the archive: never out of x
        in_set(3, "", "The archive's folders differ from GameBanana's list of its contents: nothing was installed."); return; }
    if (f.how == SH_CODE) {   // its question ("program code ... install?") is asked on the screen's thread
        if (!file_exists(join(src, "mod.json"))) { in_set(3, "", "The archive's folders differ from GameBanana's list of its contents: nothing was installed."); return; }
        std::lock_guard<std::mutex> l(g_imu); g_code_root = src; g_code_tmp = tmp; g_code_name = folder_name(m, f, ""); g_code_mod = m; g_code_file = f;
        clean.keep = true; g_in.stage = 4; g_in.what = "Waiting for your answer..."; g_in_part.clear(); return;
    }
    in_set(1, "Installing...");
    std::vector<Mod> before = mods_list();
    std::string name = folder_name(m, f, v), dir = join(mods_dir(), name), old;
    if (dir_exists(dir)) {
        if (record_mod(name) == m.id || icon_pack_name(name)) {   // this mod's earlier install (or the same button-icon pack): replaced
            old = join(mods_dir(), OLD_PREFIX + now_stamp());
            fs::rename(fs::u8path(dir), fs::u8path(old), ec);
            if (ec) { in_set(3, "", "The mod's folder is in use (is the game running?): nothing was changed."); return; }
        } else {   // someone else's folder of that name: a new one beside it
            std::string base = name; for (int k = 2; dir_exists(join(mods_dir(), name)); k++) name = base + " (" + std::to_string(k) + ")";
            dir = join(mods_dir(), name);
        }
    }
    bool ok = mod_import_folder(src, name, &err);
    if (!ok) {
        fs::remove_all(fs::u8path(dir), ec);
        if (!old.empty()) fs::rename(fs::u8path(old), fs::u8path(dir), ec);
        order_keep(before);
        in_set(3, "", !err.empty() ? err : old.empty() ? "The mod could not be installed." : "The mod could not be installed: the version you had is back.");
        return;
    }
    write_record(name, m, f);
    if (!old.empty()) recycle(old);   // to the Recycle Bin / trash, as REMOVE does
    order_keep(before);
    { std::lock_guard<std::mutex> l(g_imu); g_in.folder = name; }
    in_set(2, "Installed");
}
void store_install(long long mod, long long file, int variant) {
    StoreMod m; StoreFile f; bool found = false;
    { std::lock_guard<std::mutex> l(g_mu); StoreMod* p = find_mod(mod);
      if (p) for (auto& x : p->files) if (x.id == file) { m = *p; f = x; found = true; } }
    std::lock_guard<std::mutex> l(g_imu);
    if (g_in.stage == 1 || g_in.stage == 4) return;   // one at a time
    g_in = StoreInstall(); g_in.mod = mod; g_in.file = file;
    if (import_busy()) { g_in.stage = 3; g_in.error = "Another mod is being installed: try again when it is done."; return; }
    if (!found || f.listed != 2) { g_in.stage = 3; g_in.error = "This file's contents are not known yet: try again in a moment."; return; }
    if (f.archived || !f.clean) { g_in.stage = 3; g_in.error = "GameBanana has not passed this file (virus scan): it is not installed."; return; }
    if (f.how != SH_ROMFS && f.how != SH_CODE) { g_in.stage = 3; g_in.error = "This file is not a mod the game can load: see the mod's page on GameBanana."; return; }
    if (f.size <= 0 || f.size > (8ll << 30)) { g_in.stage = 3; g_in.error = "This file's size is not listed: it is not installed."; return; }
    if (variant < 0 || variant >= (int)f.variants.size()) variant = 0;
    g_in.stage = 1; g_in.what = "Starting...";
    std::thread(install_thread, m, f, variant).detach();
}
void store_install_finish() {
    std::string root, tmp, name; StoreMod m; StoreFile f;
    { std::lock_guard<std::mutex> l(g_imu); if (g_in.stage != 4) return; root = g_code_root; tmp = g_code_tmp; name = g_code_name; m = g_code_mod; f = g_code_file; g_in.what = "Installing..."; }
    struct Clean { std::string d; ~Clean() { std::error_code e; fs::remove_all(fs::u8path(d), e); } } clean{tmp};
    std::vector<Mod> before = mods_list(); std::string err, manifest = read_text(join(root, "mod.json"));
    int r = mod_import_code(root, name, &err);   // asks first when it holds program code, naming those files
    if (r != 1) { order_keep(before); in_set(3, "", err.empty() ? "The mod could not be installed." : err); return; }
    std::string folder;   // where mod.json's own rules put it (its repository's folder, its "folder", its plugin's name)
    for (auto& x : mods_list()) if (read_text(join(join(mods_dir(), x.name), "mod.json")) == manifest) { folder = x.name; break; }
    if (!folder.empty()) write_record(folder, m, f);
    order_keep(before);
    { std::lock_guard<std::mutex> l(g_imu); g_in.folder = folder; }
    in_set(2, "Installed");
}

} // namespace fe
