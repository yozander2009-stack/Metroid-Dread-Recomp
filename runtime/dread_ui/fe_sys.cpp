// Front end: files, the setup process, migration, save backups, mods, controllers and hardware detection.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <urlmon.h>   // URLDownloadToFileW: the button-icon packs
#include <shlobj.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <dxgi.h>
#include <wincodec.h>   // the mod store's thumbnails (image_decode)
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>   // vk_ray_queries: loaded at run time from vulkan-1.dll
#include "fe.h"
#include "fe_sys.h"
#include "../sdl3.h"
#include <io.h>       // _commit
#include <cstdio>
#include <cstring>
#include <ctime>
#include <algorithm>
#include <filesystem>
#include <thread>
#include <chrono>

#include "../randovania_patch.h"

namespace fe {

Paths P;

// ---------------------------------------------------------------- strings / files
std::string utf8(const std::wstring& w) {
    if (w.empty()) return {}; int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0); WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr); return s;
}
std::wstring wide(const std::string& s) {
    if (s.empty()) return {}; int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0); MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n); return w;
}
std::string join(const std::string& a, const std::string& b) {
    if (a.empty()) return b; char c = a.back(); return (c == '\\' || c == '/') ? a + b : a + "\\" + b;
}
bool file_exists(const std::string& p) { DWORD a = GetFileAttributesW(wide(p).c_str()); return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY); }
bool dir_exists(const std::string& p) { DWORD a = GetFileAttributesW(wide(p).c_str()); return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY); }
long long file_size(const std::string& p) {
    WIN32_FILE_ATTRIBUTE_DATA d; if (!GetFileAttributesExW(wide(p).c_str(), GetFileExInfoStandard, &d)) return -1;
    return ((long long)d.nFileSizeHigh << 32) | d.nFileSizeLow;
}
/* a drive path past the classic 260-character limit, with the \\?\ prefix that lifts it (mods nest deep: the Portuguese
   translation's Yuzu layout is 11 folders down, and a download folder adds its own); other paths as they are */
static std::wstring lp(const std::string& s) {
    std::wstring w = wide(s);
    if (w.size() < 240 || w.size() < 3 || w[1] != L':') return w;
    for (auto& c : w) if (c == L'/') c = L'\\';
    return L"\\\\?\\" + w;
}
bool make_dirs(const std::string& p) {
    if (p.size() < 240) { int r = SHCreateDirectoryExW(nullptr, wide(p).c_str(), nullptr); return r == ERROR_SUCCESS || r == ERROR_ALREADY_EXISTS || r == ERROR_FILE_EXISTS; }
    /* SHCreateDirectoryExW takes no long paths: one level at a time */
    for (size_t i = 3; i <= p.size(); i++)
        if (i == p.size() || p[i] == '\\' || p[i] == '/') {
            std::wstring w = lp(p.substr(0, i));
            if (!CreateDirectoryW(w.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return false;
        }
    return true;
}
std::string read_text(const std::string& p) {
    FILE* f = _wfopen(wide(p).c_str(), L"rb"); if (!f) return {};
    std::string s; char b[65536]; size_t n; while ((n = fread(b, 1, sizeof b, f)) > 0) s.append(b, n); fclose(f); return s;
}
bool write_text(const std::string& p, const std::string& s) {
    std::string tmp = p + ".tmp"; DeleteFileW(wide(tmp).c_str());   // a link of that name is removed, not written through
    FILE* f = _wfopen(wide(tmp).c_str(), L"wb"); if (!f) return false;
    bool ok = fwrite(s.data(), 1, s.size(), f) == s.size(); ok = fclose(f) == 0 && ok;
    if (!ok) { DeleteFileW(wide(tmp).c_str()); return false; }
    return MoveFileExW(wide(tmp).c_str(), wide(p).c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}
std::string now_stamp() { time_t t = time(nullptr); tm l; localtime_s(&l, &t); char b[32]; strftime(b, sizeof b, "%Y%m%d-%H%M%S", &l); return b; }

// argv[0] (main.c) is in the ANSI code page (itself UTF-8 with app.manifest, Windows 10 1903 on), but every path here is UTF-8: a folder name with an accented letter (#89) read
// as broken UTF-8 and setup reported the recompiler missing. The folder comes from the EXE's own wide path instead.
std::string acp_to_utf8(const char* s) {
    int n = MultiByteToWideChar(CP_ACP, 0, s, -1, nullptr, 0); if (n <= 1) return s;
    std::wstring w(n - 1, 0); MultiByteToWideChar(CP_ACP, 0, s, -1, &w[0], n); return utf8(w);
}
void Paths::init(const char* dir, const char* name) {
    exedir = acp_to_utf8(dir); exename = acp_to_utf8(name);
    { std::vector<wchar_t> m(32768); DWORD n = GetModuleFileNameW(nullptr, m.data(), (DWORD)m.size());
      if (n && n < m.size()) { std::wstring w(m.data(), n); size_t s = w.find_last_of(L"\\/"); if (s != std::wstring::npos) exedir = utf8(w.substr(0, s + 1)); } }

    for (auto& c : exedir) if (c == '/') c = '\\';
    // each kind of file where it always was, unless a flag or variable moved it (main.c paths.inc, ANSI like argv[0])
    auto kind = [&](int k, const std::string& def) { return path_set(k) ? acp_to_utf8(path_dir(k)) : def; };
    game = kind(0, exedir);
    exe = join(exedir, exename + ".exe"); ini = join(kind(2, exedir), exename + ".ini"); data = join(game, exename + "_data");
    code = join(game, exename + "_code.dll"); build = join(game, exename + "_build"); recompiler = join(exedir, "recompiler");
    setup_ok = join(data, "setup.ok");
    saves = kind(1, join(data, "save")); cache = kind(3, exedir); logs = kind(4, exedir);
    cheats = path_set(2) ? join(acp_to_utf8(path_dir(2)), "cheats") : join(data, "cheats");
    captures = path_set(4) ? join(logs, "captures") : join(exedir, "captures");
    wchar_t* ad = nullptr; if (SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &ad) == S_OK) { appdata = join(utf8(ad), "MetroidDreadRecomp"); CoTaskMemFree(ad); }
}

// ---------------------------------------------------------------- INI
static bool ini_kv(const std::string& ln, std::string& k, std::string& v) {
    size_t a = ln.find_first_not_of(" \t"); if (a == std::string::npos) return false;
    char c = ln[a]; if (c == ';' || c == '#' || c == '[') return false;
    size_t e = ln.find('=', a); if (e == std::string::npos) return false;
    k = ln.substr(a, e - a); while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
    v = ln.substr(e + 1); size_t b = v.find_first_not_of(" \t"); v = b == std::string::npos ? "" : v.substr(b);
    while (!v.empty() && (v.back() == ' ' || v.back() == '\t' || v.back() == '\r')) v.pop_back();
    return true;
}
bool IniFile::load(const std::string& p) {
    path = p; lines.clear(); unreadable = false; std::string s = read_text(p); if (s.empty() && !file_exists(p)) return false;   // no file yet
    if ((long long)s.size() != file_size(p)) { unreadable = true; return false; }   // locked by another program, or a disk error
    size_t i = 0; while (i <= s.size()) { size_t e = s.find('\n', i); if (e == std::string::npos) e = s.size();
        std::string l = s.substr(i, e - i); if (!l.empty() && l.back() == '\r') l.pop_back(); if (!(e == s.size() && l.empty())) lines.push_back(l); i = e + 1; }
    return true;
}
bool IniFile::save() const { if (unreadable) return false; std::string s; for (auto& l : lines) { s += l; s += "\r\n"; } return write_text(path, s); }
std::string IniFile::get(const char* key, const char* def) const {
    std::string k, v; for (auto& l : lines) if (ini_kv(l, k, v) && k == key) return v; return def;
}
bool IniFile::has(const char* key) const { std::string k, v; for (auto& l : lines) if (ini_kv(l, k, v) && k == key) return true; return false; }
void IniFile::set(const char* section, const char* key, const std::string& value) {
    std::string k, v;
    for (auto& l : lines) if (ini_kv(l, k, v) && k == key) { l = std::string(key) + "=" + value; return; }
    int sec_end = -1; bool in = false;
    for (int i = 0; i < (int)lines.size(); i++) {
        const std::string& l = lines[i]; size_t a = l.find_first_not_of(" \t");
        if (a != std::string::npos && l[a] == '[') { in = l.substr(a + 1, l.find(']') - a - 1) == section; if (in) sec_end = i + 1; continue; }
        if (in && a != std::string::npos) sec_end = i + 1;
    }
    if (sec_end >= 0) lines.insert(lines.begin() + sec_end, std::string(key) + "=" + value);
    else { lines.push_back(""); lines.push_back(std::string("[") + section + "]"); lines.push_back(std::string(key) + "=" + value); }
}

// ---------------------------------------------------------------- dialogs / shell
std::string pick_folder(void* owner, const char* title) {
    std::string out; IFileOpenDialog* d = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return out;
    DWORD o; d->GetOptions(&o); d->SetOptions(o | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM); d->SetTitle(wide(title).c_str());
    if (SUCCEEDED(d->Show((HWND)owner))) { IShellItem* it; if (SUCCEEDED(d->GetResult(&it))) { PWSTR p; if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) { out = utf8(p); CoTaskMemFree(p); } it->Release(); } }
    d->Release(); return out;
}
std::string pick_file(void* owner, const char* title, const wchar_t* fname, const wchar_t* fspec) {
    std::string out; IFileOpenDialog* d = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return out;
    COMDLG_FILTERSPEC f = {fname, fspec}; d->SetFileTypes(1, &f); d->SetTitle(wide(title).c_str());
    if (SUCCEEDED(d->Show((HWND)owner))) { IShellItem* it; if (SUCCEEDED(d->GetResult(&it))) { PWSTR p; if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) { out = utf8(p); CoTaskMemFree(p); } it->Release(); } }
    d->Release(); return out;
}
void open_in_explorer(const std::string& p) { ShellExecuteW(nullptr, L"open", wide(p).c_str(), nullptr, nullptr, SW_SHOWNORMAL); }
void open_in_notepad(const std::string& p) { ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + wide(p) + L"\"").c_str(), nullptr, SW_SHOWNORMAL); }
bool recycle(const std::string& p) {
    std::wstring w = wide(p); w.push_back(0); w.push_back(0);
    SHFILEOPSTRUCTW op = {}; op.wFunc = FO_DELETE; op.pFrom = w.c_str(); op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
    return SHFileOperationW(&op) == 0;
}
// deletes for real, a link as a link (never what it points to): for the folders made here, which nobody needs back
static bool remove_tree(const std::string& p) {
    const std::wstring w = lp(p); DWORD a = GetFileAttributesW(w.c_str());
    if (a == INVALID_FILE_ATTRIBUTES) { DWORD e = GetLastError(); return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND; }
    if (a & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(w.c_str(), a & ~FILE_ATTRIBUTE_READONLY);
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) return DeleteFileW(w.c_str()) != 0;
    if (!(a & FILE_ATTRIBUTE_REPARSE_POINT)) {
        std::vector<std::string> kids; WIN32_FIND_DATAW d; HANDLE h = FindFirstFileW(lp(join(p, "*")).c_str(), &d);
        if (h != INVALID_HANDLE_VALUE) { do { std::string n = utf8(d.cFileName); if (n != "." && n != "..") kids.push_back(join(p, n)); } while (FindNextFileW(h, &d)); FindClose(h); }
        for (auto& k : kids) remove_tree(k);
    }
    return RemoveDirectoryW(w.c_str()) != 0;
}

