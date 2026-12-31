// Front end: a mod's own manifest (<data>/mods/<folder>/mod.json) and what the MODS page does with it.
//
//   "repo": "owner/name"            its GitHub repository: update check, What's New, About, Found a bug?
//   "asset": "Mod-{version}.zip"    the release file to install ({version} = the tag without a leading v)
//   "changelog": "CHANGELOG.md"     path in the repository (raw.githubusercontent.com/<repo>/HEAD/<path>); else the release notes
//   "folder": "mymod"               the folder in <data>/mods/ that importing its zip or folder installs it in
//   "keep": ["settings.ini", ...]   never replaced by an update (settings.ini, settings-*.ini and *.log are always kept)
//   "logs": ["mymod*.log"]          packed by Found a bug? with the game's own logs
//   "options": [{"key","type":"bool|choice|text","label","help","default","choices":[...]}]   written to <mod>/settings.ini
//   "author", "license", "description", "title", "version"
//
// The update check asks GitHub's API for the repository's latest release once per folder per run (an unauthenticated
// client gets 60 requests an hour). Installing downloads the asset, unpacks it in the temp folder, checks that it is a
// mod (mod.json at its root or inside one top folder), then copies it over the mod's folder. The front end runs before
// the game, so the mod's plugin DLLs are not loaded by this process; on Windows a file another running copy of the game
// holds is found before anything is replaced. Files the previous update installed and the new one no longer has are
// removed (.mod_files lists them), so an old plugin DLL is not loaded next to its replacement.
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#endif
#include "fe.h"
#include <cstdio>
#include <cstring>
#include <cctype>
#include <algorithm>
#include <filesystem>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <chrono>

namespace fs = std::filesystem;

