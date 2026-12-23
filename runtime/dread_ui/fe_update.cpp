// Front end: in-place updates from the project's GitHub releases.
//
// A release carries update.txt (a list of every file the release owns, except the bundled compiler and Python, with
// SHA-256 and size) and update-<version>.zip (those files). The installed copy's own update.txt says what is installed.
// Updating downloads the manifest, then the zip only if a file differs; every file is checked against its hash before
// anything is replaced. Replaced files go to update_backup\ (Undo puts them back). Downloads use WinHTTP over HTTPS: the
// files are written by this program, so they carry no "downloaded from the internet" mark, and nothing is started from
// them except this game's own EXE after a restart. No scripts, installers or administrator rights.
// If a file under recompiler\ changed (setup, translator, the verified patches), the game code is rebuilt from the
// files setup already installed (fe.cpp starts setup with the game's own _data folder).
// Once the project has a signing key (fe_sign.h), the manifest's signature is checked before anything in it is used.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <shellapi.h>
#include "fe.h"
#include "fe_sign.h"
#include <cstdio>
#include <cstring>
#include <cctype>
#include <algorithm>
#include <functional>

namespace fe {

static const wchar_t* UA = L"MetroidDreadRecomp-updater";
static const char* REPO = "yozander2009-stack/Metroid-Dread-Recomp";

struct ManFile { std::string sha, path; long long size = 0; };
// extra / xfile (0.5.10+): the bundled Clang, a package of its own fetched only where it is missing (updates before it
// left recompiler\clang out). Older updaters skip both kinds of line
// updater <n> (0.6.1+): the lowest updater level that can install this release (UPDATER_LEVEL); a higher one is offered
// as a download from the releases page instead of being installed half-understood. Older updaters skip the line, so a
// release must stay installable by plain file replacement as long as they are around (see docs/UPDATER.md)
struct Manifest { std::string version, tag, pkg, pkg_sha, xpkg, xpkg_sha; long long pkg_size = 0, xpkg_size = 0;
                  int updater = 1; std::vector<ManFile> files, xfiles; bool ok = false; };
static const int UPDATER_LEVEL = 2;

static CRITICAL_SECTION g_ucs; static bool g_ucs_init;
static UpdateState g_us; static Manifest g_latest; static std::string g_latest_text;
static volatile LONG g_gen;   // moves when an update or an undo changed files here (code_patches_stale checks again)
int update_generation() { return (int)g_gen; }
static void ulock() { if (!g_ucs_init) { InitializeCriticalSection(&g_ucs); g_ucs_init = true; } EnterCriticalSection(&g_ucs); }
static void uunlock() { LeaveCriticalSection(&g_ucs); }
UpdateState update_state() { ulock(); UpdateState s = g_us; uunlock(); return s; }
static void set_error(const std::string& e) { ulock(); g_us.stage = UP_ERROR; g_us.error = e; uunlock(); }

// ---------------------------------------------------------------- manifest
static Manifest parse_manifest(const std::string& t) {
    Manifest m; size_t p = 0;
    while (p < t.size()) {
        size_t e = t.find('\n', p); std::string l = t.substr(p, e == std::string::npos ? std::string::npos : e - p); p = e == std::string::npos ? t.size() : e + 1;
        if (!l.empty() && l.back() == '\r') l.pop_back();
        if (l.empty() || l[0] == '#') continue;
        size_t s1 = l.find(' '); if (s1 == std::string::npos) continue;
        std::string k = l.substr(0, s1), v = l.substr(s1 + 1);
        if (k == "version") m.version = v;
        else if (k == "tag") m.tag = v;
        else if (k == "updater") m.updater = atoi(v.c_str());
        else if (k == "package" || k == "file" || k == "extra" || k == "xfile") {   // package|extra <name> <sha> <size> | file|xfile <sha> <size> <path with spaces>
            size_t a = v.find(' '), b = a == std::string::npos ? a : v.find(' ', a + 1); if (b == std::string::npos) continue;
            if (k == "package") { m.pkg = v.substr(0, a); m.pkg_sha = v.substr(a + 1, b - a - 1); m.pkg_size = atoll(v.c_str() + b + 1); }
            else if (k == "extra") { m.xpkg = v.substr(0, a); m.xpkg_sha = v.substr(a + 1, b - a - 1); m.xpkg_size = atoll(v.c_str() + b + 1); }
            else { ManFile f; f.sha = v.substr(0, a); f.size = atoll(v.substr(a + 1, b - a - 1).c_str()); f.path = v.substr(b + 1); (k == "file" ? m.files : m.xfiles).push_back(f); }
        }
    }
    // what the game or the player writes (settings, logs, saves, game code, caches) is never replaced by an update, even
    // if a release lists it by mistake (make_release.py player_file refuses such a release)
    auto player_file = [](const std::string& path) {
        std::string l = path; for (auto& c : l) c = (char)tolower((unsigned char)c);
        std::string top = l.substr(0, l.find('/'));
        auto ends = [&](const std::string& s, const char* e) { size_t n = strlen(e); return s.size() >= n && s.compare(s.size() - n, n, e) == 0; };
        return ends(l, ".ini") || ends(l, ".log") || ends(l, ".hints") || ends(top, "_data") || ends(top, "_build") || ends(l, "_code.dll") ||
               top == "update_backup" || top == "update_tmp" || top == "shader_cache" || top == "captures" || top == "reports" || top == "save" ||
               top == "mods" || top == "cheats" || l == "update_journal.txt" || l == "performance.txt" || l == "threads.txt" || l == "console.txt" || l == "presents.csv";
    };
    for (auto* fs : {&m.files, &m.xfiles}) fs->erase(std::remove_if(fs->begin(), fs->end(), [&](const ManFile& f) { return player_file(f.path); }), fs->end());
    m.ok = !m.version.empty() && !m.pkg.empty() && m.pkg_sha.size() == 64 && !m.files.empty();
    for (auto* fs : {&m.files, &m.xfiles})   // never outside the game folder
        for (auto& f : *fs)
            if (f.sha.size() != 64 || f.path.empty() || f.path.find("..") != std::string::npos || f.path[0] == '/' || f.path[0] == '\\' || f.path.find(':') != std::string::npos) m.ok = false;
    if (!m.xfiles.empty() && (m.xpkg.empty() || m.xpkg_sha.size() != 64)) m.xfiles.clear();   // a list without its package: ignored
    return m;
}
std::string installed_version() { Manifest m = parse_manifest(read_text(join(P.exedir, "update.txt"))); return m.version; }

static int vcmp(const std::string& a, const std::string& b) {   // dotted numbers: 0.2.10 > 0.2.9
    const char *x = a.c_str(), *y = b.c_str();
    while (*x || *y) { long p = strtol(x, (char**)&x, 10), q = strtol(y, (char**)&y, 10); if (p != q) return p < q ? -1 : 1; if (*x == '.') x++; if (*y == '.') y++;
        if (*x && !isdigit((unsigned char)*x)) break; if (*y && !isdigit((unsigned char)*y)) break; }
    return 0;
}

// ---------------------------------------------------------------- HTTPS
static std::string base_url() { const char* e = getenv("SWR_UPDATE_URL"); return e && *e ? e : ""; }   // tests: a local server
static std::string manifest_url() { std::string b = base_url(); return b.empty() ? std::string("https://github.com/") + REPO + "/releases/latest/download/update.txt" : b + "/update.txt"; }
static std::string package_url(const Manifest& m, const std::string& name) { std::string b = base_url(); return b.empty() ? std::string("https://github.com/") + REPO + "/releases/download/" + m.tag + "/" + name : b + "/" + name; }
std::string update_notes_url() { ulock(); std::string t = g_latest.tag; uunlock(); return std::string("https://github.com/") + REPO + "/releases/tag/" + t; }

// GET url into *body (small) or into the file `path` (large); progress into g_us.pct. Redirects (github.com -> its
// download host) are followed by WinHTTP; https only, except http://127.0.0.1 for tests.
// A file download continues a partial one already at `path` (an HTTP range: GitHub's download host takes them), so a
// dropped connection costs a retry, not the whole package again
static bool http_get(const std::string& url, std::string* body, const std::string& path, long long expect, std::string* err, bool upd = true) {   // upd: messages name the update server; false: a mod's host
    long long from = body ? 0 : std::max(0LL, file_size(path));
    if (expect > 0 && from >= expect) from = 0;   // complete or too long: fetched again
    std::wstring w = wide(url); URL_COMPONENTS uc = {sizeof uc}; wchar_t host[256], up[2048]; uc.lpszHostName = host; uc.dwHostNameLength = 256; uc.lpszUrlPath = up; uc.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(w.c_str(), 0, 0, &uc)) { *err = trf("bad address %s", url.c_str()); return false; }
    bool https = uc.nScheme == INTERNET_SCHEME_HTTPS;
    if (!https && wcscmp(host, L"127.0.0.1") != 0) { *err = "refusing a non-HTTPS address"; return false; }
    HINTERNET s = WinHttpOpen(UA, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) s = WinHttpOpen(UA, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) { *err = trf("network unavailable (WinHTTP %lu)", GetLastError()); return false; }
    WinHttpSetTimeouts(s, 10000, 10000, 15000, 30000);
    HINTERNET c = WinHttpConnect(s, host, uc.nPort, 0);
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", up, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, https ? WINHTTP_FLAG_SECURE : 0) : nullptr;
    std::wstring rh = from > 0 ? L"Range: bytes=" + std::to_wstring(from) + L"-\r\n" : L"";
    bool ok = r && WinHttpSendRequest(r, rh.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : rh.c_str(), rh.empty() ? 0 : (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(r, nullptr);
    DWORD code = 0, cl = sizeof code;
    if (ok) WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &cl, WINHTTP_NO_HEADER_INDEX);
    if (!ok) { DWORD le = GetLastError(); *err = upd ? trf("could not reach the update server (error %lu)", le) : trf("could not reach the server (error %lu)", le); }
    else if (code != 200 && !(code == 206 && from > 0)) {   // the 404 text stays English here: check_thread and fe_mods.cpp look for it
        *err = code == 404 ? std::string("no update information on the server yet") : upd ? trf("the update server answered %lu", code) : trf("the server answered %lu", code); ok = false; }
    FILE* f = nullptr;
    if (code != 206) from = 0;   // the whole file again
    if (ok && body == nullptr) { f = _wfopen(wide(path).c_str(), from ? L"ab" : L"wb"); if (!f) { *err = trf("cannot write %s", path.c_str()); ok = false; } }
    long long got = from;
    while (ok) {
        DWORD avail = 0; if (!WinHttpQueryDataAvailable(r, &avail)) { *err = "download interrupted"; ok = false; break; }
        if (!avail) break;
        std::vector<char> b(avail); DWORD n = 0; if (!WinHttpReadData(r, b.data(), avail, &n)) { *err = "download interrupted"; ok = false; break; }
        if (body) { body->append(b.data(), n); if (body->size() > (16u << 20)) { *err = "update information too large"; ok = false; } }   // 0.6.0 and older: 1 MB
        else if (fwrite(b.data(), 1, n, f) != n) { *err = "disk full?"; ok = false; }
        got += n; if (expect > 0) { ulock(); g_us.pct = (float)(100.0 * got / expect); uunlock(); }
    }
    if (f) fclose(f);
    if (ok && !body && expect > 0 && got < expect) { *err = "download interrupted"; ok = false; }   // the connection ended early: kept, continued next try
    if (r) WinHttpCloseHandle(r); if (c) WinHttpCloseHandle(c); WinHttpCloseHandle(s);
    return ok;
}

bool http_fetch(const std::string& url, std::string* body, const std::string& path, std::string* err) {   // mods (fe_mods.cpp): no progress, no resume
    if (!body) DeleteFileW(wide(path).c_str());
    return http_get(url, body, path, 0, err, false);   // not the update server here: GameBanana or a mod's host
}

// ---------------------------------------------------------------- SHA-256, MD5 (CNG)
static std::string hash_file(const std::string& path, LPCWSTR algorithm, ULONG len) {
    BCRYPT_ALG_HANDLE alg; BCRYPT_HASH_HANDLE h; unsigned char d[32]; std::string out;
    if (BCryptOpenAlgorithmProvider(&alg, algorithm, nullptr, 0) != 0) return out;
    if (BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) == 0) {
        FILE* f = _wfopen(wide(path).c_str(), L"rb");
        if (f) { std::vector<unsigned char> b(1 << 20); size_t n; bool ok = true;
            while ((n = fread(b.data(), 1, b.size(), f)) > 0) if (BCryptHashData(h, b.data(), (ULONG)n, 0) != 0) { ok = false; break; }
            fclose(f);
            if (ok && BCryptFinishHash(h, d, len, 0) == 0) { char x[65]; for (ULONG i = 0; i < len; i++) sprintf(x + 2 * i, "%02x", d[i]); out = x; } }
        BCryptDestroyHash(h);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
    return out;
}
std::string sha256_file(const std::string& path) { return hash_file(path, BCRYPT_SHA256_ALGORITHM, 32); }
std::string md5_file(const std::string& path) { return hash_file(path, BCRYPT_MD5_ALGORITHM, 16); }   // GameBanana's checksum (mod store)

static std::string local_path(const std::string& rel) { std::string p = rel; for (auto& c : p) if (c == '/') c = '\\'; return join(P.exedir, p); }
static bool differs(const ManFile& f) { std::string p = local_path(f.path); return !file_exists(p) || file_size(p) != f.size || sha256_file(p) != f.sha; }
// the compiler's files: present and of the listed size (hashing 300 MB at every check would be slow; the download is
// checked file by file before anything is installed)
static bool xdiffers(const ManFile& f) { std::string p = local_path(f.path); return !file_exists(p) || file_size(p) != f.size; }
static long long xmissing(const Manifest& m) { long long n = 0; for (auto& f : m.xfiles) if (xdiffers(f)) n++; return n; }

static void remove_tree(const std::string& dir) {   // our own update_tmp only
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(wide(join(dir, "*")).c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) { do { std::wstring n = fd.cFileName; if (n == L"." || n == L"..") continue; std::string p = join(dir, utf8(n));
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) remove_tree(p); else { SetFileAttributesW(wide(p).c_str(), FILE_ATTRIBUTE_NORMAL); DeleteFileW(wide(p).c_str()); } } while (FindNextFileW(h, &fd)); FindClose(h); }
    RemoveDirectoryW(wide(dir).c_str());
}
static void remove_empty_dirs(const std::string& dir) {   // a folder whose files were all moved out (files are kept)
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(wide(join(dir, "*")).c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) { do { std::wstring n = fd.cFileName; if (n != L"." && n != L".." && (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) remove_empty_dirs(join(dir, utf8(n))); } while (FindNextFileW(h, &fd)); FindClose(h); }
    RemoveDirectoryW(wide(dir).c_str());
}
static void parent_dirs(const std::string& p) { size_t s = p.find_last_of('\\'); if (s != std::string::npos) make_dirs(p.substr(0, s)); }

// ---------------------------------------------------------------- check
static DWORD WINAPI check_thread(void*) {
    std::string t, err;
    if (!http_get(manifest_url(), &t, "", 0, &err)) { set_error(err); return 0; }
    if (update_keys_set()) {   // the list as it came, before anything in it is read; its .sig is published beside it
        std::string sig; bool got = http_get(manifest_url() + ".sig", &sig, "", 0, &err);
        if (!got && err.rfind("no update information", 0) != 0) { set_error(err); return 0; }   // the connection, not the release
        if (!got || !update_signature_ok(t, sig)) { set_error("This update isn't signed correctly"); return 0; } }
    Manifest m = parse_manifest(t);
    if (!m.ok) { set_error("the update information could not be read"); return 0; }
    std::string have = installed_version();
    bool newer = have.empty() || vcmp(have, m.version) < 0, same = !newer && vcmp(have, m.version) == 0;
    bool compiler = same && xmissing(m) > 0;
    // the same version with files missing or of another size (an update stopped before 0.6.1, files deleted or quarantined):
    // the release's own package puts them back (size only: hashing every file at each check would be slow)
    int repair = 0; if (same) for (auto& f : m.files) { std::string p = local_path(f.path); if (!file_exists(p) || file_size(p) != f.size) repair++; }
    ulock(); g_latest = m; g_latest_text = t; g_us.latest = m.version; g_us.installed = have;
    g_us.compiler = compiler && !repair; g_us.repair = repair; g_us.extra_mb = (m.xpkg_size + (1 << 20) - 1) >> 20;
    g_us.manual = (newer || repair || compiler) && m.updater > UPDATER_LEVEL;
    g_us.stage = newer || compiler || repair ? UP_AVAILABLE : UP_CURRENT; uunlock();
    return 0;
}
void update_check_async() {
    // a pending restart or rebuild is kept
    ulock(); if (g_us.stage == UP_CHECKING || g_us.stage == UP_DOWNLOADING || g_us.stage == UP_REBUILD || g_us.restart) { uunlock(); return; }
    g_us = UpdateState(); g_us.stage = UP_CHECKING; g_us.installed = installed_version(); uunlock();
    CloseHandle(CreateThread(nullptr, 0, check_thread, nullptr, 0, nullptr));
}

// ---------------------------------------------------------------- install
// An install that is stopped (the window closed, Task Manager, power cut) must never leave a mix that nobody finishes.
// update_journal.txt (next to the EXE) is written before the first download and removed when the release is fully in:
//   backup <the update_backup folder of this install>
// update_tmp\manifest.txt is the release's file list and update_tmp\x-<package>\ its checked files. At the next start
// update_resume() moves in whatever is still waiting there (into the same backup folder, so Undo stays complete); an
// install started later reuses that backup folder too. Downloads stay in update_tmp until they are installed, so a
// stopped download continues where it was.
static std::string journal_path() { return join(P.exedir, "update_journal.txt"); }
static std::string journal_backup() {
    std::string j = read_text(journal_path()); size_t p = j.find("backup ");
    if (p == std::string::npos) return ""; size_t e = j.find_first_of("\r\n", p); return j.substr(p + 7, e == std::string::npos ? std::string::npos : e - p - 7);
}
// the files waiting in x (checked against the list) moved in, the replaced ones to bk. strict: an install that just
// checked every file (on failure everything it moved goes back); else a resume (best effort, files already moved skipped)
static bool move_in(const std::vector<ManFile>& files, const std::string& x, const std::string& bk, bool strict,
                    bool* rebuild, bool* exe, int* moved, std::string* err) {
    std::vector<std::pair<std::string, std::string>> done;   // (installed path, backup path or "") for undo on failure
    for (auto& f : files) {
        std::string rel = f.path; for (auto& ch : rel) if (ch == '/') ch = '\\';
        std::string dst = local_path(f.path), src = join(x, rel), b;
        if (!file_exists(src)) { if (strict) { *err = trf("the update package lost %s", f.path.c_str()); goto undo; } continue; }
        if (!strict && (sha256_file(src) != f.sha || (file_size(dst) == f.size && sha256_file(dst) == f.sha))) continue;   // damaged, or already in place
        parent_dirs(dst);
        if (file_exists(dst)) { b = join(bk, rel); parent_dirs(b);   // a running EXE or loaded DLL can be renamed, not overwritten
            if (file_exists(b)) b = join(bk, rel + ".2");            // a resumed install: the first copy is the original
            if (!MoveFileExW(wide(dst).c_str(), wide(b).c_str(), MOVEFILE_REPLACE_EXISTING)) { *err = trf("could not move %s aside (error %lu)", f.path.c_str(), GetLastError()); goto undo; } }
        if (!MoveFileExW(wide(src).c_str(), wide(dst).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) {
            *err = trf("could not install %s (error %lu)", f.path.c_str(), GetLastError()); if (!b.empty()) MoveFileExW(wide(b).c_str(), wide(dst).c_str(), MOVEFILE_REPLACE_EXISTING); goto undo; }
        done.push_back({dst, b}); if (moved) ++*moved;
        // tests (SWR_FE_TEST): the process ends after N files were moved in, as a power cut would leave it
        { static const char* k = getenv("SWR_FE_TEST") ? getenv("SWR_TEST_UPDATE_KILL_AFTER") : nullptr; if (k && strict && (int)done.size() >= atoi(k)) ExitProcess(9); }
        if (f.path.rfind("recompiler/", 0) == 0) *rebuild = true;
        if (_stricmp(f.path.c_str(), (P.exename + ".exe").c_str()) == 0) *exe = true;
        continue;
    undo:
        if (strict)   // put back what was already replaced
            for (auto it = done.rbegin(); it != done.rend(); ++it) { if (!it->second.empty()) MoveFileExW(wide(it->second).c_str(), wide(it->first).c_str(), MOVEFILE_REPLACE_EXISTING); else DeleteFileW(wide(it->first).c_str()); }
        if (strict) *err = trf("%s: the previous version was kept", err->c_str()); return false;
    }
    return true;
}
static bool unpack(const std::string& zip, const std::string& x, std::string* err) {
    remove_tree(x); make_dirs(x);
    wchar_t sys[MAX_PATH]; GetSystemDirectoryW(sys, MAX_PATH);   // Windows' own tar (10 1803+), never one from PATH
    std::wstring tar = std::wstring(sys) + L"\\tar.exe", cmd = L"\"" + tar + L"\" -xf \"" + wide(zip) + L"\" -C \"" + wide(x) + L"\"";
    std::vector<wchar_t> c(cmd.begin(), cmd.end()); c.push_back(0);
    STARTUPINFOW si = {sizeof si}; PROCESS_INFORMATION pi; DWORD code = 1;
    if (!CreateProcessW(tar.c_str(), c.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) { *err = "could not unpack (tar.exe is missing)"; return false; }
    WaitForSingleObject(pi.hProcess, 600000); GetExitCodeProcess(pi.hProcess, &code); CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    if (code != 0) { *err = "could not unpack the update (disk full?): nothing was changed"; return false; }
    return true;
}
// one package: downloaded (a partial download continued, up to 3 tries), unpacked, every listed file checked against
// its hash, then moved in (the replaced ones to bk)
static bool install_pkg(const Manifest& m, const std::string& pkg, const std::string& sha, long long size,
                        const std::vector<ManFile>& changed, const std::string& tmp, const std::string& bk,
                        bool* rebuild, bool* exe, std::string* err) {
    std::string zip = join(tmp, pkg);
    for (int a = 0;; a++) {
        ulock(); g_us.what = trf("Downloading %s", pkg.c_str()); uunlock();
        bool got = http_get(package_url(m, pkg), nullptr, zip, size, err);
        if (got && file_size(zip) == size && sha256_file(zip) == sha) break;
        if (got || file_size(zip) >= size) { DeleteFileW(wide(zip).c_str()); *err = "the download is damaged (checksum mismatch): nothing was changed"; }   // a short one stays: the next try continues it
        if (a == 2) return false;
        Sleep(2000);
    }
    ulock(); g_us.what = "Unpacking"; uunlock();
    std::string x = join(tmp, "x-" + pkg);
    if (!unpack(zip, x, err)) return false;
    for (auto& f : changed) {   // every new file checked before anything is replaced
        std::string rel = f.path; for (auto& ch : rel) if (ch == '/') ch = '\\';
        if (sha256_file(join(x, rel)) != f.sha) { *err = trf("the update package does not match its file list (%s): nothing was changed", f.path.c_str()); return false; }
    }
    ulock(); g_us.what = "Installing"; uunlock();
    { const char* k = getenv("SWR_FE_TEST") ? getenv("SWR_TEST_UPDATE_KILL_AFTER") : nullptr; if (k && atoi(k) == 0) ExitProcess(9); }   // tests: stopped before the first move
    return move_in(changed, x, bk, true, rebuild, exe, nullptr, err);
}
// the old update.txt into the backup (once), then the release's: from here on the release counts as installed
static void record_installed(const std::string& bk, const std::string& mtext) {
    std::string old = join(P.exedir, "update.txt"), b = join(bk, "update.txt");
    if (file_exists(old) && !file_exists(b)) { parent_dirs(b); CopyFileW(wide(old).c_str(), wide(b).c_str(), FALSE); }
    write_text(old, mtext);
}
static long long sum_sizes(const std::vector<ManFile>& v) { long long n = 0; for (auto& f : v) n += f.size; return n; }
static DWORD WINAPI install_thread(void*) {
    ulock(); Manifest m = g_latest; std::string mtext = g_latest_text; g_us.stage = UP_DOWNLOADING; g_us.pct = 0; g_us.what = "Checking files"; uunlock();
    std::vector<ManFile> changed, xchanged;
    for (auto& f : m.files) if (differs(f)) changed.push_back(f);
    for (auto& f : m.xfiles) if (xdiffers(f)) xchanged.push_back(f);
    std::string tmp = join(P.exedir, "update_tmp"), err;
    // space for the package, everything in it unpacked, and some room (replaced files are only renamed)
    long long need = (changed.empty() ? 0 : m.pkg_size + sum_sizes(m.files)) + (xchanged.empty() ? 0 : m.xpkg_size + sum_sizes(m.xfiles)) + (64LL << 20);
    ULARGE_INTEGER fr; bool got_free = GetDiskFreeSpaceExW(wide(P.exedir).c_str(), &fr, nullptr, nullptr) != 0;
    if (const char* t = getenv("SWR_FE_TEST") ? getenv("SWR_TEST_FREE_MB") : nullptr) { fr.QuadPart = (ULONGLONG)atoll(t) << 20; got_free = true; }   // tests: a nearly full disk
    if (got_free && (long long)fr.QuadPart < need) {
        set_error(trf("not enough free space for the update: %lld MB needed, %lld MB free. Nothing was changed", (need >> 20) + 1, (long long)(fr.QuadPart >> 20))); return 0; }
    // a download from a stopped install is kept (continued if it is the same package); unpacked files are not
    { WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(wide(join(tmp, "*")).c_str(), &fd);
      if (h != INVALID_HANDLE_VALUE) { do { std::string n = utf8(fd.cFileName); if (n == "." || n == "..") continue; std::string p = join(tmp, n);
          if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) remove_tree(p); else if (n != m.pkg && n != m.xpkg) DeleteFileW(wide(p).c_str()); } while (FindNextFileW(h, &fd)); FindClose(h); } }
    make_dirs(tmp);
    bool rebuild = false, exe = false;
    bool had_journal = file_exists(journal_path());
    std::string bk = journal_backup(), have = installed_version();
    if (bk.empty()) bk = join(join(P.exedir, "update_backup"), (have.empty() ? std::string("before") : have) + "-" + now_stamp());
    write_text(join(tmp, "manifest.txt"), mtext);
    if (!write_text(journal_path(), "# an update is being installed (fe_update.cpp): finished at the next start if it stops\nversion " + m.version + "\nbackup " + bk + "\n")) {
        set_error("cannot write in the game folder (disk full or read-only?): nothing was changed"); return 0; }
    auto fail = [&](const std::string& e) { remove_tree(join(tmp, "x-" + m.pkg)); remove_tree(join(tmp, "x-" + m.xpkg)); if (!had_journal) DeleteFileW(wide(journal_path()).c_str()); set_error(e); return (DWORD)0; };
    if (!changed.empty() && !install_pkg(m, m.pkg, m.pkg_sha, m.pkg_size, changed, tmp, bk, &rebuild, &exe, &err)) return fail(err);
    if (!changed.empty() || !file_exists(join(P.exedir, "update.txt")) || installed_version() != m.version) record_installed(bk, mtext);
    if (!xchanged.empty()) {   // the bundled Clang (recompiler\clang): new files only, so nothing to back up
        if (!install_pkg(m, m.xpkg, m.xpkg_sha, m.xpkg_size, xchanged, tmp, bk, &rebuild, &exe, &err)) {
            remove_tree(tmp); DeleteFileW(wide(journal_path()).c_str()); InterlockedIncrement(&g_gen);   // the release itself is in
            set_error(trf("the compiler download failed: %s", tr(err).c_str())); return 0; }
    }
    remove_tree(tmp); DeleteFileW(wide(journal_path()).c_str()); InterlockedIncrement(&g_gen);
    ulock(); g_us.stage = rebuild ? UP_REBUILD : UP_INSTALLED; g_us.rebuild = rebuild; g_us.restart = exe || g_us.restart; g_us.files = (int)(changed.size() + xchanged.size()); g_us.installed = m.version; g_us.compiler = false; g_us.repair = 0; g_us.pct = 100; uunlock();
    return 0;
}
void update_install_async() {
    ulock(); bool ok = g_us.stage == UP_AVAILABLE && !g_us.manual; if (ok) { g_us.stage = UP_DOWNLOADING; g_us.pct = 0; g_us.what = "Checking files"; } uunlock(); if (!ok) return;
    CloseHandle(CreateThread(nullptr, 0, install_thread, nullptr, 0, nullptr));
}
// at start, before anything else: an install stopped after it began replacing files is finished from update_tmp
void update_resume() {
    if (!file_exists(journal_path())) return;
    std::string tmp = join(P.exedir, "update_tmp"), bk = journal_backup(), mtext = read_text(join(tmp, "manifest.txt"));
    Manifest m = parse_manifest(mtext);
    if (bk.empty() || !m.ok) { remove_tree(join(tmp, "x-" + m.pkg)); return; }   // nothing unpacked yet: the journal stays, so the next install keeps this backup folder
    bool rebuild = false, exe = false; int moved = 0; std::string err;
    move_in(m.files, join(tmp, "x-" + m.pkg), bk, false, &rebuild, &exe, &moved, &err);
    bool all = true; for (auto& f : m.files) { std::string p = local_path(f.path); if (!file_exists(p) || file_size(p) != f.size) { all = false; break; } }
    if (!all) { if (moved) InterlockedIncrement(&g_gen); return; }   // incomplete: a check offers the rest (REPAIR / UPDATE) into the same backup
    record_installed(bk, mtext);
    if (!m.xpkg.empty()) move_in(m.xfiles, join(tmp, "x-" + m.xpkg), bk, false, &rebuild, &exe, &moved, &err);
    remove_tree(tmp); DeleteFileW(wide(journal_path()).c_str()); InterlockedIncrement(&g_gen);
    // a recompiler file moved: code_patches_stale() sees it (setup.ok inputs) and the game code is rebuilt
    ulock(); g_us = UpdateState(); g_us.installed = m.version; g_us.resumed = true; g_us.files = moved; g_us.restart = exe;
    g_us.stage = exe ? UP_INSTALLED : UP_IDLE; uunlock();
}
// a setup finished: the game code is built with the recompiler installed now, so an update's REBUILD is done (no banner,
// and PLAY starts the game). A changed EXE still asks for its restart
void update_rebuilt() { ulock(); if (g_us.stage == UP_REBUILD) { g_us.stage = UP_INSTALLED; g_us.rebuild = false; } uunlock(); }

// ---------------------------------------------------------------- undo (the newest update_backup folder back in place)
// only the folders installs made (<version>-<date>); "undone-*" holds what an undo replaced and is never restored
bool update_rollback(std::string* msg, bool* rebuild, bool* restart) {
    std::string root = join(P.exedir, "update_backup"), dir; std::vector<std::string> rels;
    std::function<void(const std::string&)> walk = [&](const std::string& r) {
        WIN32_FIND_DATAW f; HANDLE k = FindFirstFileW(wide(join(join(dir, r), "*")).c_str(), &f); if (k == INVALID_HANDLE_VALUE) return;
        do { std::wstring n = f.cFileName; if (n == L"." || n == L"..") continue; std::string rr = r.empty() ? utf8(n) : join(r, utf8(n));
            if (f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) walk(rr); else rels.push_back(rr); } while (FindNextFileW(k, &f)); FindClose(k); };
    for (;;) {
        WIN32_FIND_DATAW fd; std::string newest; FILETIME nt = {};
        HANDLE h = FindFirstFileW(wide(join(root, "*")).c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) { do { std::wstring n = fd.cFileName; if (n == L"." || n == L".." || !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || n.rfind(L"undone-", 0) == 0) continue;
            if (newest.empty() || CompareFileTime(&fd.ftCreationTime, &nt) > 0) { newest = utf8(n); nt = fd.ftCreationTime; } } while (FindNextFileW(h, &fd)); FindClose(h); }
        if (newest.empty()) { *msg = "No earlier version to go back to."; return false; }
        dir = join(root, newest); rels.clear(); walk("");
        if (!rels.empty()) break;
        remove_empty_dirs(dir);   // an emptied leftover: try the one before it
    }
    std::string aside = join(root, "undone-" + now_stamp());
    *rebuild = false; *restart = false; int n = 0;
    for (auto& r : rels) {
        std::string cur = join(P.exedir, r), b = join(dir, r);
        if (file_exists(cur)) { std::string a = join(aside, r); parent_dirs(a); MoveFileExW(wide(cur).c_str(), wide(a).c_str(), MOVEFILE_REPLACE_EXISTING); }
        parent_dirs(cur);
        if (MoveFileExW(wide(b).c_str(), wide(cur).c_str(), MOVEFILE_REPLACE_EXISTING)) n++;
        if (_strnicmp(r.c_str(), "recompiler\\", 11) == 0) *rebuild = true;
        if (_stricmp(r.c_str(), (P.exename + ".exe").c_str()) == 0) *restart = true;
    }
    remove_empty_dirs(dir); InterlockedIncrement(&g_gen);
    *msg = trf("Went back to the previous version (%d files). The newer files are in %s.", n, ("update_backup\\" + aside.substr(root.size() + 1)).c_str());
    ulock(); g_us = UpdateState(); g_us.installed = installed_version(); uunlock();
    return true;
}

// ---------------------------------------------------------------- restart into the new EXE
bool update_restart() {
    STARTUPINFOW si = {sizeof si}; PROCESS_INFORMATION pi;
    std::wstring cmd = L"\"" + wide(P.exe) + L"\""; std::vector<wchar_t> c(cmd.begin(), cmd.end()); c.push_back(0);
    if (!CreateProcessW(wide(P.exe).c_str(), c.data(), nullptr, nullptr, FALSE, 0, nullptr, wide(P.exedir).c_str(), &si, &pi)) return false;
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread); return true;
}

} // namespace fe