// never follows a link (the first one goes to *link). Other reparse points, a cloud service's files, are files like any other
template <class F> static void walk(const std::string& root, const std::string& rel, F&& f, std::string* link = nullptr) {
    WIN32_FIND_DATAW d; HANDLE h = FindFirstFileW(lp(join(join(root, rel), "*")).c_str(), &d); if (h == INVALID_HANDLE_VALUE) return;
    do { std::string n = utf8(d.cFileName); if (n == "." || n == "..") continue;
         std::string r = rel.empty() ? n : rel + "\\" + n;
         if ((d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(d.dwReserved0)) { if (link && link->empty()) *link = r; continue; }
         if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { f(r, true, 0LL); walk(root, r, f, link); }
         else f(r, false, ((long long)d.nFileSizeHigh << 32) | d.nFileSizeLow);
    } while (FindNextFileW(h, &d)); FindClose(h);
}
static std::string tree_link(const std::string& p) { std::string l; walk(p, "", [](const std::string&, bool, long long) {}, &l); return l; }   // a link below p, "" = none
long long dir_size(const std::string& p, int* files) {
    long long t = 0; int n = 0; walk(p, "", [&](const std::string&, bool dir, long long sz) { if (!dir) { t += sz; n++; } });
    if (files) *files = n; return t;
}
bool copy_tree(const std::string& src, const std::string& dst, std::string* err, bool overwrite) {
    if (!make_dirs(dst)) { if (err) *err = trf("cannot create %s", dst.c_str()); return false; }
    bool ok = true;
    walk(src, "", [&](const std::string& r, bool dir, long long) {
        if (!ok) return; std::string d = join(dst, r);
        if (dir) { if (!make_dirs(d)) { ok = false; if (err) *err = trf("cannot create %s", d.c_str()); } return; }
        if (!overwrite && file_exists(d)) return;
        if (!CopyFileW(lp(join(src, r)).c_str(), lp(d).c_str(), FALSE)) { ok = false; if (err) *err = trf("cannot copy %s", r.c_str()); }
    });
    return ok;
}
bool trees_equal(const std::string& a, const std::string& b) {
    bool eq = true;
    walk(a, "", [&](const std::string& r, bool dir, long long) {
        if (!eq || dir) return;
        std::string x = read_text(join(a, r)), y = read_text(join(b, r)); if (x != y || !file_exists(join(b, r))) eq = false; });
    return eq;
}

// ---------------------------------------------------------------- installed game
GameCheck check_installed() {
    GameCheck g;
    g.code_ok = file_exists(P.code) && file_size(P.code) > 50 * 1024 * 1024;
    g.exefs_ok = file_exists(join(P.data, "exefs\\main")) && file_exists(join(P.data, "exefs\\main.npdm"));
    g.romfs_ok = dir_exists(join(P.data, "romfs\\system")) && dir_exists(join(P.data, "romfs\\packs"));
    g.data_ok = g.exefs_ok && g.romfs_ok;
    g.setup_ok = file_exists(P.setup_ok);
    if (!g.code_ok) g.summary = "The game has not been compiled yet.";
    else if (!g.data_ok) g.summary = "Game data is missing.";
    else g.summary = "Ready.";
    return g;
}

// ---------------------------------------------------------------- setup process
static CRITICAL_SECTION g_cs; static bool g_cs_init;
void setup_lock() { if (!g_cs_init) { InitializeCriticalSection(&g_cs); g_cs_init = true; } EnterCriticalSection(&g_cs); }
void setup_unlock() { LeaveCriticalSection(&g_cs); }
std::string recompiler_python() { return join(P.recompiler, "python\\python.exe"); }

struct ReaderArg { SetupJob* j; HANDLE rd; HANDLE proc; HANDLE job; };
static DWORD WINAPI reader(void* p) {
    ReaderArg* a = (ReaderArg*)p; SetupJob& j = *a->j; std::string buf; char b[4096]; DWORD n;
    std::string logpath = join(P.logs, "setup.log");
    FILE* lf = _wfopen(wide(logpath).c_str(), L"ab");
    while (ReadFile(a->rd, b, sizeof b, &n, nullptr) && n) {
        buf.append(b, n); size_t e;
        while ((e = buf.find('\n')) != std::string::npos) {
            std::string l = buf.substr(0, e); buf.erase(0, e + 1); if (!l.empty() && l.back() == '\r') l.pop_back();
            if (lf) { fwrite(l.data(), 1, l.size(), lf); fwrite("\r\n", 1, 2, lf); fflush(lf); }
            setup_lock();
            if (l.rfind("@@P ", 0) == 0) {   // @@P <percent> <stage>|<message>
                float pc = (float)atof(l.c_str() + 4); size_t s = l.find(' ', 4), bar = l.find('|');
                j.pct = pc; if (s != std::string::npos) { j.stage = l.substr(s + 1, bar == std::string::npos ? std::string::npos : bar - s - 1); if (bar != std::string::npos) j.message = l.substr(bar + 1); }
            } else if (l.rfind("@@E ", 0) == 0) { j.error = l.substr(4); j.failed = true; }
            else if (l.rfind("@@W ", 0) == 0) { j.wrong = l.substr(4); }
            else if (l == "@@D") { j.done = true; }
            else { j.log.push_back(l); if (j.log.size() > 5000) j.log.erase(j.log.begin(), j.log.begin() + 1000); }
            setup_unlock();
        }
    }
    WaitForSingleObject(a->proc, INFINITE); DWORD code = 1; GetExitCodeProcess(a->proc, &code);
    setup_lock();
    if (!j.done && !j.failed) { j.failed = true; if (j.error.empty()) j.error = j.cancelled ? std::string("Cancelled.") : trf("The recompiler stopped unexpectedly (exit code %lu).", code); }
    if (code != 0 && !j.cancelled && j.error.empty()) j.error = "The compiler stopped with an error (see the log).";
    j.running = false; j.proc = nullptr;
    setup_unlock();
    if (lf) fclose(lf);
    CloseHandle(a->rd); CloseHandle(a->proc); CloseHandle(a->job); delete a; return 0;
}

bool setup_start(SetupJob& j) {
    std::string py = recompiler_python(), script = join(P.recompiler, "dread_setup.py");
    if (!file_exists(py) || !file_exists(script)) { j.failed = true; j.error = trf("The recompiler is missing: expected %s (python\\python.exe and dread_setup.py). Re-extract the release.", P.recompiler.c_str()); return false; }
    // command-line quoting: a backslash before the closing quote must be doubled ("C:\dir\\")
    auto q = [](const std::string& v) { std::wstring w = wide(v); size_t n = 0; while (n < w.size() && w[w.size() - 1 - n] == L'\\') n++; w.append(n, L'\\'); return L"\"" + w + L"\""; };
    make_dirs(P.game);   // a game folder set by --game-dir may not exist yet
    std::wstring cmd = q(py) + L" -I -u " + q(script) + L" --out " + q(P.game) + L" --name " + q(P.exename) + L" --base " + q(j.base);
    if (!j.update.empty()) cmd += L" --update " + q(j.update);
    if (j.verify) cmd += L" --verify";
    SECURITY_ATTRIBUTES sa = {sizeof sa, nullptr, TRUE}; HANDLE rd, wr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return false; SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si = {sizeof si}; si.dwFlags = STARTF_USESTDHANDLES; si.hStdOutput = wr; si.hStdError = wr; si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi;
    HANDLE job = CreateJobObjectW(nullptr, nullptr);   // cancel ends python and every compiler it started
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li = {}; li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li);
    std::vector<wchar_t> c(cmd.begin(), cmd.end()); c.push_back(0);
    j.log.clear(); j.error.clear(); j.wrong.clear(); j.pct = 0; j.done = j.failed = j.cancelled = false; j.running = true; j.stage = "Starting"; j.message = "";
    { std::string lp = join(P.logs, "setup.log"); FILE* f = _wfopen(wide(lp).c_str(), L"ab"); if (f) { fprintf(f, "\r\n===== setup %s =====\r\n", now_stamp().c_str()); fclose(f); } }
    if (!CreateProcessW(nullptr, c.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED | BELOW_NORMAL_PRIORITY_CLASS, nullptr, wide(P.recompiler).c_str(), &si, &pi)) {
        CloseHandle(rd); CloseHandle(wr); CloseHandle(job); j.running = false; j.failed = true; j.error = trf("Could not start the recompiler (error %lu).", GetLastError()); return false;
    }
    AssignProcessToJobObject(job, pi.hProcess); ResumeThread(pi.hThread); CloseHandle(pi.hThread); CloseHandle(wr);
    j.proc = job;
    ReaderArg* a = new ReaderArg{&j, rd, pi.hProcess, job};
    CloseHandle(CreateThread(nullptr, 0, reader, a, 0, nullptr));
    return true;
}
void setup_cancel(SetupJob& j) { setup_lock(); if (j.running && j.proc) { j.cancelled = true; TerminateJobObject((HANDLE)j.proc, 1); } setup_unlock(); }