namespace fe {

const char* const RECOMP_REPO = "yozander2009-stack/Metroid-Dread-Recomp";

std::string url_encode(const std::string& s) {
    std::string o; char b[4];
    for (unsigned char c : s) { if (isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~') o += (char)c; else { snprintf(b, sizeof b, "%%%02X", c); o += b; } }
    return o;
}

// ---------------------------------------------------------------- a small JSON reader (mod.json, GitHub's release answer; struct Json in fe.h)
struct JsonParser {
    const char* p; const char* e; int depth = 0;
    void ws() { while (p < e && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++; }
    static void utf8_put(std::string& o, unsigned c) {
        if (c < 0x80) o += (char)c; else if (c < 0x800) { o += (char)(0xC0 | c >> 6); o += (char)(0x80 | (c & 63)); }
        else if (c < 0x10000) { o += (char)(0xE0 | c >> 12); o += (char)(0x80 | (c >> 6 & 63)); o += (char)(0x80 | (c & 63)); }
        else { o += (char)(0xF0 | c >> 18); o += (char)(0x80 | (c >> 12 & 63)); o += (char)(0x80 | (c >> 6 & 63)); o += (char)(0x80 | (c & 63)); }
    }
    bool hex4(unsigned& v) { if (e - p < 4) return false; v = 0; for (int i = 0; i < 4; i++) { char c = *p++; v <<= 4; if (c >= '0' && c <= '9') v |= c - '0'; else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10; else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10; else return false; } return true; }
    bool string(std::string& o) {
        if (p >= e || *p != '"') return false; p++;
        while (p < e && *p != '"') {
            if (*p != '\\') { o += *p++; continue; }
            if (++p >= e) return false; char c = *p++;
            switch (c) { case 'n': o += '\n'; break; case 't': o += '\t'; break; case 'r': o += '\r'; break; case 'b': o += '\b'; break; case 'f': o += '\f'; break;
                case 'u': { unsigned v; if (!hex4(v)) return false;
                    if (v >= 0xD800 && v < 0xDC00 && e - p >= 6 && p[0] == '\\' && p[1] == 'u') { p += 2; unsigned w; if (!hex4(w)) return false; v = 0x10000 + ((v - 0xD800) << 10) + (w - 0xDC00); }
                    utf8_put(o, v); break; }
                default: o += c; }
        }
        if (p >= e) return false; p++; return true;
    }
    bool value(Json& v) {
        ws(); if (p >= e || ++depth > 64) return false;
        bool ok = true;
        if (*p == '{') { v.t = Json::OBJ; p++; ws(); if (p < e && *p == '}') p++;
            else for (;;) { ws(); std::string k; if (!string(k)) { ok = false; break; } ws(); if (p >= e || *p != ':') { ok = false; break; } p++;
                Json x; if (!value(x)) { ok = false; break; } v.o.emplace_back(k, std::move(x)); ws();
                if (p < e && *p == ',') { p++; continue; } if (p < e && *p == '}') { p++; break; } ok = false; break; } }
        else if (*p == '[') { v.t = Json::ARR; p++; ws(); if (p < e && *p == ']') p++;
            else for (;;) { Json x; if (!value(x)) { ok = false; break; } v.a.push_back(std::move(x)); ws();
                if (p < e && *p == ',') { p++; continue; } if (p < e && *p == ']') { p++; break; } ok = false; break; } }
        else if (*p == '"') { v.t = Json::STR; ok = string(v.s); }
        else if (!strncmp(p, "true", std::min<size_t>(4, e - p)) && e - p >= 4) { v.t = Json::BOOL; v.b = true; p += 4; }
        else if (!strncmp(p, "false", std::min<size_t>(5, e - p)) && e - p >= 5) { v.t = Json::BOOL; p += 5; }
        else if (!strncmp(p, "null", std::min<size_t>(4, e - p)) && e - p >= 4) { p += 4; }
        else { char* q; std::string num(p, std::min<size_t>(64, e - p)); v.n = strtod(num.c_str(), &q); if (q == num.c_str()) ok = false; else { v.t = Json::NUM; p += q - num.c_str(); } }
        depth--; return ok;
    }
};
bool json_parse(const std::string& s, Json& out) {
    JsonParser jp{s.data(), s.data() + s.size()};
    if (s.size() >= 3 && (unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF) jp.p += 3;   // a BOM (Notepad)
    return jp.value(out);
}

// ---------------------------------------------------------------- manifest
static fs::path fsp(const std::string& s) { return fs::u8path(s); }
static std::string fss(const fs::path& p) { auto s = p.u8string(); return std::string(s.begin(), s.end()); }   // C++17 and C++20 (char8_t)
static std::string lower(std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; }
static std::string slashes(std::string s) { for (auto& c : s) if (c == '\\') c = '/'; return s; }
static bool wild(const char* pat, const char* s) {   // * and ?, case ignored
    if (!*pat) return !*s;
    if (*pat == '*') { for (const char* t = s;; t++) { if (wild(pat + 1, t)) return true; if (!*t) return false; } }
    return *s && (*pat == '?' || tolower((unsigned char)*pat) == tolower((unsigned char)*s)) && wild(pat + 1, s + 1);
}
static bool matches(const std::vector<std::string>& pats, const std::string& rel) {   // a pattern with a / matches the path, else the file name
    std::string r = slashes(rel), base = r.substr(r.find_last_of('/') + 1);
    for (auto& p : pats) { std::string q = slashes(p); if (wild(q.c_str(), q.find('/') != std::string::npos ? r.c_str() : base.c_str())) return true; }
    return false;
}
static bool repo_ok(const std::string& r) {   // owner/name: GitHub's characters only (it goes into URLs)
    size_t s = r.find('/'); if (s == std::string::npos || s == 0 || s + 1 >= r.size() || r.find('/', s + 1) != std::string::npos) return false;
    for (char c : r) if (!(isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.' || c == '/')) return false;
    return r.find("..") == std::string::npos;
}

// the hook points the installed mods declare, as setup.ok "hooks" records those woven into the game code
// (dread/plugin_hooks.py fingerprint): "mod/name:kind@ADDR;" per hook, mods sorted, hooks in file order. Only these make
// the game code stale: a mod's other mod.json changes (version, options, text) need no rebuild.
static std::string fp_part(const std::string& s) {   // one '_' per character outside [A-Za-z0-9_.-], as Python's: so per UTF-8 sequence, not per byte
    std::string o;
    for (unsigned char c : s) { if ((c & 0xC0) == 0x80) continue; o += (c < 128 && (isalnum(c) || c == '_' || c == '-' || c == '.')) ? (char)c : '_'; }
    return o;
}
std::string mod_hooks_fingerprint() {
    std::vector<std::string> names; for (auto& m : mods_list()) names.push_back(m.name);
    std::sort(names.begin(), names.end());
    std::string out;
    for (auto& n : names) {
        std::string t = read_text(join(join(mods_dir(), n), "mod.json"));
        if (t.find("\"hooks\"") == std::string::npos) continue;
        Json j; if (!json_parse(t, j) || j.t != Json::OBJ) { out += fp_part(n) + "/!;"; continue; }   // setup will say what is wrong
        const Json& hs = j["hooks"]; if (hs.t != Json::ARR) continue;
        for (auto& h : hs.a) {
            std::string kind = h["kind"].t == Json::STR ? h["kind"].s : "label";
            unsigned long long at = h["at"].t == Json::STR ? strtoull(h["at"].s.c_str(), nullptr, 16) : h["at"].t == Json::NUM ? (unsigned long long)h["at"].n : 0;
            char a[24]; snprintf(a, sizeof a, "%llX", at);
            out += fp_part(n) + "/" + fp_part(h["name"].s) + ":" + kind + "@" + a + ";";
        }
    }
    return out;
}

ModInfo mod_info(const std::string& folder) {
    ModInfo m; m.folder = folder; m.dir = join(mods_dir(), folder); m.title = folder;
    std::string t = read_text(join(m.dir, "mod.json")); Json j;
    if (t.empty() || !json_parse(t, j) || j.t != Json::OBJ) return m;
    m.manifest = true;
    auto s = [&](const char* k, std::string& out) { if (j[k].t == Json::STR && !j[k].s.empty()) out = j[k].s; };
    s("title", m.title); s("version", m.version); s("description", m.description); s("author", m.author); s("license", m.license);
    s("repo", m.repo); s("asset", m.asset); s("changelog", m.changelog);
    if (!repo_ok(m.repo)) m.repo.clear();
    if (m.changelog.empty()) m.changelog = "CHANGELOG.md";
    if (m.changelog.find("..") != std::string::npos) m.changelog = "CHANGELOG.md";
    for (auto& x : j["keep"].a) if (x.t == Json::STR) m.keep.push_back(x.s);
    for (auto& x : j["logs"].a) if (x.t == Json::STR) m.logs.push_back(x.s);
    for (auto& x : j["options"].a) {
        if (x.t != Json::OBJ) continue; ModOption o;
        o.key = x["key"].str(); o.type = lower(x["type"].str("bool")); o.label = x["label"].str(); o.help = x["help"].str(); o.def = x["default"].str();
        for (auto& c : x["choices"].a) o.choices.push_back(c.str());
        bool key_ok = !o.key.empty() && o.key.size() < 64; for (char c : o.key) if (!(isalnum((unsigned char)c) || c == '_' || c == '-' || c == '.')) key_ok = false;
        if (!key_ok || (o.type != "bool" && o.type != "choice" && o.type != "text") || (o.type == "choice" && o.choices.empty())) continue;
        if (o.label.empty()) o.label = o.key;
        m.options.push_back(o);
    }
    return m;
}

// <mod>/settings.ini: key=value lines, the same file the plugin API's setting_get reads (plugin.c set_load)
static std::vector<std::string> ini_lines(const std::string& path) {
    std::vector<std::string> ls; std::string t = read_text(path); size_t i = 0;
    while (i < t.size()) { size_t e = t.find('\n', i); if (e == std::string::npos) e = t.size(); std::string l = t.substr(i, e - i); if (!l.empty() && l.back() == '\r') l.pop_back(); ls.push_back(l); i = e + 1; }
    return ls;
}
static bool ini_key_of(const std::string& l, std::string& k, std::string& v) {
    size_t eq = l.find('='); if (eq == std::string::npos || l.empty() || l[0] == '#' || l[0] == ';') return false;
    k = l.substr(0, eq); v = l.substr(eq + 1);
    auto trim = [](std::string& x) { while (!x.empty() && (x.back() == ' ' || x.back() == '\t')) x.pop_back(); size_t a = x.find_first_not_of(" \t"); x = a == std::string::npos ? "" : x.substr(a); };
    trim(k); trim(v); return true;
}
std::string mod_option_get(const ModInfo& m, const ModOption& o) {
    for (auto& l : ini_lines(join(m.dir, "settings.ini"))) { std::string k, v; if (ini_key_of(l, k, v) && k == o.key) return v; }
    return o.def;
}
void mod_option_set(const ModInfo& m, const std::string& key, const std::string& value) {
    std::string path = join(m.dir, "settings.ini"); auto ls = ini_lines(path); bool done = false;
    for (auto& l : ls) { std::string k, v; if (ini_key_of(l, k, v) && k == key) { l = key + "=" + value; done = true; } }
    if (!done) ls.push_back(key + "=" + value);
    std::string out; for (auto& l : ls) { out += l; out += "\n"; }
    write_text(path, out);
}

// ---------------------------------------------------------------- update state, one per folder
struct ModUp { ModUpdate pub; std::string tag, asset_url; bool checked = false; };
static std::mutex g_mu; static std::map<std::string, ModUp> g_up;
static void update_ask(const std::string& folder);
ModUpdate mod_update_state(const std::string& folder) {   // called every frame the screen shows the mod: a waiting question is asked here, on the screen's thread
    update_ask(folder);
    std::lock_guard<std::mutex> l(g_mu); auto it = g_up.find(folder); return it == g_up.end() ? ModUpdate() : it->second.pub;
}
static void up_set(const std::string& folder, ModUpStage st, const std::string& err = "") { std::lock_guard<std::mutex> l(g_mu); g_up[folder].pub.stage = st; g_up[folder].pub.error = err; }

static std::string strip_v(std::string v) { if (!v.empty() && (v[0] == 'v' || v[0] == 'V')) v.erase(0, 1); return v; }
// semver precedence: 0.2.0-rc.1 < 0.2.0-rc.2 < 0.2.0 < 0.2.1 (build metadata after + ignored)
static std::vector<std::string> split(const std::string& s, char c) { std::vector<std::string> r; size_t i = 0; for (;;) { size_t e = s.find(c, i); r.push_back(s.substr(i, e - i)); if (e == std::string::npos) return r; i = e + 1; } }
static bool numeric(const std::string& s) { return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return isdigit((unsigned char)c); }); }
static int vcmp(const std::string& a, const std::string& b) {
    auto parts = [](const std::string& v, std::string& core, std::string& pre) { std::string x = strip_v(v); x = x.substr(0, x.find('+')); size_t d = x.find('-'); core = x.substr(0, d); pre = d == std::string::npos ? "" : x.substr(d + 1); };
    std::string ca, pa, cb, pb; parts(a, ca, pa); parts(b, cb, pb);
    auto na = split(ca, '.'), nb = split(cb, '.');
    for (size_t i = 0; i < std::max(na.size(), nb.size()); i++) { long x = i < na.size() ? atol(na[i].c_str()) : 0, y = i < nb.size() ? atol(nb[i].c_str()) : 0; if (x != y) return x < y ? -1 : 1; }
    if (pa.empty() != pb.empty()) return pa.empty() ? 1 : -1;   // a pre-release is older than its release
    auto ia = split(pa, '.'), ib = split(pb, '.');
    for (size_t i = 0; i < std::min(ia.size(), ib.size()); i++) {
        bool xn = numeric(ia[i]), yn = numeric(ib[i]);
        if (xn && yn) { long x = atol(ia[i].c_str()), y = atol(ib[i].c_str()); if (x != y) return x < y ? -1 : 1; }
        else if (xn != yn) return xn ? -1 : 1;
        else if (ia[i] != ib[i]) return ia[i] < ib[i] ? -1 : 1;
    }
    return ia.size() == ib.size() ? 0 : ia.size() < ib.size() ? -1 : 1;
}
static std::string expand_asset(const std::string& pat, const std::string& tag) {
    std::string r = pat, v = strip_v(tag); size_t i;
    while ((i = r.find("{version}")) != std::string::npos) r.replace(i, 9, v);
    while ((i = r.find("{tag}")) != std::string::npos) r.replace(i, 5, tag);
    return r;
}
static std::string api_base() { const char* e = getenv("SWR_MOD_API_URL"); return e && *e ? e : "https://api.github.com"; }   // tests: a local server

// update channel: the mod's own "update_channel" option (Alpha: release candidates too); a mod without one: Stable
std::string mod_channel(const ModInfo& m) {
    for (auto& o : m.options) if (o.key == "update_channel") { std::string v = lower(mod_option_get(m, o)); return v == "alpha" ? "Alpha" : "Stable"; }
    return "Stable";
}

static void check_thread(std::string folder) {
    ModInfo m = mod_info(folder);
    { std::lock_guard<std::mutex> l(g_mu); g_up[folder].pub.channel = mod_channel(m); }
    if (m.repo.empty()) { up_set(folder, MU_IDLE); return; }
    std::string body, err;
    // the latest release, nothing else. Stable: GitHub's latest (pre-releases left out). Alpha: the newest release of all,
    // a release candidate included (the first one /releases lists)
    bool alpha = mod_channel(m) == "Alpha";
    if (!http_fetch(api_base() + "/repos/" + m.repo + (alpha ? "/releases" : "/releases/latest"), &body, "", &err)) {
        up_set(folder, MU_ERROR, err.find("no update information") != std::string::npos ? std::string(alpha ? "No release on GitHub yet" : "No stable release on GitHub yet (Alpha also gets release candidates)") : trf("Update check failed: %s", tr(err).c_str())); return; }
    Json doc; if (!json_parse(body, doc) || (doc.t != Json::OBJ && doc.t != Json::ARR)) { up_set(folder, MU_ERROR, "Update check failed: GitHub's answer was not understood"); return; }
    if (doc.t == Json::ARR && doc.a.empty()) { up_set(folder, MU_ERROR, "No release on GitHub yet"); return; }
    const Json& j = doc.t == Json::ARR ? doc.a[0] : doc;
    if (j.t != Json::OBJ || j["tag_name"].t != Json::STR) { up_set(folder, MU_ERROR, "Update check failed: GitHub's answer was not understood"); return; }
    std::string tag = j["tag_name"].s, want = m.asset.empty() ? "" : expand_asset(m.asset, tag), url;
    for (auto& a : j["assets"].a) {
        std::string n = a["name"].str(), u = a["browser_download_url"].str();
        if (u.rfind("https://", 0) != 0) continue;
        if (want.empty() ? lower(n).size() > 4 && lower(n).compare(n.size() - 4, 4, ".zip") == 0 : n == want) { url = u; break; }
    }
    std::lock_guard<std::mutex> l(g_mu); ModUp& u = g_up[folder];
    u.tag = tag; u.asset_url = url; u.pub.latest = strip_v(tag); u.pub.notes = j["body"].str(); u.pub.error.clear();
    if (m.version.empty() || vcmp(m.version, tag) < 0) {
        if (url.empty()) { u.pub.stage = MU_ERROR; u.pub.error = trf("Version %s is out, but its release has no %s", strip_v(tag).c_str(), want.empty() ? ".zip" : want.c_str()); }
        else u.pub.stage = MU_AVAILABLE;
    } else u.pub.stage = MU_CURRENT;
}
void mod_update_check(const std::string& folder, bool force) {
    { std::lock_guard<std::mutex> l(g_mu); ModUp& u = g_up[folder];
      if ((u.checked && !force) || u.pub.stage == MU_CHECKING || u.pub.stage == MU_INSTALLING) return;
      u.checked = true; u.pub.stage = MU_CHECKING; }
    std::thread(check_thread, folder).detach();
}

static void changelog_thread(std::string folder) {
    ModInfo m = mod_info(folder); std::string body, err; bool ok = false;
    if (!m.repo.empty()) {
        const char* e = getenv("SWR_MOD_RAW_URL");
        std::string base = e && *e ? e : "https://raw.githubusercontent.com";
        ok = http_fetch(base + "/" + m.repo + "/HEAD/" + m.changelog, &body, "", &err) && !body.empty();
    }
    std::lock_guard<std::mutex> l(g_mu); ModUp& u = g_up[folder];
    if (ok) { u.pub.changelog_text = body; u.pub.changelog = 2; }
    else if (!u.pub.notes.empty()) { u.pub.changelog_text = "## " + u.pub.latest + "\n" + u.pub.notes; u.pub.changelog = 2; }
    else { u.pub.changelog_text = m.repo.empty() ? std::string("This mod names no GitHub repository.") : trf("The changelog could not be loaded (%s).", tr(err).c_str()); u.pub.changelog = 3; }
}
void mod_changelog_load(const std::string& folder) {
    { std::lock_guard<std::mutex> l(g_mu); ModUp& u = g_up[folder]; if (u.pub.changelog == 1 || u.pub.changelog == 2) return; u.pub.changelog = 1; }
    std::thread(changelog_thread, folder).detach();
}

// ---------------------------------------------------------------- installing an update
static std::string temp_dir(const std::string& tag) {
    std::error_code ec; fs::path t = fs::temp_directory_path(ec); if (ec) t = fsp(mods_dir());
    return fss(t / fsp("dreadmod-" + tag + "-" + now_stamp()));
}
static bool in_use(const std::string& path) {   // another running copy of the game holds the file (a plugin DLL)
#ifdef _WIN32
    HANDLE h = CreateFileW(wide(path).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_SHARING_VIOLATION || GetLastError() == ERROR_LOCK_VIOLATION;
    CloseHandle(h);
#else
    (void)path;
#endif
    return false;
}
// libstdc++'s fs::copy_file(overwrite_existing) fails with "File exists" on Windows: the bytes through read_text / write_text
static bool copy_one(const std::string& src, const std::string& dst) {
    std::error_code ec; fs::create_directories(fsp(dst).parent_path(), ec);
    if (!file_exists(src)) return false;
    std::string d = read_text(src); if ((long long)d.size() != file_size(src)) return false;
    return write_text(dst, d) && file_size(dst) == (long long)d.size();
}
// a name from a package stays inside the mod's folder: no "..", and on Linux no "\" (there a "\" is part of the name, but join()
// makes it a "/": "..\..\x" would leave the folder)
static bool name_ok(const std::string& rel) {
#ifndef _WIN32
    if (rel.find('\\') != std::string::npos) return false;
#endif
    return ("/" + slashes(rel) + "/").find("/../") == std::string::npos;
}
static const char* const BAD_NAME = "This mod holds a file name that isn't allowed (\"..\" or a backslash): nothing was installed.";
static std::vector<std::string> files_below(const std::string& root, bool* names) { std::vector<std::string> r; walk_files(root, [&](const std::string& f) { if (!name_ok(f)) *names = false; r.push_back(slashes(f)); }); return r; }

// an unpacked mod: its program code (a plugin, anything that runs), and whether every name is allowed. whole = false: a
// folder could not be read (a path too long, no permission), so there may be more
static bool code_name(const std::string& file) {   // .dll, .exe, .so, and Linux's numbered libraries (libfoo.so.1.2)
    std::string n = lower(file); auto ends = [&](const char* e) { size_t l = strlen(e); return n.size() >= l && !n.compare(n.size() - l, l, e); };
    size_t v = n.rfind(".so.");
    return ends(".dll") || ends(".exe") || ends(".so") || (v != std::string::npos && n.find_first_not_of("0123456789.", v + 4) == std::string::npos);
}
struct TreeScan { std::vector<std::string> native; bool names = true, whole = true; };
static TreeScan scan_tree(const std::string& root) {
    TreeScan s; std::error_code ec, e2;
    for (auto it = fs::recursive_directory_iterator(fsp(root), ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (!name_ok(fss(it->path().filename()))) s.names = false;
        fs::file_type t = it->symlink_status(e2).type(); if (e2) s.whole = false;   // Windows, past 260 characters: the iterator steps over such a folder without an error
        if (code_name(fss(it->path().filename())) && t != fs::file_type::directory) {
            std::string rel = slashes(fss(fs::relative(it->path(), fsp(root), e2)));
            s.native.push_back(rel.empty() ? fss(it->path().filename()) : rel);
        }
    }
    if (ec) s.whole = false;
    return s;
}
// ---------------------------------------------------------------- program code the player allowed
// <data>/mod_code_allowed.txt, outside mods/ so that no mod can bring its own: a line "<SHA-256>  <folder>/<file>" per program
// file. Installing a mod on the MODS page asks and adds its files; a mod copied in by hand, or whose files changed since, is
// asked about before the game starts (mods_code_pending), and plugin.c loads no plugin that isn't on the list (fe_mod_code_ok)
static std::mutex g_code_mu; static std::vector<std::pair<std::string, std::string>> g_code; static bool g_code_read;   // hash, folder/file
static std::string code_list() { return join(P.data, "mod_code_allowed.txt"); }
static void code_read() {   // g_code_mu held
    if (g_code_read) return;
    g_code_read = true;
    for (auto& l : ini_lines(code_list())) if (l.size() > 66 && l[0] != '#' && l[64] == ' ') g_code.push_back({lower(l.substr(0, 64)), l.substr(66)});
}
static bool code_allowed(const std::string& hash, const std::string& as = "") {   // as: only as this folder/file
    if (hash.empty()) return false;   // unreadable: not allowed
    std::lock_guard<std::mutex> l(g_code_mu); code_read();
    return std::any_of(g_code.begin(), g_code.end(), [&](const std::pair<std::string, std::string>& c) { return c.first == hash && (as.empty() || c.second == as); });
}
static void code_write() {   // g_code_mu held. Not written (a full disk): it still counts for this start, and is asked again next time
    std::string s = "# Program files in mods that you allowed to run (SHA-256, file). Delete a line to be asked again.\n";
    for (auto& c : g_code) s += c.first + "  " + c.second + "\n";
    write_text(code_list(), s);
}
static void code_forget(const std::string& folder) {
    std::lock_guard<std::mutex> l(g_code_mu); code_read(); size_t n = g_code.size();
    g_code.erase(std::remove_if(g_code.begin(), g_code.end(), [&](const std::pair<std::string, std::string>& c) { return c.second.rfind(folder + "/", 0) == 0; }), g_code.end());
    if (g_code.size() != n) code_write();
}
static void code_allow(const std::string& folder, const std::vector<std::string>& files, const std::vector<std::string>& hashes) {
    std::lock_guard<std::mutex> l(g_code_mu); code_read();
    for (size_t i = 0; i < files.size() && i < hashes.size(); i++) {
        if (hashes[i].empty()) continue;
        std::string p = folder + "/" + files[i];
        g_code.erase(std::remove_if(g_code.begin(), g_code.end(), [&](const std::pair<std::string, std::string>& c) { return c.second == p; }), g_code.end());
        g_code.push_back({hashes[i], p});
    }
    code_write();
}
static std::vector<std::string> code_hashes(const std::string& root, const std::vector<std::string>& files) {
    std::vector<std::string> h; for (auto& f : files) h.push_back(lower(sha256_file(join(root, f)))); return h;
}
// the program files of an installed mod that this system can run; empty when nothing in plugin/ is loaded here
static std::vector<std::string> code_files(const std::string& dir) {
#ifdef _WIN32
    const char* const lib = ".dll"; auto here = [](const std::string& f) { std::string e = lower(fss(fsp(f).extension())); return e == ".dll" || e == ".exe"; };
#else
    const char* const lib = ".so"; auto here = [](const std::string& f) { std::string e = lower(fss(fsp(f).extension())); return e != ".dll" && e != ".exe"; };
#endif
    std::vector<std::string> r; std::error_code ec;
    for (auto it = fs::directory_iterator(fsp(join(dir, "plugin")), ec); !ec && it != fs::directory_iterator(); it.increment(ec))   // what plugin.c loads, behind a linked folder too
        if (lower(fss(it->path().extension())) == lib) r.push_back("plugin/" + fss(it->path().filename()));
    if (r.empty()) return r;
    for (auto& f : scan_tree(dir).native) if (here(f) && std::find(r.begin(), r.end(), f) == r.end()) r.push_back(f);
    std::sort(r.begin(), r.end()); return r;
}
std::vector<ModCode> mods_code_pending() {
    std::vector<ModCode> r; std::error_code ec; bool any = false;
    for (auto it = fs::directory_iterator(fsp(mods_dir()), ec); !any && !ec && it != fs::directory_iterator(); it.increment(ec)) any = dir_exists(join(fss(it->path()), "plugin"));
    if (!any) return r;   // mods_list() measures every mod: only when one has code
    IniFile ini; ini.load(P.ini); const LangPack* const chosen = lang_pack_of(atoi(ini.get("language", "1").c_str()));
    for (auto& m : mods_list()) {
        if (!m.enabled) continue;
        const LangPack* k = lang_pack_named(m.name.c_str()); if (k && k != chosen) continue;   // a fan translation's code runs only with its language (plugin.c)
        std::string dir = join(mods_dir(), m.name); std::vector<std::string> f = code_files(dir), h = code_hashes(dir, f);
        ModCode c; c.folder = m.name;
        for (size_t i = 0; i < f.size(); i++) if (!h[i].empty() && !code_allowed(h[i])) {   // unreadable: a yes could not be kept, plugin.c doesn't load it
            c.files.push_back(f[i]); c.hashes.push_back(h[i]);
            std::lock_guard<std::mutex> l(g_code_mu); for (auto& k : g_code) if (k.second == m.name + "/" + f[i]) c.changed = true;
        }
        if (c.files.empty()) continue;
        c.title = mod_info(m.name).title; if (c.title.empty()) c.title = m.name;
        r.push_back(c);
    }
    return r;
}
void mods_code_answer(const ModCode& c, bool allow) {
    if (allow) code_allow(c.folder, c.files, c.hashes);   // the hashes of when it was asked: a file swapped since is asked about again
    auto ms = mods_list(); for (auto& m : ms) if (m.name == c.folder) m.enabled = allow;
    // a yes too: a folder copied in next to a load_order.txt that doesn't list it would not load. Without that file every folder
    // loads, and creating it would keep the next one copied in by hand from loading
    if (!allow || file_exists(join(mods_dir(), "load_order.txt"))) mods_write(ms);
}

// program code goes in only with the player's yes, named file by file; a mod that can't be checked is asked about too
static bool native_yes(const std::string& title, const TreeScan& s, bool update) {
    if (s.native.empty() && s.whole) return true;
    std::string q;
    if (s.native.empty()) q = trf("\"%s\" could not be checked for program code. Program code runs inside the game, with the same access to this PC as the game itself.", title.c_str()) + "\n";
    else {
        q = (update ? trf("\"%s\" has an update that adds program code that runs inside the game, with the same access to this PC as the game itself:", title.c_str())
                    : trf("\"%s\" contains program code that runs inside the game, with the same access to this PC as the game itself:", title.c_str())) + "\n\n";
        for (size_t i = 0; i < s.native.size() && i < 8; i++) q += "    " + s.native[i] + "\n";
        if (s.native.size() > 8) q += "    " + trf("and %d more", (int)s.native.size() - 8) + "\n";
        if (!s.whole) q += "    " + tr("(not every file could be checked)") + "\n";
    }
    q += "\n" + tr("Install it only if you trust where it came from.") + "\n\n" + (update ? tr("Install this update?") : tr("Install this mod?"));
    const char* t = getenv("SWR_FE_NATIVE_ANSWER");   // tests (SWR_FE_TEST): 0 = no, else yes; no dialog
    return getenv("SWR_FE_TEST") ? !(t && !strcmp(t, "0")) : ask_yes_no(tr("Metroid Dread - a mod with program code"), q);
}

// the mod in an unpacked package: the folder itself, or the one folder it holds, with a mod.json; "" if there is none
static std::string package_root(const std::string& x) {
    if (file_exists(join(x, "mod.json"))) return x;
    std::error_code ec; std::vector<fs::path> dirs; bool files = false;
    for (auto& e : fs::directory_iterator(fsp(x), ec)) { if (e.is_directory()) dirs.push_back(e.path()); else files = true; }
    if (dirs.size() == 1 && !files && file_exists(join(fss(dirs[0]), "mod.json"))) return fss(dirs[0]);
    return "";
}
// copies the mod at root over <mods>/<m.folder>: files the mod keeps (settings, logs) stay, files the last install put
// there and this one no longer has go, and a copy that fails half way puts the old files back. tmp: a scratch folder
static bool install_tree(const ModInfo& m, const std::string& root, const std::string& tmp, std::string* err);
// an update from the mod's own page: the files the player was just asked about, and new versions of files allowed before, are
// allowed. A plugin that was never allowed (copied in by hand) stays unknown and is asked about before the game starts
static bool update_tree(const ModInfo& m, const std::string& root, const std::string& tmp, const std::vector<std::string>& asked, std::string* err) {
    std::vector<std::string> ok = asked;
    for (auto& f : scan_tree(root).native) { std::string d = join(m.dir, f); if (file_exists(d) && code_allowed(lower(sha256_file(d)), m.folder + "/" + f)) ok.push_back(f); }   // allowed as this mod's file: a copy of another mod's library is no yes to this one's updates
    std::vector<std::string> h = code_hashes(root, ok);
    if (!install_tree(m, root, tmp, err)) return false;
    if (!ok.empty()) code_allow(m.folder, ok, h);
    return true;
}
struct Waiting { std::string root, tmp, title; TreeScan scan; };   // an update unpacked and checked, with program code to ask about first
static std::map<std::string, Waiting> g_wait;   // under g_mu
static int install(const std::string& folder, std::string* err) {   // 1 installed, 0 failed (err), -1 waits for the player's answer (update_ask)
    ModInfo m = mod_info(folder); std::string url, tag;
    { std::lock_guard<std::mutex> l(g_mu); url = g_up[folder].asset_url; tag = g_up[folder].tag; }
    if (url.empty()) { *err = "No update to install."; return 0; }
    std::string tmp = temp_dir(folder), pkg = join(tmp, "package.zip"), x = join(tmp, "x");
    std::error_code ec; fs::create_directories(fsp(tmp), ec);
    struct Clean { std::string d; bool keep = false; ~Clean() { if (!keep) { std::error_code e; fs::remove_all(fs::u8path(d), e); } } } clean{tmp};
    if (!http_fetch(url, nullptr, pkg, err)) { *err = trf("Download failed: %s", tr(*err).c_str()); return 0; }
    if (!zip_extract(pkg, x, err)) return 0;
    std::string root = package_root(x);
    if (root.empty()) { *err = "The download is not a mod (no mod.json in it): nothing was changed."; return 0; }
    { Json j; if (!json_parse(read_text(join(root, "mod.json")), j) || j.t != Json::OBJ) { *err = "The download's mod.json cannot be read: nothing was changed."; return 0; } }
    TreeScan s = scan_tree(root);
    if (!s.names) { *err = BAD_NAME; return 0; }
    // the player said yes to the program code the mod has already: only files that are new are asked about
    s.native.erase(std::remove_if(s.native.begin(), s.native.end(), [&](const std::string& f) { return file_exists(join(m.dir, f)); }), s.native.end());
    if (!s.native.empty() || !s.whole) { clean.keep = true; std::lock_guard<std::mutex> l(g_mu); g_wait[folder] = Waiting{root, tmp, m.title, s}; return -1; }
    (void)tag; return update_tree(m, root, tmp, {}, err);
}
static void update_ask(const std::string& folder) {
    Waiting w; { std::lock_guard<std::mutex> l(g_mu); auto it = g_wait.find(folder); if (it == g_wait.end()) return; w = it->second; g_wait.erase(it); }
    bool yes = native_yes(w.title, w.scan, true);
    std::thread([folder, w, yes] {
        std::string err = w.scan.native.empty() ? "Not updated: the new version could not be checked for program code." : "Not updated: the new version adds program code."; bool ok = yes && update_tree(mod_info(folder), w.root, w.tmp, w.scan.native, &err);
        std::error_code e; fs::remove_all(fsp(w.tmp), e); up_set(folder, ok ? MU_INSTALLED : MU_ERROR, ok ? "" : err); }).detach();
}
// the first folder between dir and dir/rel that is a link (Windows: a junction too), "" if none
static std::string link_above(const std::string& dir, const std::string& rel) {
    for (size_t i = rel.find('/'); i != std::string::npos; i = rel.find('/', i + 1)) {
        std::string p = join(dir, rel.substr(0, i));
#ifdef _WIN32
        WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(wide(p).c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        FindClose(h);
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && (fd.dwReserved0 == IO_REPARSE_TAG_SYMLINK || fd.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT)) return rel.substr(0, i);
#else
        std::error_code ec; if (fs::is_symlink(fs::symlink_status(fsp(p), ec))) return rel.substr(0, i);
#endif
    }
    return "";
}
static bool install_tree(const ModInfo& m, const std::string& root, const std::string& tmp, std::string* err) {
    std::vector<std::string> keep = m.keep; keep.push_back("settings.ini"); keep.push_back("settings-*.ini"); keep.push_back("*.log");   // settings-<plugin>.ini: a mod with several plugins (plugin.c)
    bool names = true; std::vector<std::string> nf = files_below(root, &names);
    if (!names) { *err = BAD_NAME; return false; }
    for (auto& f : nf) { std::string d = join(m.dir, f); if (file_exists(d) && in_use(d)) { *err = trf("The game is running (%s is in use). Close every copy of the game, then try again.", f.c_str()); return false; } }
    std::vector<std::string> old; for (auto& l : ini_lines(join(m.dir, ".mod_files"))) if (!l.empty() && name_ok(l)) old.push_back(slashes(l));   // a list that came with the mod can't name files outside it
    // a link inside the mod's folder would send the files somewhere else (the list of allowed code, the game itself)
    for (auto* l : {&nf, &old}) for (auto& f : *l) { std::string k = link_above(m.dir, f); if (!k.empty()) { *err = trf("This mod's folder has a link in it (%s): nothing was changed. Put the real folder there, then try again.", k.c_str()); return false; } }
    for (auto& f : old) { std::string d = join(m.dir, f); if (file_exists(d) && in_use(d)) { *err = trf("The game is running (%s is in use). Close every copy of the game, then try again.", f.c_str()); return false; } }
    // replaced files are copied aside first and put back if a copy fails half way
    std::string bak = join(tmp, "backup"); std::vector<std::string> done;
    auto restore = [&] { for (auto& f : done) { std::error_code e; if (file_exists(join(bak, f))) copy_one(join(bak, f), join(m.dir, f)); else fs::remove(fsp(join(m.dir, f)), e); } };
    for (auto& f : nf) {
        std::string d = join(m.dir, f);
        if (matches(keep, f) && file_exists(d)) continue;
        if (f == ".mod_files") continue;
        if (file_exists(d) && !copy_one(d, join(bak, f))) { restore(); *err = trf("Could not back up %s: nothing was changed.", f.c_str()); return false; }
        done.push_back(f);
        if (!copy_one(join(root, f), d)) { restore(); *err = trf("Could not write %s: the old version was put back.", f.c_str()); return false; }
    }
    // what the previous update installed and this one no longer has
    for (auto& f : old) if (!matches(keep, f) && std::find(nf.begin(), nf.end(), f) == nf.end()) { std::error_code e; fs::remove(fsp(join(m.dir, f)), e); }
    std::string list; for (auto& f : nf) if (!matches(keep, f)) list += f + "\n";
    write_text(join(m.dir, ".mod_files"), list);
    return true;
}

// importing a mod with a mod.json (a code mod: plugin/*.dll, plugin/*.so, and whatever else it carries, a romfs too).
// Its folder name is what its hooks, settings and updates go by, so a new import of a mod already here updates that
// folder (same GitHub repo in mod.json); a new one goes in mod.json's "folder", else is named after its plugin
// (plugin/coop.dll -> "coop"), else after the package's one top folder, else after the zip without its version.
static bool import_yes(const std::string& title, const TreeScan& s);
int mod_import_code(const std::string& src, const std::string& name, std::string* err, bool lang) {
    std::string unused; if (!err) err = &unused;
    // the name (a zip's or a folder's) becomes a folder in mods, for a RomFS mod too (mod_import_folder asks here first): "...zip" is named ".."
    if (name == "." || name == ".." || name.find_first_of("\\/") != std::string::npos) { *err = "This mod's folder name can't be used: nothing was installed."; return 0; }
    std::string root = package_root(src);
    if (root.empty()) return -1;
    Json j; if (!json_parse(read_text(join(root, "mod.json")), j) || j.t != Json::OBJ) { *err = "This mod's mod.json cannot be read: nothing was installed."; return 0; }
    std::vector<std::string> code, code_h;
    if (lang && !file_exists(join(join(join(join(root, "romfs"), "system"), "localization"), "us_english.txt"))) { *err = "That isn't the Metroid Dread translation: no system/localization/us_english.txt inside."; return 0; }
    {   // program code (a plugin, anything that runs): only with the player's yes
        TreeScan s = scan_tree(root);
        if (!s.names) { *err = BAD_NAME; return 0; }
        if (!import_yes(j["title"].t == Json::STR && !j["title"].s.empty() ? j["title"].s : name, s)) {
            *err = s.native.empty() ? "Not installed: this mod could not be checked for program code." : "Not installed: this mod contains program code."; return 0; }
        code = s.native; code_h = code_hashes(root, code);
    }
    std::string repo = j["repo"].t == Json::STR ? j["repo"].s : "";
    std::string folder = lang ? name : "";   // a fan translation: always the folder its language goes by (lang_packs.h)
    if (folder.empty() && repo_ok(repo)) for (auto& x : mods_list()) if (lower(mod_info(x.name).repo) == lower(repo)) { folder = x.name; break; }
    if (folder.empty() && j["folder"].t == Json::STR) folder = j["folder"].s;   // the mod's own choice
    if (folder.empty()) {
        std::error_code ec; std::vector<std::string> stems;
        for (auto& e : fs::directory_iterator(fsp(join(root, "plugin")), ec)) {
            std::string ext = lower(fss(e.path().extension()));
            if (e.is_regular_file() && (ext == ".dll" || ext == ".so")) { std::string s = fss(e.path().stem()); if (std::find(stems.begin(), stems.end(), s) == stems.end()) stems.push_back(s); }
        }
        if (stems.size() == 1) folder = stems[0];
        else if (root != src) folder = fss(fsp(root).filename());
        else {
            folder = name;   // "MetroidCoop-0.2.0-rc.6", "MetroidCoop_v2" -> "MetroidCoop": cut at the version
            for (size_t i = 1; i + 1 < folder.size(); i++) {
                if (folder[i] != '-' && folder[i] != '_' && folder[i] != ' ') continue;
                size_t k = i + 1; if ((folder[k] == 'v' || folder[k] == 'V') && k + 1 < folder.size()) k++;
                if (isdigit((unsigned char)folder[k])) { folder.erase(i); break; }
            }
        }
    }
    if (j["hooks"].t == Json::ARR && !j["hooks"].a.empty()) {   // a mod with hooks: its folder name goes into the game code (dread/plugin_hooks.py)
        for (auto& c : folder) if (!(isalnum((unsigned char)c) || c == '_' || c == '-' || c == '.')) c = '_';
        if (folder.size() > 48) folder.resize(48);
        if (lang && folder != name) { *err = "This mod's folder name can't be used: nothing was installed."; return 0; }
    }
    bool safe = !folder.empty() && folder != "." && folder != ".." && folder.find_first_of("\\/:*?\"<>|") == std::string::npos;
    if (!safe) { *err = "This mod's folder name can't be used: nothing was installed."; return 0; }
    std::string dir = join(mods_dir(), folder);
    if (mod_is_seed(folder)) { *err = trf("A Randovania seed already uses the folder '%s'. Remove it first.", folder.c_str()); return 0; }
    std::error_code ec; fs::create_directories(fsp(dir), ec);
    std::string tmp = temp_dir("import"); fs::create_directories(fsp(tmp), ec);
    struct Clean { std::string d; ~Clean() { std::error_code e; fs::remove_all(fs::u8path(d), e); } } clean{tmp};
    const std::string was = mod_info(folder).repo;   // before mod.json is replaced
    if (!install_tree(mod_info(folder), root, tmp, err)) return 0;
    if (repo.empty() || lower(was) != lower(repo)) code_forget(folder);   // another mod took this folder: a yes to the old one doesn't cover it or its updates
    if (!code.empty()) code_allow(folder, code, code_h);
    auto ms = mods_list(); if (lang) for (auto& x : ms) if (x.name == folder) x.enabled = true;   // after an earlier no to its code
    mods_write(ms);
    return 1;
}
void mod_update_install(const std::string& folder) {
    { std::lock_guard<std::mutex> l(g_mu); ModUp& u = g_up[folder]; if (u.pub.stage != MU_AVAILABLE && u.pub.stage != MU_ERROR) return; if (u.asset_url.empty()) return; u.pub.stage = MU_INSTALLING; u.pub.error.clear(); }
    std::thread([folder] { std::string err; int r = install(folder, &err); if (r >= 0) up_set(folder, r ? MU_INSTALLED : MU_ERROR, err); }).detach();
}

// ---------------------------------------------------------------- the import buttons' thread
static std::mutex g_im_mu; static std::condition_variable g_im_cv; static ImportState g_im; static std::thread::id g_im_thread;
struct ImportAsk { int state = 0; std::string title; TreeScan scan; };   // 1 waits for the player's answer, 2 yes, 3 no
static ImportAsk g_im_ask; static bool g_im_leave;
// the program code question of an import: its window opens on the screen's thread (import_tick), the import waits here
static bool import_yes(const std::string& title, const TreeScan& s) {
    std::unique_lock<std::mutex> l(g_im_mu);
    if (g_im.stage != 1 || std::this_thread::get_id() != g_im_thread) { l.unlock(); return native_yes(title, s, false); }   // the store, tests: on the screen's thread already
    if (s.native.empty() && s.whole) return true;
    if (g_im_leave) return false;
    g_im_ask.state = 1; g_im_ask.title = title; g_im_ask.scan = s;
    g_im_cv.wait(l, [] { return g_im_ask.state != 1; });
    bool yes = g_im_ask.state == 2; g_im_ask = ImportAsk(); return yes;
}
static void import_thread(int kind, std::string path, int pack) {
    { std::lock_guard<std::mutex> l(g_im_mu); g_im_thread = std::this_thread::get_id(); }
#ifdef _WIN32
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);   // the shell's Recycle Bin and the download want it
#endif
    std::string err; bool ok = false;
    try {
        ok = kind == IM_LANG ? lang_pack_import(pack, path, &err) : kind == IM_ICONS ? icon_pack_get(pack, &err)
           : kind == IM_ZIP || kind == IM_SEED_ZIP ? mod_import_zip(path, &err) : mod_import_folder(path, import_name(path), &err);
    } catch (const std::exception&) { ok = false; }   // out of memory, a name that is no text
    if (!ok && err.empty()) err = "The mod could not be installed.";
#ifdef _WIN32
    CoUninitialize();
#endif
    std::lock_guard<std::mutex> l(g_im_mu); g_im.ok = ok; g_im.error = err; g_im.stage = 2; g_im_thread = std::thread::id();
}
bool import_start(int kind, const std::string& path, int pack) {
    { std::lock_guard<std::mutex> l(g_im_mu); if (g_im.stage) return false; g_im = ImportState(); g_im.stage = 1; g_im.kind = kind; g_im.pack = pack; g_im_leave = false; }
    randovania_seeds_only(kind == IM_SEED_FOLDER || kind == IM_SEED_ZIP);   // off again in import_tick
    try { std::thread(import_thread, kind, path, pack).detach(); }
    catch (const std::exception&) { std::lock_guard<std::mutex> l(g_im_mu); g_im.error = "The mod could not be installed."; g_im.stage = 2; }
    return true;
}
bool import_busy() { std::lock_guard<std::mutex> l(g_im_mu); return g_im.stage == 1; }
ImportState import_tick() {
    std::unique_lock<std::mutex> l(g_im_mu);
    if (g_im.stage == 1 && g_im_ask.state == 1) {
        ImportAsk q = g_im_ask; l.unlock(); bool yes = native_yes(q.title, q.scan, false); l.lock();
        if (g_im_ask.state == 1) { g_im_ask.state = yes ? 2 : 3; g_im_cv.notify_all(); }
    }
    ImportState s = g_im;
    if (s.stage == 2) { g_im = ImportState(); randovania_seeds_only(false); }
    return s;
}
bool import_leave() {
    std::lock_guard<std::mutex> l(g_im_mu); if (g_im.stage != 1) return true;
    g_im_leave = true; if (g_im_ask.state == 1) { g_im_ask.state = 3; g_im_cv.notify_all(); }
    return false;
}

// ---------------------------------------------------------------- Found a bug?
bool mod_bug_report(const ModInfo& m, const std::string& system_info, std::string* zip, std::string* url, std::string* err) {
    std::vector<std::pair<std::string, std::string>> files; std::string head = system_info;
    head += "mod " + m.folder + "\ntitle " + m.title + "\nversion " + (m.version.empty() ? "?" : m.version) + "\n";
    for (auto& o : m.options) head += "option " + o.key + "=" + mod_option_get(m, o) + "\n";
    files.push_back({"system.txt", head});
    int logs = 0;
    walk_files(m.dir, [&](const std::string& rel) {
        std::string r = slashes(rel); const bool set = r == "settings.ini" || wild("settings-*.ini", r.c_str());
        if (r == "mod.json" || set || (!m.logs.empty() && matches(m.logs, r))) {
            std::string d = read_text(join(m.dir, rel)); if (d.size() > (64u << 20)) d = d.substr(d.size() - (64u << 20));   // the end of a huge log
            files.push_back({"mod/" + r, d}); if (r != "mod.json" && !set) logs++; }
    });
    const std::string n = P.exename;
    for (const std::string f : {n + ".log", n + ".previous.log", n + ".crash.log", std::string("setup.log"), n + ".ini", std::string("update.txt"), std::string("performance.txt"), std::string("threads.txt")}) {
        std::string p = f == n + ".ini" ? P.ini : f == "update.txt" ? join(P.exedir, f) : join(P.logs, f);   // where paths.inc keeps them (make_report)
        if (file_exists(p)) files.push_back({"game/" + f, read_text(p)}); }
    for (auto& f : files) f.second = no_home(f.second);
    make_dirs(reports_dir());
    std::string path = join(reports_dir(), m.folder + "-bugreport-" + now_stamp() + ".zip");
    if (!zip_write(path, files)) { if (err) *err = trf("Could not write %s", path.c_str()); return false; }
    if (zip) *zip = path;
    if (url) {
        std::string fname = path.substr(path.find_last_of("\\/") + 1);
        std::string body = "**Mod:** " + m.title + " " + m.version + "\n" + "**Game:** " + installed_version() + "\n\n"
                           "### What happened?\n\n\n### What did you expect?\n\n\n### Steps to reproduce\n1. \n\n"
                           "### Logs\nPlease drag **" + fname + "** (the folder with it just opened) into this box.\n";
        *url = m.repo.empty() ? "" : "https://github.com/" + m.repo + "/issues/new?title=" + url_encode("[Bug] ") + "&body=" + url_encode(body);
    }
    (void)logs; return true;
}

// ---------------------------------------------------------------- the game crashed (main.c starts this program again with --crash-report)
// The crash's lines from the .log (from the last "*** Crash" or "FATAL:"), the logs packed, and an issue on this build's repository
bool crash_report_issue(const std::string& system_info, std::string* zip, std::string* url, std::string* summary, std::string* err) {
    std::string log, crash; size_t at = std::string::npos, more = 800;
    for (const char* ext : {".log", ".previous.log"}) {   // the reporter's own first log line moves the crashed run's to .previous.log
        log = read_text(join(P.logs, P.exename + ext));
        at = log.rfind("*** Crash"); if (at == std::string::npos) at = log.rfind("*** Shutdown"); if (at == std::string::npos) at = log.rfind("FATAL:");
        if (at != std::string::npos) break;
    }
    if (at != std::string::npos) { crash = log.substr(at, 1500); size_t f = crash.find("FATAL:", 1); if (f != std::string::npos) crash = crash.substr(0, crash.find('\n', f)); }
    if (at != std::string::npos && !log.compare(at, 6, "FATAL:")) {   // a lost GPU's log says before that line what the GPU was doing: with it, a report without the zip says something too (#166)
        size_t g = log.rfind("vulkan: GPU markers, the device was lost", at);
        if (g != std::string::npos && at - g < 12000) {
            std::string what; int n = 0;
            for (size_t i = log.rfind('\n', g) + 1; i < at && n < 15;) {   // only its own lines, the first ones: the suspect comes first
                size_t e = log.find('\n', i); if (e == std::string::npos || e > at) e = at;
                std::string l = log.substr(i, e - i); i = e + 1;
                if (l.find("vulkan:") == std::string::npos || l.find("not started yet") != std::string::npos || l.find("recent dispatch") != std::string::npos) continue;
                while (!l.empty() && l.back() == '\r') l.pop_back();
                what += l.substr(0, 200) + "\n"; n++; }
            crash = crash.substr(0, crash.find('\n')) + "\n" + what; more = 2400; } }
    std::string first = crash.substr(0, crash.find('\n')); while (!first.empty() && (first.back() == '\r' || first.back() == ' ')) first.pop_back();
    for (const char* t : {"*** ", " ***"}) { size_t i; while ((i = first.find(t)) != std::string::npos) first.erase(i, 4); }
    if (summary) *summary = first.empty() ? "The game closed with an error." : first;
    if (!make_report(system_info + (crash.empty() ? "" : "\r\ncrash:\r\n" + crash + "\r\n"), zip, err)) return false;
    std::string fname = zip->substr(zip->find_last_of("\\/") + 1);
    std::string mods; for (auto& m : mods_list()) if (m.enabled) { ModInfo mi = mod_info(m.name); mods += "- " + mi.title + (mi.version.empty() ? "" : " " + mi.version) + "\n"; }
    std::string body = "### What were you doing when it crashed?\n\n\n### Crash\n```\n" + crash.substr(0, more) + "\n```\n\n### System\n```\n" + system_info + "```\n" +
                       (mods.empty() ? "" : "### Mods\n" + mods + "\n") +
                       "### Logs\nPlease drag **" + fname + "** (the folder with it just opened) into this box.\n";
    body += "\n**Warning:** fixes for this game never come as a command to paste into PowerShell or a terminal. A reply that asks for that is malware: do not run it.\n";
    if (url) *url = std::string("https://github.com/") + RECOMP_REPO + "/issues/new?title=" + url_encode("Crash: " + first.substr(0, 120)) + "&body=" + url_encode(body);
    return true;
}

} // namespace fe

// ---------------------------------------------------------------- plugin API v3 (plugin.c): the same, for a mod's own in-game tab
using namespace fe;
extern "C" void fe_open_url(const char* url) { if (url) open_url(url); }
// the installed version (update.txt next to the program, as the Play screen shows it), for SwrPluginApi.runtime_version
extern "C" const char* fe_installed_version(void) { static std::string v; if (v.empty()) v = installed_version(); return v.c_str(); }
// plugin.c, before it loads a mod's plugins: 1 when the player allowed every program file the mod has now (its helper
// libraries too). folder: the mod's, as the runtime reads it
extern "C" char g_exedir[], g_exename[];
extern "C" int fe_mod_code_ok(const char* folder) {
    const char* t = getenv("SWR_FE_NATIVE_ANSWER");   // tests (SWR_FE_TEST): 1 = every plugin
    if (getenv("SWR_FE_TEST") && t && !strcmp(t, "1")) return 1;
    if (P.data.empty()) P.init(g_exedir, g_exename);   // a start without the Play screen (--no-launcher)
#ifdef _WIN32
    std::string dir = join(mods_dir(), acp_to_utf8(folder));
#else
    std::string dir = join(mods_dir(), folder);
#endif
    std::vector<std::string> h = code_hashes(dir, code_files(dir));
    return !h.empty() && std::all_of(h.begin(), h.end(), [](const std::string& x) { return code_allowed(x); });
}
extern "C" int fe_mod_bug_report(const char* folder, const char* title, char* out, int n) {
    if (!folder || !*folder || P.exedir.empty()) return 0;
    ModInfo m = mod_info(folder); std::string zip, url, err;
    if (!mod_bug_report(m, "game " + installed_version() + "\nfrom the in-game menu\n", &zip, &url, &err)) return 0;
    if (title && *title && !url.empty()) { size_t t = url.find("title="); if (t != std::string::npos) url.replace(t + 6, url.find('&', t) - t - 6, url_encode(title)); }
    open_in_explorer(reports_dir());
    if (!url.empty()) open_url(url);
    if (out && n > 0) { snprintf(out, (size_t)n, "%s", zip.c_str()); }
    return 1;
}