// ---------------------------------------------------------------- migration
static std::string json_str(const std::string& s, const char* key) {
    std::string k = std::string("\"") + key + "\""; size_t p = s.find(k); if (p == std::string::npos) return {};
    p = s.find(':', p + k.size()); if (p == std::string::npos) return {}; p++;
    while (p < s.size() && (s[p] == ' ' || s[p] == '\t' || s[p] == '\r' || s[p] == '\n')) p++;
    if (p < s.size() && s[p] == '"') { std::string out; for (size_t i = p + 1; i < s.size() && s[i] != '"'; i++) { if (s[i] == '\\' && i + 1 < s.size()) { i++; out += s[i] == '\\' ? '\\' : s[i]; } else out += s[i]; } return out; }
    size_t e = s.find_first_of(",}\r\n", p); return s.substr(p, e - p);
}
static std::string old_json_path() {
    wchar_t* ad = nullptr; std::string r; if (SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &ad) == S_OK) { r = join(utf8(ad), "DreadLauncher\\config.json"); CoTaskMemFree(ad); } return r;
}
OldInstall describe_old(const std::string& exe) {
    OldInstall o; o.exe = exe; std::string base = exe.substr(0, exe.size() - 4), dir = exe.substr(0, exe.find_last_of("\\/"));
    if (file_exists(base + ".ini")) o.ini = base + ".ini";
    if (dir_exists(base + "_data\\save")) { o.saves = base + "_data\\save"; o.save_bytes = dir_size(o.saves); }
    if (dir_exists(base + "_data\\mods")) { o.mods = base + "_data\\mods"; o.mods_bytes = dir_size(o.mods); }
    if (dir_exists(join(dir, "shader_cache"))) { o.shader_cache = join(dir, "shader_cache"); o.cache_bytes += dir_size(o.shader_cache); }
    if (dir_exists(join(dir, "vulkan_native"))) { o.vk_cache = join(dir, "vulkan_native"); o.cache_bytes += dir_size(o.vk_cache); }
    if (file_exists(join(dir, "SDL3.dll"))) o.sdl = join(dir, "SDL3.dll");
    std::string jp = old_json_path(); if (file_exists(jp)) o.json = jp;
    return o;
}
std::vector<OldInstall> find_old_installs() {
    std::vector<OldInstall> r; std::string jp = old_json_path();
    if (file_exists(jp)) {
        std::string exe = json_str(read_text(jp), "exe");
        if (!exe.empty() && file_exists(exe) && _stricmp(exe.c_str(), P.exe.c_str())) r.push_back(describe_old(exe));
    }
    return r;
}
MigrateResult migrate(const OldInstall& o, bool settings, bool saves, bool mods, bool caches) {
    MigrateResult m; std::string err;
    if (settings && !o.ini.empty()) {
        IniFile src, dst; src.load(o.ini); dst.load(P.ini); if (dst.path.empty()) dst.path = P.ini;
        std::string sec = "Other"; int n = 0;
        for (auto& l : src.lines) {
            size_t a = l.find_first_not_of(" \t"); if (a == std::string::npos) continue;
            if (l[a] == '[') { sec = l.substr(a + 1, l.find(']') - a - 1); continue; }
            std::string k, v; if (!ini_kv(l, k, v)) continue;
            dst.set(sec.c_str(), k.c_str(), v); n++;
        }
        if (!o.json.empty()) {   // the Python launcher's own preferences
            std::string js = read_text(o.json);
            auto flag = [&](const char* jk, const char* ik) { std::string v = json_str(js, jk); if (v == "true" || v == "false") { dst.set("Launcher", ik, v == "true" ? "1" : "0"); n++; } };
            flag("sync_shaders", "wait_for_shaders"); flag("loading_60fps", "loading_60fps"); flag("cutscenes_60fps", "cutscenes_60fps"); flag("controller_navigation", "launcher_nav");
            std::string pr = json_str(js, "controller_prompts");
            if (!pr.empty()) { for (auto& ch : pr) ch = (char)tolower((unsigned char)ch); dst.set("Launcher", "launcher_prompts", pr == "automatic" ? "auto" : pr); }
            size_t lb = js.find("\"launcher_bindings\"");
            if (lb != std::string::npos) {
                std::string obj = js.substr(lb, js.find('}', lb) - lb + 1);
                const char* names[5] = {"Confirm", "Back", "Previous page", "Next page", "Play / home"}; std::string v; bool ok = true;
                for (int i = 0; i < 5; i++) { std::string x = json_str(obj, names[i]); if (x.empty()) { ok = false; break; } if (i) v += ","; v += x; }
                if (ok) dst.set("Launcher", "launcher_bindings", v);
            }
        }
        dst.set("Launcher", "migrated_from", o.exe);
        if (!dst.save()) { m.ok = false; m.text += tr("Settings could not be written.") + "\n"; } else m.text += trf("Settings: %d values imported.", n) + "\n";
    }
    if (saves && !o.saves.empty()) {
        std::string dst = P.saves, link = tree_link(o.saves); bool ok = true;
        if (!link.empty()) { m.ok = false; m.text += trf("The old save folder has a link in it (%s); saves not imported.", link.c_str()) + "\n"; goto after_saves; }
        if (dir_exists(dst) && (dir_size(dst) > 0 || !tree_link(dst).empty())) {   // keep what is there: back it up first
            std::string zip, e2; if (!backup_saves(&zip, &e2)) { m.ok = false; m.text += trf("Existing saves could not be backed up (%s); saves not imported.", tr(e2).c_str()) + "\n"; goto after_saves; }
            m.text += trf("Saves already here were backed up to %s.", zip.c_str()) + "\n";
        }
        // what an interrupted save left there (save_guard.inc) belongs to the files that are replaced now: it is in the backup
        walk(o.saves, "", [&](const std::string& r, bool dir, long long) { if (dir && ok) ok = remove_tree(join(dst, r) + ".undo"); });
        if (!ok) { m.ok = false; m.text += tr("The save folder is in use by another program; saves not imported.") + "\n"; goto after_saves; }
        if (!copy_tree(o.saves, dst, &err, true) || !trees_equal(o.saves, dst)) { m.ok = false; m.text += trf("Saves: copy failed (%s).", tr(err).c_str()) + "\n"; }
        else m.text += tr("Saves: copied and verified (the originals were only read).") + "\n";
    }
after_saves:
    if (mods && !o.mods.empty()) { if (copy_tree(o.mods, mods_dir(), &err, false)) m.text += tr("Mods copied.") + "\n"; else { m.ok = false; m.text += trf("Mods: %s", tr(err).c_str()) + "\n"; } }
    if (caches) {
        if (!o.shader_cache.empty()) copy_tree(o.shader_cache, join(P.cache, "shader_cache"), &err, false);
        if (!o.vk_cache.empty()) copy_tree(o.vk_cache, join(P.cache, "vulkan_native"), &err, false);
        if (!o.shader_cache.empty() || !o.vk_cache.empty()) m.text += tr("Shader caches copied.") + "\n";
    }
    if (!o.sdl.empty() && !file_exists(join(P.exedir, "SDL3.dll"))) {   // SDL3 and the libusb it uses for Switch 2 controllers
        CopyFileW(wide(o.sdl).c_str(), wide(join(P.exedir, "SDL3.dll")).c_str(), TRUE);
        std::string u = join(o.sdl.substr(0, o.sdl.find_last_of("\\/")), "libusb-1.0.dll");
        if (file_exists(u)) CopyFileW(wide(u).c_str(), wide(join(P.exedir, "libusb-1.0.dll")).c_str(), TRUE); }
    return m;
}

// ---------------------------------------------------------------- save backups: a stored (uncompressed) zip, verified by reading it back
static unsigned crc_table[256];
static unsigned crc32(const std::string& d) {
    if (!crc_table[1]) for (unsigned i = 0; i < 256; i++) { unsigned c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; crc_table[i] = c; }
    unsigned c = 0xFFFFFFFFu; for (unsigned char b : d) c = crc_table[(c ^ b) & 0xFF] ^ (c >> 8); return c ^ 0xFFFFFFFFu;
}
struct ZipEntry { std::string name, data; unsigned crc; unsigned off; };
static std::string stored_zip(std::vector<ZipEntry>& es) {
    std::string z; auto u16 = [&](unsigned v) { z += (char)(v & 255); z += (char)(v >> 8 & 255); };
    auto u32 = [&](unsigned v) { u16(v & 0xFFFF); u16(v >> 16); };
    for (auto& e : es) { e.crc = crc32(e.data); e.off = (unsigned)z.size(); u32(0x04034b50); u16(20); u16(0x0800); u16(0); u16(0); u16(0); u32(e.crc); u32((unsigned)e.data.size()); u32((unsigned)e.data.size()); u16((unsigned)e.name.size()); u16(0); z += e.name; z += e.data; }
    unsigned cd = (unsigned)z.size();
    for (auto& e : es) { u32(0x02014b50); u16(20); u16(20); u16(0x0800); u16(0); u16(0); u16(0); u32(e.crc); u32((unsigned)e.data.size()); u32((unsigned)e.data.size()); u16((unsigned)e.name.size()); u16(0); u16(0); u16(0); u16(0); u32(0); u32(e.off); z += e.name; }
    unsigned cdlen = (unsigned)z.size() - cd; u32(0x06054b50); u16(0); u16(0); u16((unsigned)es.size()); u16((unsigned)es.size()); u32(cdlen); u32(cd); u16(0);
    return z;
}
bool zip_write(const std::string& path, const std::vector<std::pair<std::string, std::string>>& files) {
    std::vector<ZipEntry> es; for (auto& f : files) { ZipEntry e; e.name = f.first; for (auto& c : e.name) if (c == '\\') c = '/'; e.data = f.second; es.push_back(e); }
    return write_text(path, stored_zip(es));
}
bool zip_extract(const std::string& zip, const std::string& dir, std::string* err) {
    make_dirs(dir);
    // Windows' bsdtar: refuses paths that leave -C. It can't open a path with letters outside the system's code page, so then
    // the archive is its input and the folder its current one
    wchar_t sys[MAX_PATH]; GetSystemDirectoryW(sys, MAX_PATH);
    std::wstring wz = wide(zip), wd = wide(dir), cmd = L"\"" + std::wstring(sys) + L"\\tar.exe\" -xf ";
    bool plain = true; for (wchar_t ch : wz + wd) plain = plain && ch < 128;
    STARTUPINFOW si = {sizeof si}; PROCESS_INFORMATION pi; HANDLE in = INVALID_HANDLE_VALUE;
    if (!plain) {
        SECURITY_ATTRIBUTES sa = {sizeof sa, nullptr, TRUE};
        in = CreateFileW(wz.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, &sa, OPEN_EXISTING, 0, nullptr);
        if (in == INVALID_HANDLE_VALUE) { if (err) *err = "The zip could not be extracted."; return false; }
        si.dwFlags = STARTF_USESTDHANDLES; si.hStdInput = in; si.hStdOutput = si.hStdError = INVALID_HANDLE_VALUE; cmd += L"-";
    } else cmd += L"\"" + wz + L"\" -C \"" + wd + L"\"";
    std::vector<wchar_t> c(cmd.begin(), cmd.end()); c.push_back(0);
    BOOL up = CreateProcessW(nullptr, c.data(), nullptr, nullptr, !plain, CREATE_NO_WINDOW, nullptr, plain ? nullptr : wd.c_str(), &si, &pi);
    if (in != INVALID_HANDLE_VALUE) CloseHandle(in);
    if (!up) { if (err) *err = "tar.exe could not start"; return false; }
    WaitForSingleObject(pi.hProcess, INFINITE); DWORD code = 1; GetExitCodeProcess(pi.hProcess, &code); CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    if (code != 0 && err) *err = "The zip could not be extracted.";
    return code == 0;
}
bool archive_extract(const std::string& arc, const std::string& dir, std::string* err) {   // Windows' bsdtar reads zip, rar and 7z
    if (zip_extract(arc, dir, err)) return true;
    if (err) *err = "The download could not be unpacked (zip, rar or 7z).";
    return false;
}
// WIC (Windows' own image decoders): JPEG, PNG, GIF, BMP, and WebP where its codec is installed. The GUIDs are
// written out here so nothing more is linked
bool image_decode(const std::string& bytes, int* w, int* h, std::vector<unsigned char>* rgba) {
    static const GUID CLSID_Factory = {0xcacaf262, 0x9370, 0x4615, {0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a}};   // CLSID_WICImagingFactory1
    static const GUID IID_Factory = {0xec5ec8a9, 0xc395, 0x4314, {0x9c, 0x77, 0x54, 0xd7, 0xa9, 0x35, 0xff, 0x70}};     // IID_IWICImagingFactory
    static const GUID RGBA32 = {0xf5c7ad2d, 0x6a8d, 0x43dd, {0xa7, 0xa8, 0xa2, 0x99, 0x35, 0x26, 0x1a, 0xe9}};          // GUID_WICPixelFormat32bppRGBA
    if (bytes.empty() || bytes.size() > (64u << 20)) return false;
    HRESULT ci = CoInitializeEx(nullptr, COINIT_MULTITHREADED);   // the store's worker thread
    IWICImagingFactory* f = nullptr; IWICStream* s = nullptr; IWICBitmapDecoder* d = nullptr; IWICBitmapFrameDecode* fr = nullptr; IWICFormatConverter* cv = nullptr;
    bool ok = false; UINT W = 0, H = 0;
    if (SUCCEEDED(CoCreateInstance(CLSID_Factory, nullptr, CLSCTX_INPROC_SERVER, IID_Factory, (void**)&f)) && SUCCEEDED(f->CreateStream(&s)) &&
        SUCCEEDED(s->InitializeFromMemory((BYTE*)bytes.data(), (DWORD)bytes.size())) &&
        SUCCEEDED(f->CreateDecoderFromStream(s, nullptr, WICDecodeMetadataCacheOnDemand, &d)) && SUCCEEDED(d->GetFrame(0, &fr)) &&
        SUCCEEDED(f->CreateFormatConverter(&cv)) && SUCCEEDED(cv->Initialize(fr, RGBA32, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) &&
        SUCCEEDED(cv->GetSize(&W, &H)) && W > 0 && H > 0 && W <= 4096 && H <= 4096) {
        rgba->resize((size_t)W * H * 4);
        if (SUCCEEDED(cv->CopyPixels(nullptr, W * 4, (UINT)rgba->size(), rgba->data()))) { *w = (int)W; *h = (int)H; ok = true; }
    }
    if (cv) cv->Release(); if (fr) fr->Release(); if (d) d->Release(); if (s) s->Release(); if (f) f->Release();
    if (ci == S_OK || ci == S_FALSE) CoUninitialize();
    return ok;
}
void open_url(const std::string& url) { if (url.rfind("https://", 0) == 0) ShellExecuteW(nullptr, L"open", wide(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL); }
bool ask_yes_no(const std::string& title, const std::string& text) {
    return MessageBoxW(GetActiveWindow(), wide(text).c_str(), wide(title).c_str(), MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2 | MB_SETFOREGROUND) == IDYES;
}
bool backup_saves(std::string* out, std::string* err) {
    std::string src = P.saves;
    if (!dir_exists(src)) { if (err) *err = "No saves yet."; return false; }
    { std::string l = tree_link(src); if (!l.empty()) { if (err) *err = trf("The save folder has a link in it (%s), and the files behind it can't be backed up. Put the real folder there, then try again.", l.c_str()); return false; } }
    std::vector<ZipEntry> es; long long before = dir_size(src); std::string bad;   // bad: a file that could not be read whole (locked, disk error)
    walk(src, "", [&](const std::string& r, bool dir, long long) { if (dir || !bad.empty()) return; ZipEntry e; e.name = "save/" + r; for (auto& c : e.name) if (c == '\\') c = '/'; e.data = read_text(join(src, r));
        if ((long long)e.data.size() != file_size(join(src, r))) { bad = r; return; } es.push_back(e); });
    if (!bad.empty()) { if (err) *err = trf("Could not read %s. Close the game and try again.", bad.c_str()); return false; }
    if (es.empty()) { if (err) *err = "The save folder is empty."; return false; }
    if (dir_size(src) != before) { if (err) *err = "Saves changed during the backup. Close the game and try again."; return false; }
    std::string z = stored_zip(es);
    make_dirs(backups_dir());
    std::string path = join(backups_dir(), "Metroid-Dread-saves-" + now_stamp() + ".zip");
    for (int k = 2; file_exists(path); k++) path = join(backups_dir(), "Metroid-Dread-saves-" + now_stamp() + "-" + std::to_string(k) + ".zip");   // never over another backup
    if (!write_text(path, z)) { if (err) *err = trf("Could not write %s", path.c_str()); return false; }
    std::string back = read_text(path);   // verify: same bytes, every entry's CRC still matches
    if (back != z) { if (err) *err = "Backup verification failed."; DeleteFileW(wide(path).c_str()); return false; }
    for (auto& e : es) if (crc32(back.substr(e.off + 30 + e.name.size(), e.data.size())) != e.crc) { if (err) *err = "Backup verification failed."; return false; }
    if (out) *out = path; return true;
}

// ---------------------------------------------------------------- problem reports: this game's logs and settings in one zip (no saves, no game files)
std::string cpu_name() {
    wchar_t b[256] = {}; DWORD n = sizeof b;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString", RRF_RT_REG_SZ, nullptr, b, &n) != ERROR_SUCCESS) return "";
    std::string s = utf8(b); while (!s.empty() && s.back() == ' ') s.pop_back(); while (!s.empty() && s[0] == ' ') s.erase(0, 1); return s;
}
std::string reports_dir() { return join(P.logs, "reports"); }
bool make_report(const std::string& info, std::string* out, std::string* err) {
    std::vector<ZipEntry> es; ZipEntry i; i.name = "system.txt"; i.data = info; es.push_back(i);
    const std::string n = P.exename;
    const std::string files[] = {n + ".log", n + ".previous.log", n + ".crash.log", "performance.txt", "threads.txt", "setup.log", n + ".ini", "update.txt"};
    for (auto& f : files) { std::string p = f == n + ".ini" ? P.ini : f == "update.txt" ? join(P.exedir, f) : join(P.logs, f); if (!file_exists(p)) continue; ZipEntry e; e.name = f; e.data = read_text(p);
        if (f == n + ".crash.log" && e.data == es.back().data) continue;   // the last run is the one that crashed: already in as .previous.log
        es.push_back(e); }
    for (auto& e : es) e.data = no_home(e.data);
    if (es.size() < 2) { if (err) *err = "There are no logs yet. Start the game once, then try again."; return false; }
    make_dirs(reports_dir());
    std::string path = join(reports_dir(), "Metroid-Dread-report-" + now_stamp() + ".zip");
    if (!write_text(path, stored_zip(es))) { if (err) *err = trf("Could not write %s", path.c_str()); return false; }
    if (out) *out = path; return true;
}

// ---------------------------------------------------------------- mods
std::string mods_dir() { return join(P.data, "mods"); }
std::string cheats_dir() { return P.cheats; }
std::string game_build_id() {
    FILE* f = _wfopen(wide(join(P.data, "exefs\\main")).c_str(), L"rb"); if (!f) return "";
    unsigned char b[0x48]; size_t n = fread(b, 1, sizeof b, f); fclose(f); if (n < 0x48 || memcmp(b, "NSO0", 4)) return "";
    char s[17]; for (int i = 0; i < 8; i++) snprintf(s + i * 2, 3, "%02X", b[0x40 + i]); return s;
}
unsigned game_text_size() {
    FILE* f = _wfopen(wide(join(P.data, "exefs\\main")).c_str(), L"rb"); if (!f) return 0;
    unsigned char b[0x20]; size_t n = fread(b, 1, sizeof b, f); fclose(f); if (n < 0x1C || memcmp(b, "NSO0", 4)) return 0;
    return b[0x18] | b[0x19] << 8 | b[0x1A] << 16 | (unsigned)b[0x1B] << 24;   // the text segment's size
}
std::vector<std::string> list_files(const std::string& dir) {
    std::vector<std::string> out; WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(lp(join(dir, "*")).c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) { do { if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) out.push_back(utf8(fd.cFileName)); } while (FindNextFileW(h, &fd)); FindClose(h); }
    std::sort(out.begin(), out.end());   // the runtime reads them in directory order: same as sorted on NTFS
    return out;
}
void walk_files(const std::string& root, const std::function<void(const std::string&)>& f) {
    walk(root, "", [&](const std::string& r, bool dir, long long) { if (!dir) f(r); });
}
void randovania_adopt(const std::string& mod);  // fe_randovania.inc
static bool g_order_unread;   // the list is there but another program holds it: not written, or every mod would be on in A-Z order
std::vector<Mod> mods_list() {
    std::vector<Mod> out; std::string d = mods_dir(); if (!dir_exists(d)) return out;
    std::vector<std::string> present;
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(wide(join(d, "*")).c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) { do { std::string n = utf8(fd.cFileName); if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && n != "." && n != "..") present.push_back(n); } while (FindNextFileW(h, &fd)); FindClose(h); }
    std::sort(present.begin(), present.end());
    std::string lo = read_text(join(d, "load_order.txt")); size_t i = 0; g_order_unread = lo.empty() && file_size(join(d, "load_order.txt")) > 0;
    while (i < lo.size()) { size_t e = lo.find('\n', i); if (e == std::string::npos) e = lo.size(); std::string l = lo.substr(i, e - i); i = e + 1;
        while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back(); if (l.empty() || l[0] == '#') continue;
        bool en = l[0] != '-'; std::string n = en ? l : l.substr(1); while (!n.empty() && n[0] == ' ') n.erase(0, 1);
        if (std::find(present.begin(), present.end(), n) != present.end() && std::none_of(out.begin(), out.end(), [&](const Mod& m) { return m.name == n; })) out.push_back({n, en, 0, 0}); }
    for (auto& n : present) if (std::none_of(out.begin(), out.end(), [&](const Mod& m) { return m.name == n; })) out.push_back({n, true, 0, 0});
    for (auto& m : out) randovania_adopt(join(d, m.name));
    for (auto& m : out) m.bytes = dir_size(join(join(d, m.name), "romfs"), &m.files);
    return out;
}
void mods_write(const std::vector<Mod>& m) {
    if (g_order_unread) return;
    make_dirs(mods_dir()); std::string s = "# Mod load order: first line = lowest priority. '-' disables a mod.\r\n";
    for (auto& x : m) s += (x.enabled ? "" : "-") + x.name + "\r\n";
    write_text(join(mods_dir(), "load_order.txt"), s);
}
static std::string find_romfs(const std::string& root) {
    const char* id = "010093801237C000";
    std::string c[] = {join(root, "romfs"), join(root, std::string("atmosphere\\contents\\") + id + "\\romfs"), join(root, std::string("atmosphere\\titles\\") + id + "\\romfs"),
                       join(root, std::string("contents\\") + id + "\\romfs"), join(root, std::string(id) + "\\romfs")};
    for (auto& x : c) if (dir_exists(x)) return x;
    std::string found; walk(root, "", [&](const std::string& r, bool dir, long long) { if (found.empty() && dir) { size_t s = r.find_last_of('\\'); std::string leaf = s == std::string::npos ? r : r.substr(s + 1); if (!_stricmp(leaf.c_str(), "romfs")) found = join(root, r); } });
    if (!found.empty()) return found;
    for (const char* d : {"packs", "textures", "system", "gui", "sounds", "actors"}) if (dir_exists(join(root, d))) return root;
    if (file_exists(join(root, "config.ini"))) return root;   // the game's own settings file alone (difficulty mods)
    return {};
}
static bool create_randovania_stage(const std::string& path) { return CreateDirectoryW(lp(path).c_str(), nullptr) != 0; }
static bool publish_randovania_stage(const std::string& from, const std::string& to) { return MoveFileW(lp(from).c_str(), lp(to).c_str()) != 0; }
static void clean_randovania_stage(const std::string& path) { remove_tree(path); }
#include "fe_randovania.inc"
#include "fe_import.inc"

// the community's button-prompt mods on GameBanana (each a romfs with the two prompt textures)
const IconPack ICON_PACKS[3] = {
    {"Switch to XBOX Layout", "Xbox", "Krydar", "https://gamebanana.com/dl/679191"},
    {"Switch to PS4 Layout", "PlayStation 4", "Nova77", "https://gamebanana.com/dl/680684"},
    {"Switch to PS5 Layout", "PlayStation 5", "xSeRosiSx", "https://gamebanana.com/dl/681751"},
};
// NVIDIA DLSS (as Hookshot does it): NVIDIA's DLL is never bundled. One click on the Play screen, which says that it means
// accepting NVIDIA's licence, fetches it from NVIDIA's own repository at one pinned release, checks its SHA-256 and puts it
// next to the game, where NVIDIA's driver looks for it. Our code calls NGX through the driver; no NVIDIA code is compiled in.
#define DLSS_URL "https://github.com/NVIDIA/DLSS/raw/v310.9.16/lib/Windows_x86_64/rel/nvngx_dlss.dll"
#define DLSS_SHA "d00b5b0ab29c3ca101b70c3a5ecb3a01b7ef33766a3383a28a18623083e6123e"
const char* DLSS_LICENSE_URL = "https://github.com/NVIDIA/DLSS/blob/v310.9.16/LICENSE.txt";
static volatile LONG g_dlss_state; static std::string g_dlss_msg;
bool dlss_installed() { return file_exists(join(P.exedir, "nvngx_dlss.dll")); }
int dlss_get_state(std::string* msg) {   // msg == nullptr: acknowledge "done" (back to idle)
    if (!msg) return (int)InterlockedCompareExchange(&g_dlss_state, 0, 2);
    *msg = g_dlss_msg; return (int)g_dlss_state;
}
static DWORD WINAPI dlss_thread(void*) {
    std::string dst = join(P.exedir, "nvngx_dlss.dll"), part = dst + ".part";
    DeleteFileW(wide(part).c_str());
    std::string err;
    if (URLDownloadToFileW(nullptr, wide(DLSS_URL).c_str(), wide(part).c_str(), 0, nullptr) != S_OK) err = "Download failed: check the internet connection.";
    else if (sha256_file(part) != DLSS_SHA) err = "The download does not match NVIDIA's file (checksum): nothing was installed.";
    else if (!MoveFileExW(wide(part).c_str(), wide(dst).c_str(), MOVEFILE_REPLACE_EXISTING)) err = "nvngx_dlss.dll could not be written to the game folder.";
    if (!err.empty()) DeleteFileW(wide(part).c_str());
    g_dlss_msg = err; InterlockedExchange(&g_dlss_state, err.empty() ? 2 : 3);
    return 0;
}
void dlss_get_start() {
    if (InterlockedExchange(&g_dlss_state, 1) == 1) return;   // already downloading
    g_dlss_msg.clear();
    HANDLE h = CreateThread(nullptr, 0, dlss_thread, nullptr, 0, nullptr);
    if (h) CloseHandle(h); else { g_dlss_msg = "could not start the download"; InterlockedExchange(&g_dlss_state, 3); }
}
// installed under its own name (GET) or under another one of the same pack (added by hand: switch_to_ps4_layout_v1, #134)
bool icon_pack_installed(int i) {
    std::string d = mods_dir(); if (dir_exists(join(join(d, ICON_PACKS[i].name), "romfs"))) return true;
    bool have = false; WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(wide(join(d, "*")).c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) { do { if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && icon_pack_family(utf8(fd.cFileName).c_str()) == i) have = true; } while (!have && FindNextFileW(h, &fd)); FindClose(h); }
    return have;
}
bool icon_pack_get(int i, std::string* err) {
    ImportDir d; std::string arc = join(d.path, "pack.bin"), out = join(d.path, "x");
    if (URLDownloadToFileW(nullptr, wide(ICON_PACKS[i].url).c_str(), wide(arc).c_str(), 0, nullptr) != S_OK) {
        if (err) *err = "Download failed: check the internet connection."; return false; }
    // zip or rar: Windows' bsdtar reads both, and refuses paths that leave -C
    if (!zip_extract(arc, out, nullptr)) { if (err) *err = "The download could not be extracted."; return false; }
    return import_from(out, ICON_PACKS[i].name, true, err);
}
bool mod_remove(const std::string& name) {
    const std::string d = join(mods_dir(), name); bool ok = recycle(d) && !dir_exists(d);   // to the Recycle Bin, not deleted
    auto m = mods_list(); mods_write(m); return ok;
}

// ---------------------------------------------------------------- controllers
typedef struct { WORD b; BYTE lt, rt; SHORT lx, ly, rx, ry; } XGP;
typedef struct { DWORD pkt; XGP g; } XST;
typedef DWORD(WINAPI* XGet)(DWORD, XST*); typedef DWORD(WINAPI* XSet)(DWORD, void*);
static XGet xget, xget_ex; static XSet xset; static int x_last = -1;
// SDL3 (runtime sdl3.c), shared with the game in this process: started once here, the game's sdl_load finds it running
static volatile bool s_ok; static SdlPad* s_pad[8]; static int s_n; static DWORD s_scan;
static HANDLE s_init_th;   // SDL starts on its own thread: see pads_init
extern "C" void logf_(int lvl, const char* f, ...);   // plat.c
static DWORD WINAPI sdl_start(LPVOID) {
    DWORD t0 = GetTickCount();
    if (const char* d = getenv("SWR_TEST_SDL_DELAY_MS")) Sleep((DWORD)atoi(d));   // test: a PC where the controller search is slow
    bool ok = sdl3_pads_init() != 0;   // the same hints the game uses (sdl3.c)
    DWORD ms = GetTickCount() - t0; if (ms > 1000) logf_(1, "front end: controllers (SDL) took %lu ms to start\n", (unsigned long)ms);
    MemoryBarrier(); s_ok = ok;
    return 0;
}
// SDL_Init looks for every controller (DirectInput, HID). On some PCs that takes many seconds (22 s in one player's
// log), and it ran on the window's thread right after the Play screen appeared: Windows showed the window as
// "Not responding" until it finished (owner's second PC). It runs on its own thread now; pads show up when it is done.
void pads_init() {
    const char* xs[] = {"xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll"};
    for (int i = 0; i < 3 && !xget; i++) { HMODULE h = LoadLibraryA(xs[i]); if (h) { xget = (XGet)GetProcAddress(h, "XInputGetState"); xset = (XSet)GetProcAddress(h, "XInputSetState"); if (i < 2) xget_ex = (XGet)GetProcAddress(h, (LPCSTR)(size_t)100); } }
    if (!sdl3_load()) return;
    s_init_th = CreateThread(nullptr, 0, sdl_start, nullptr, 0, nullptr);
    if (!s_init_th) sdl_start(nullptr);
}
// waits for the SDL start before the game uses SDL (two SDL_Init at once are not safe), answering the window meanwhile
static void sdl_start_wait() {
    if (!s_init_th) return;
    for (;;) {
        DWORD r = MsgWaitForMultipleObjects(1, &s_init_th, FALSE, INFINITE, QS_ALLINPUT);
        if (r == WAIT_OBJECT_0) break;
        MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { if (m.message != WM_QUIT) { TranslateMessage(&m); DispatchMessageW(&m); } }
    }
    CloseHandle(s_init_th); s_init_th = nullptr;
}
void pads_shutdown() {
    sdl_start_wait();
    pads_rumble_off();
    // SDL stays initialised: the game (backend_win32.c sdl_load) finds it running, so it doesn't look for every
    // controller again. That search took 22 s on one player's PC (field log, issue #127), with the Play screen
    // frozen. SWR_FE_SDL_QUIT=1 = old.
    if (s_ok) { for (int i = 0; i < s_n; i++) sdl3_close(s_pad[i]); s_n = 0; if (getenv("SWR_FE_SDL_QUIT")) sdl3_pads_quit(); s_ok = false; }
}
bool pads_sdl_loaded() { return s_ok; }
static void sdl_rescan() {
    if (!s_ok) return; DWORD now = GetTickCount(); if (now - s_scan < 1000 && s_scan) return; s_scan = now; sdl3_pump(); sdl3_update();
    for (int i = 0; i < s_n;) if (!sdl3_connected(s_pad[i])) { sdl3_close(s_pad[i]); s_pad[i] = s_pad[--s_n]; } else i++;
    unsigned ids[16]; int n = sdl3_pad_ids(ids, 16);
    for (int j = 0; j < n && s_n < 8; j++) { bool have = false; for (int i = 0; i < s_n; i++) if (sdl3_id(s_pad[i]) == ids[j]) have = true;
        if (have) continue; SdlPad* g = sdl3_open(ids[j]); if (g) s_pad[s_n++] = g; }
}
std::vector<PadInfo> pads_list() {
    std::vector<PadInfo> r;
    if (s_ok) { sdl3_pump(); sdl3_update(); unsigned ids[16]; int n = sdl3_pad_ids(ids, 16);
        for (int j = 0; j < n; j++) { const char* nm = sdl3_name_id(ids[j]); r.push_back({j + 1, nm ? nm : "Controller"}); } }
    if (xget) for (DWORD i = 0; i < 4; i++) { XST s; if (xget(i, &s) == 0) r.push_back({-(int)i - 1, trf("Xbox controller (XInput %d)", (int)i + 1)}); }
    return r;
}
PadState pads_read(int api, int index) {
    PadState st; SdlPad* named = nullptr;
    if (api != 2 && s_ok) {
        sdl3_vpad_test();
        sdl_rescan(); sdl3_update();
        int first = index > 0 ? index - 1 : 0, last = index > 0 ? index : s_n;
        for (int i = first; i < last && i < s_n; i++) { SdlPad* g = s_pad[i]; unsigned long long b = 0;
            static const int map[16] = {1, 0, 3, 2, 7, 8, 9, 10, -1, -1, 6, 4, 13, 11, 14, 12};
            for (int k = 0; k < 16; k++) if (map[k] >= 0 && sdl3_button(g, map[k])) b |= 1ull << k;
            int lt = sdl3_axis(g, 4), rt = sdl3_axis(g, 5); if (lt > 8000) b |= 1 << 8; if (rt > 8000) b |= 1 << 9;
            if (sdl3_button(g, 5)) b |= 1ull << 30;
            unsigned pd = sdl3_paddles(g);
            if (b || pd || !st.phys) { st.phys |= b; st.paddles |= pd; st.lx = sdl3_axis(g, 0); st.ly = -sdl3_axis(g, 1); st.rx = sdl3_axis(g, 2); st.ry = -sdl3_axis(g, 3); st.lt = lt; st.rt = rt; st.sdl = true; }
            st.paddles_present |= sdl3_paddles_present(g);
            if (sdl3_has_gyro(g)) st.gyro = true;
        }
        if (s_n) { int i = index > 0 ? index - 1 : 0; if (i < s_n) named = s_pad[i]; }
    }
    if (api != 1 && xget) {
        for (DWORD i = 0; i < 4; i++) { XST s; if ((xget_ex ? xget_ex : xget)(i, &s)) continue; WORD x = s.g.b; unsigned long long b = 0;
            static const WORD m[16] = {0x2000, 0x1000, 0x8000, 0x4000, 0x40, 0x80, 0x100, 0x200, 0, 0, 0x10, 0x20, 4, 1, 8, 2};
            for (int k = 0; k < 16; k++) if (m[k] && (x & m[k])) b |= 1ull << k;
            if (s.g.lt > 125) b |= 1 << 8; if (s.g.rt > 125) b |= 1 << 9; if (x & 0x400) b |= 1ull << 30;
            st.phys |= b; if (!st.lx && !st.ly) { st.lx = s.g.lx; st.ly = s.g.ly; st.rx = s.g.rx; st.ry = s.g.ry; st.lt = s.g.lt * 128; st.rt = s.g.rt * 128; }
            if (st.name.empty()) st.name = "Xbox controller"; x_last = (int)i; break; }
    }
    if (st.sdl && named) { const char* nm = sdl3_name(named); st.name = nm ? nm : "Controller"; }
    auto dz = [](int& v) { if (v > -7000 && v < 7000) v = 0; }; dz(st.lx); dz(st.ly); dz(st.rx); dz(st.ry);
    return st;
}
void pads_rumble(int pct) {
    unsigned short v = (unsigned short)(65535 * std::min(1.0, std::max(0.0, pct / 100.0 * 0.5)));
    if (s_ok) for (int i = 0; i < s_n; i++) sdl3_rumble(s_pad[i], v, v, 250);
    if (xset) for (DWORD i = 0; i < 4; i++) { WORD m[2] = {v, v}; xset(i, m); }
}
void pads_rumble_off() { if (xset) for (DWORD i = 0; i < 4; i++) { WORD m[2] = {0, 0}; xset(i, m); } if (s_ok) for (int i = 0; i < s_n; i++) sdl3_rumble(s_pad[i], 0, 0, 0); }

// ---------------------------------------------------------------- hardware
// one graphics adapter: keeps it in h if it ranks above what was seen so far (the best card of the PC is what plays)
static void consider_gpu(Hardware& h, int& best, const std::string& n, int vram) {
    std::string u = n; for (auto& c : u) c = (char)toupper((unsigned char)c);
    auto has = [&](const char* s) { return u.find(s) != std::string::npos; };
    // integrated graphics (Intel UHD / Iris / Arc in a CPU, AMD Radeon 780M and other APUs) share system memory
    bool igpu = vram < 1024 || has("780M") || has("760M") || has("680M") || has("890M") || has("880M") || has("RADEON(TM) GRAPHICS") || (has("VEGA") && !has("RX VEGA"));
    int rank = igpu ? 1
             : (has("RX 64") || has("RX 65")) ? 2   // entry-level RDNA2 cards
             : (has("RTX 50") || has("RTX 40") || has("RTX 30") || has("RX 9") || has("RX 7") || has("RX 6")) ? 3
             : (has("RTX 20") || has("GTX 16") || has("GTX 10") || has("RX 5") || has("ARC")) ? 2
             : (has("NVIDIA") || has("RADEON RX")) ? 2 : 1;
    if (rank > best) { best = rank; h.gpu = n; h.tier = rank == 3 ? "high" : rank == 2 ? "mid" : "low"; h.rtx = has("RTX") && has("NVIDIA"); h.vram_mb = vram; h.integrated = igpu; }
}
Hardware detect_hardware() {
    Hardware h; int best = -1;
    const char* fake = getenv("SWR_FE_TEST") ? getenv("SWR_FE_FAKE_HW") : nullptr;   // tests: "gpu name|w|h|hz|cores|vram MB|ram GB"
    if (fake) {
        std::string s = fake; std::vector<std::string> v; size_t p = 0; for (;;) { size_t e = s.find('|', p); v.push_back(s.substr(p, e == std::string::npos ? std::string::npos : e - p)); if (e == std::string::npos) break; p = e + 1; }
        if (v.size() == 7) { h.w = atoi(v[1].c_str()); h.h = atoi(v[2].c_str()); h.hz = atoi(v[3].c_str()); h.cores = atoi(v[4].c_str()); consider_gpu(h, best, v[0], atoi(v[5].c_str())); h.ram_gb = atoi(v[6].c_str()); return h; }
    }
    h.cores = (int)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    DEVMODEW dm = {}; dm.dmSize = sizeof dm;
    if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm)) { h.w = (int)dm.dmPelsWidth; h.h = (int)dm.dmPelsHeight; h.hz = (int)dm.dmDisplayFrequency; }
    IDXGIFactory1* f = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&f))) {
        IDXGIAdapter1* a; for (UINT i = 0; f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; i++) {
            DXGI_ADAPTER_DESC1 d; a->GetDesc1(&d); a->Release(); if (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
            std::string n = utf8(d.Description); consider_gpu(h, best, n, (int)(d.DedicatedVideoMemory >> 20));
            if ((" + " + h.gpus + " + ").find(" + " + n + " + ") == std::string::npos) h.gpus += (h.gpus.empty() ? "" : " + ") + n;
        }
        f->Release();
    }
    if (h.gpu.empty()) { h.gpu = "unknown graphics card"; h.tier = "low"; }
    MEMORYSTATUSEX ms = {sizeof ms}; if (GlobalMemoryStatusEx(&ms)) h.ram_gb = (int)((ms.ullTotalPhys + (1ull << 30) - 1) >> 30);   // Windows reports a little less than is fitted: round up
    return h;
}

// Ray-traced AO: can the graphics card Native Vulkan picks (discrete, else integrated; Vulkan 1.3) run ray queries
// (VK_KHR_ray_query + VK_KHR_acceleration_structure)? Asked once on its own thread: making a Vulkan instance can take
// a moment (driver, overlays). -1 = not known yet, 0 = no, 1 = yes.
static volatile LONG g_rtq = -1;
static DWORD WINAPI rtq_thread(void*) {
    LONG ok = 0;
    HMODULE vk = LoadLibraryA("vulkan-1.dll");
    PFN_vkGetInstanceProcAddr gipa = vk ? (PFN_vkGetInstanceProcAddr)(void*)GetProcAddress(vk, "vkGetInstanceProcAddr") : nullptr;
    PFN_vkCreateInstance create = gipa ? (PFN_vkCreateInstance)gipa(nullptr, "vkCreateInstance") : nullptr;
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO}; app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ci = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ci.pApplicationInfo = &app;
    VkInstance inst = VK_NULL_HANDLE;
    if (create && create(&ci, nullptr, &inst) == VK_SUCCESS) {
        auto enumd = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
        auto props = (PFN_vkGetPhysicalDeviceProperties)gipa(inst, "vkGetPhysicalDeviceProperties");
        auto exts = (PFN_vkEnumerateDeviceExtensionProperties)gipa(inst, "vkEnumerateDeviceExtensionProperties");
        auto destroy = (PFN_vkDestroyInstance)gipa(inst, "vkDestroyInstance");
        uint32_t n = 0;
        if (enumd && props && exts && enumd(inst, &n, nullptr) == VK_SUCCESS && n) {
            std::vector<VkPhysicalDevice> pd(n);
            enumd(inst, &n, pd.data());
            int best = 0; VkPhysicalDevice pick = VK_NULL_HANDLE;
            for (uint32_t i = 0; i < n; i++) {
                VkPhysicalDeviceProperties p; props(pd[i], &p);
                int r = p.apiVersion < VK_API_VERSION_1_3 ? 0 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3
                      : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : 1;
                if (r > best) { best = r; pick = pd[i]; }
            }
            uint32_t m = 0;
            if (pick && exts(pick, nullptr, &m, nullptr) == VK_SUCCESS && m) {
                std::vector<VkExtensionProperties> e(m);
                exts(pick, nullptr, &m, e.data());
                int got = 0;
                for (auto& x : e) got |= (!strcmp(x.extensionName, VK_KHR_RAY_QUERY_EXTENSION_NAME) ? 1 : 0)
                                       | (!strcmp(x.extensionName, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) ? 2 : 0);
                ok = got == 3;
            }
        }
        if (destroy) destroy(inst, nullptr);
    }
    InterlockedExchange(&g_rtq, ok);
    return 0;
}
int vk_ray_queries() {
    static LONG started;
    if (!InterlockedExchange(&started, 1)) {
        HANDLE t = CreateThread(nullptr, 0, rtq_thread, nullptr, 0, nullptr);
        if (t) CloseHandle(t); else InterlockedExchange(&g_rtq, 0);
    }
    return (int)g_rtq;
}

// ---------------------------------------------------------------- the system's language (first start)
std::string system_locale() {   // the display language, not the region's date and number formats
    typedef BOOL (WINAPI *Langs)(DWORD, PULONG, PZZWSTR, PULONG);
    Langs f = (Langs)(void*)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetUserPreferredUILanguages");
    ULONG n = 0, len = 0; std::vector<wchar_t> b;
    if (f && f(MUI_LANGUAGE_NAME, &n, nullptr, &len) && len) { b.resize(len + 1); if (f(MUI_LANGUAGE_NAME, &n, b.data(), &len) && n && b[0]) return utf8(b.data()); }
    wchar_t w[LOCALE_NAME_MAX_LENGTH]; return GetUserDefaultLocaleName(w, LOCALE_NAME_MAX_LENGTH) > 1 ? utf8(w) : std::string();
}

// ---------------------------------------------------------------- restoring a save backup
static bool save_write(const std::string& p, const std::string& s) {
    FILE* f = _wfopen(lp(p).c_str(), L"wb"); if (!f) return false;
    bool ok = fwrite(s.data(), 1, s.size(), f) == s.size() && fflush(f) == 0 && _commit(_fileno(f)) == 0; return fclose(f) == 0 && ok;
}
static bool save_move(const std::string& from, const std::string& to) {   // a virus scanner can hold a new folder for a moment
    for (int k = 0; k < 15; k++) { if (MoveFileExW(lp(from).c_str(), lp(to).c_str(), 0)) return true; Sleep(100); }
    return false;
}
static std::string save_real_dir(const std::string& p) {   // a junction or link: the folder it points to
    DWORD a = GetFileAttributesW(lp(p).c_str()); if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_REPARSE_POINT)) return p;
    HANDLE h = CreateFileW(lp(p).c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr); if (h == INVALID_HANDLE_VALUE) return p;
    std::vector<wchar_t> b(32768); DWORD n = GetFinalPathNameByHandleW(h, b.data(), (DWORD)b.size(), 0); CloseHandle(h);
    std::string r = n && n < b.size() ? utf8(std::wstring(b.data(), n)) : ""; return r.size() > 6 && r.compare(0, 4, "\\\\?\\") == 0 && r[5] == ':' ? r.substr(4) : p;   // without the long-path prefix
}
static std::vector<std::string> folders_in(const std::string& p) {
    std::vector<std::string> v; WIN32_FIND_DATAW d; HANDLE h = FindFirstFileW(lp(join(p, "*")).c_str(), &d); if (h == INVALID_HANDLE_VALUE) return v;
    do if ((d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) v.push_back(utf8(d.cFileName)); while (FindNextFileW(h, &d));
    FindClose(h); return v;
}
static std::string backup_time(const std::string& p) {
    WIN32_FILE_ATTRIBUTE_DATA d; FILETIME l; SYSTEMTIME t; if (!GetFileAttributesExW(lp(p).c_str(), GetFileExInfoStandard, &d) || !FileTimeToLocalFileTime(&d.ftLastWriteTime, &l) || !FileTimeToSystemTime(&l, &t)) return "";
    char b[32]; snprintf(b, sizeof b, "%04d%02d%02d-%02d%02d%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond); return b;
}

} // namespace fe
#include "fe_saves.inc"
#include "fe_amdtest.inc"
