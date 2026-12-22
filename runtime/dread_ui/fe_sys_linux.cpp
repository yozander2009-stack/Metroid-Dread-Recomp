// Front end, Linux side of fe.h (fe_sys.cpp is the Windows one): files, the setup process, save backups, mods,
// controllers (SDL3, loaded at run time like the game does) and hardware detection. Folder pickers are zenity or
// kdialog, "open" is xdg-open. Updates, the Steam shortcut and moving an older installation over are Windows-only.
#include "fe.h"
#include "fe_sys.h"
#include "../sdl3.h"
#include <cstdio>
#include <cstring>
#include <strings.h>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <cerrno>
#include <algorithm>
#include <thread>
#include <mutex>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <dlfcn.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <sys/resource.h>

extern char** environ;

#include "../randovania_patch.h"

namespace fe {

Paths P;

// ---------------------------------------------------------------- strings / files
std::string utf8(const std::wstring& w) { std::string s; for (wchar_t c : w) s += c < 0x80 ? (char)c : '?'; return s; }
std::wstring wide(const std::string& s) { return std::wstring(s.begin(), s.end()); }
std::string join(const std::string& a, const std::string& b) {
    if (a.empty()) return b; std::string r = a.back() == '/' ? a + b : a + "/" + b;
    for (auto& c : r) if (c == '\\') c = '/';   // the shared screens write Windows separators in a few places
    return r;
}
bool file_exists(const std::string& p) { struct stat st; return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode); }
bool dir_exists(const std::string& p) { struct stat st; return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode); }
long long file_size(const std::string& p) { struct stat st; return stat(p.c_str(), &st) == 0 ? (long long)st.st_size : -1; }
bool make_dirs(const std::string& p) {
    if (p.empty() || dir_exists(p)) return true;
    size_t s = p.find_last_of('/'); if (s != std::string::npos && s > 0) make_dirs(p.substr(0, s));
    return mkdir(p.c_str(), 0755) == 0 || errno == EEXIST;
}
std::string read_text(const std::string& p) {
    FILE* f = fopen(p.c_str(), "rb"); if (!f) return {};
    std::string s; char b[65536]; size_t n; while ((n = fread(b, 1, sizeof b, f)) > 0) s.append(b, n); fclose(f); return s;
}
bool write_text(const std::string& p, const std::string& s) {
    std::string tmp = p + ".tmp"; FILE* f = fopen(tmp.c_str(), "wb"); if (!f) return false;
    bool ok = fwrite(s.data(), 1, s.size(), f) == s.size(); ok = fclose(f) == 0 && ok;
    if (!ok) { unlink(tmp.c_str()); return false; }
    return rename(tmp.c_str(), p.c_str()) == 0;
}
std::string now_stamp() { time_t t = time(nullptr); tm l; localtime_r(&t, &l); char b[32]; strftime(b, sizeof b, "%Y%m%d-%H%M%S", &l); return b; }

static std::string data_home() {
    const char* x = getenv("XDG_DATA_HOME"); if (x && *x) return x;
    const char* h = getenv("HOME"); return std::string(h ? h : ".") + "/.local/share";
}
void Paths::init(const char* dir, const char* name) {
    exename = name;
    // absolute: setup runs in the recompiler's folder, and gets this folder as its --out
    char b[4096]; const char* d = dir && *dir ? dir : ".";
    exedir = realpath(d, b) ? b : d;
    // each kind of file where it always was, unless a flag or variable moved it (main.c paths.inc)
    auto kind = [&](int k, const std::string& def) { return path_set(k) ? std::string(path_dir(k)) : def; };
    game = kind(0, exedir);
    exe = join(exedir, exename); ini = join(kind(2, exedir), exename + ".ini"); data = join(game, exename + "_data");
    code = join(game, exename + "_code.so"); build = join(game, exename + "_build");
    // the recompiler (Python scripts, patches, GCC): the AppImage passes its own copy, a build from source has it next to the game
    const char* r = getenv("SWR_RECOMPILER"); recompiler = r && *r ? r : join(exedir, "recompiler");
    setup_ok = join(data, "setup.ok");
    appdata = join(data_home(), "MetroidDreadRecomp");
    saves = kind(1, join(data, "save")); cache = kind(3, exedir); logs = kind(4, exedir);
    cheats = path_set(2) ? join(path_dir(2), "cheats") : join(data, "cheats");
    captures = path_set(4) ? join(logs, "captures") : join(exedir, "captures");
}

// ---------------------------------------------------------------- INI (the same line-preserving editor as fe_sys.cpp)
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
    path = p; lines.clear(); std::string s = read_text(p); if (s.empty() && !file_exists(p)) return false;
    size_t i = 0; while (i <= s.size()) { size_t e = s.find('\n', i); if (e == std::string::npos) e = s.size();
        std::string l = s.substr(i, e - i); if (!l.empty() && l.back() == '\r') l.pop_back(); if (!(e == s.size() && l.empty())) lines.push_back(l); i = e + 1; }
    return true;
}
bool IniFile::save() const { std::string s; for (auto& l : lines) { s += l; s += "\n"; } return write_text(path, s); }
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

// ---------------------------------------------------------------- processes
static bool on_path(const char* tool) {
    const char* p = getenv("PATH"); if (!p) return false; std::string s = p; size_t i = 0;
    while (i <= s.size()) { size_t e = s.find(':', i); if (e == std::string::npos) e = s.size();
        std::string c = s.substr(i, e - i) + "/" + tool; if (access(c.c_str(), X_OK) == 0) return true; i = e + 1; }
    return false;
}
// runs argv, waits, returns its stdout (trailing newline removed); *code gets the exit status
static std::string run_capture(const std::vector<std::string>& argv, int* code) {
    int fd[2]; if (pipe(fd)) { if (code) *code = -1; return {}; }
    pid_t pid = fork();
    if (pid == 0) {
        dup2(fd[1], 1); close(fd[0]); close(fd[1]);
        std::vector<char*> a; for (auto& s : argv) a.push_back((char*)s.c_str()); a.push_back(nullptr);
        execvp(a[0], a.data()); _exit(127);
    }
    close(fd[1]); std::string out; char b[4096]; ssize_t n;
    while ((n = read(fd[0], b, sizeof b)) > 0) out.append(b, (size_t)n);
    close(fd[0]); int st = 0; if (pid > 0) waitpid(pid, &st, 0);
    if (code) *code = pid > 0 && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return out;
}
// starts argv and forgets it (a viewer, the browser): double fork, so nothing is left to reap
static void run_detached(const std::vector<std::string>& argv) {
    pid_t pid = fork();
    if (pid == 0) {
        if (fork() == 0) {
            setsid(); int nul = open("/dev/null", O_RDWR); if (nul >= 0) { dup2(nul, 0); dup2(nul, 1); dup2(nul, 2); }
            std::vector<char*> a; for (auto& s : argv) a.push_back((char*)s.c_str()); a.push_back(nullptr);
            execvp(a[0], a.data()); _exit(127);
        }
        _exit(0);
    }
    if (pid > 0) waitpid(pid, nullptr, 0);
}

// ---------------------------------------------------------------- dialogs / shell
static std::string pick(const char* title, bool folder, const char* pattern) {
    int code = 0; std::string r;
    if (on_path("zenity")) {
        std::vector<std::string> a = {"zenity", "--file-selection", std::string("--title=") + title};
        if (folder) a.push_back("--directory"); else if (pattern) a.push_back(std::string("--file-filter=") + pattern);
        r = run_capture(a, &code);
    } else if (on_path("kdialog")) {
        std::vector<std::string> a = {"kdialog", "--title", title};
        if (folder) { a.push_back("--getexistingdirectory"); a.push_back(getenv("HOME") ? getenv("HOME") : "/"); }
        else { a.push_back("--getopenfilename"); a.push_back(getenv("HOME") ? getenv("HOME") : "/"); if (pattern) a.push_back(pattern); }
        r = run_capture(a, &code);
    } else {
        fprintf(stderr, "front end: no file chooser (install zenity or kdialog)\n");
        return {};
    }
    return code == 0 ? r : std::string();
}
std::string pick_folder(void*, const char* title) { return pick(title, true, nullptr); }
std::string pick_file(void*, const char* title, const wchar_t*, const wchar_t* fspec) { std::string p = utf8(fspec ? fspec : L""); return pick(title, false, p.empty() ? nullptr : p.c_str()); }
void open_in_explorer(const std::string& p) { run_detached({"xdg-open", p}); }
void open_in_notepad(const std::string& p) { run_detached({"xdg-open", p}); }

template <class F> static void walk(const std::string& root, const std::string& rel, F&& f) {
    DIR* d = opendir(join(root, rel).c_str()); if (!d) return;
    while (dirent* e = readdir(d)) {
        std::string n = e->d_name; if (n == "." || n == "..") continue;
        std::string r = rel.empty() ? n : rel + "/" + n;
        struct stat st; if (lstat(join(root, r).c_str(), &st)) continue;
        if (S_ISLNK(st.st_mode)) continue;   // never follow links
        if (S_ISDIR(st.st_mode)) { f(r, true, 0LL); walk(root, r, f); }
        else if (S_ISREG(st.st_mode)) f(r, false, (long long)st.st_size);
    }
    closedir(d);
}
static bool remove_tree(const std::string& p) {
    struct stat st; if (lstat(p.c_str(), &st)) return errno == ENOENT;
    if (S_ISDIR(st.st_mode)) {
        std::vector<std::string> kids; DIR* d = opendir(p.c_str());
        if (d) { while (dirent* e = readdir(d)) { std::string n = e->d_name; if (n != "." && n != "..") kids.push_back(join(p, n)); } closedir(d); }
        for (auto& k : kids) remove_tree(k);
        return rmdir(p.c_str()) == 0;
    }
    return unlink(p.c_str()) == 0;
}
bool recycle(const std::string& p) {
    int code = -1; if (on_path("gio")) run_capture({"gio", "trash", "--", p}, &code);   // to the desktop's trash when there is one
    return code == 0 || remove_tree(p);
}
long long dir_size(const std::string& p, int* files) {
    long long t = 0; int n = 0; walk(p, "", [&](const std::string&, bool dir, long long sz) { if (!dir) { t += sz; n++; } });
    if (files) *files = n; return t;
}
static bool copy_file(const std::string& s, const std::string& d) {
    FILE* in = fopen(s.c_str(), "rb"); if (!in) return false;
    std::string tmp = d + ".part"; FILE* out = fopen(tmp.c_str(), "wb"); if (!out) { fclose(in); return false; }
    char b[1 << 16]; size_t n; bool ok = true;
    while ((n = fread(b, 1, sizeof b, in)) > 0) if (fwrite(b, 1, n, out) != n) { ok = false; break; }
    fclose(in); ok = fclose(out) == 0 && ok;
    if (!ok) { unlink(tmp.c_str()); return false; }
    return rename(tmp.c_str(), d.c_str()) == 0;
}
bool copy_tree(const std::string& src, const std::string& dst, std::string* err, bool overwrite) {
    if (!make_dirs(dst)) { if (err) *err = "cannot create " + dst; return false; }
    bool ok = true;
    walk(src, "", [&](const std::string& r, bool dir, long long) {
        if (!ok) return; std::string d = join(dst, r);
        if (dir) { if (!make_dirs(d)) { ok = false; if (err) *err = "cannot create " + d; } return; }
        if (!overwrite && file_exists(d)) return;
        if (!copy_file(join(src, r), d)) { ok = false; if (err) *err = "cannot copy " + r; }
    });
    return ok;
}
bool trees_equal(const std::string& a, const std::string& b) {
    bool eq = true;
    walk(a, "", [&](const std::string& r, bool dir, long long) {
        if (!eq || dir) return;
        if (!file_exists(join(b, r)) || read_text(join(a, r)) != read_text(join(b, r))) eq = false; });
    return eq;
}

// ---------------------------------------------------------------- installed game
GameCheck check_installed() {
    GameCheck g;
    g.code_ok = file_exists(P.code) && file_size(P.code) > 50 * 1024 * 1024;
    g.exefs_ok = file_exists(join(P.data, "exefs/main")) && file_exists(join(P.data, "exefs/main.npdm"));
    g.romfs_ok = dir_exists(join(P.data, "romfs/system")) && dir_exists(join(P.data, "romfs/packs"));
    g.data_ok = g.exefs_ok && g.romfs_ok;
    g.setup_ok = file_exists(P.setup_ok);
    if (!g.code_ok) g.summary = "The game has not been compiled yet.";
    else if (!g.data_ok) g.summary = "Game data is missing.";
    else g.summary = "Ready.";
    return g;
}

// ---------------------------------------------------------------- setup process: dread_setup.py, read line by line
static std::mutex g_mx;
void setup_lock() { g_mx.lock(); }
void setup_unlock() { g_mx.unlock(); }
// the bundled Python (python-build-standalone in the AppImage), else the system's
std::string recompiler_python() { std::string p = join(P.recompiler, "python/bin/python3"); return file_exists(p) ? p : "python3"; }

static void reader(SetupJob* jp, int rd, pid_t pid) {
    SetupJob& j = *jp; std::string buf; char b[4096]; ssize_t n;
    FILE* lf = fopen(join(P.logs, "setup.log").c_str(), "ab");
    while ((n = read(rd, b, sizeof b)) > 0) {
        buf.append(b, (size_t)n); size_t e;
        while ((e = buf.find('\n')) != std::string::npos) {
            std::string l = buf.substr(0, e); buf.erase(0, e + 1); if (!l.empty() && l.back() == '\r') l.pop_back();
            if (lf) { fwrite(l.data(), 1, l.size(), lf); fputc('\n', lf); fflush(lf); }
            setup_lock();
            if (l.rfind("@@P ", 0) == 0) {   // @@P <percent> <stage>|<message>
                float pc = (float)atof(l.c_str() + 4); size_t s = l.find(' ', 4), bar = l.find('|');
                j.pct = pc; if (s != std::string::npos) { j.stage = l.substr(s + 1, bar == std::string::npos ? std::string::npos : bar - s - 1); if (bar != std::string::npos) j.message = l.substr(bar + 1); }
            } else if (l.rfind("@@E ", 0) == 0) { j.error = l.substr(4); j.failed = true; }
            else if (l == "@@D") { j.done = true; }
            else { j.log.push_back(l); if (j.log.size() > 5000) j.log.erase(j.log.begin(), j.log.begin() + 1000); }
            setup_unlock();
        }
    }
    close(rd);
    int st = 0; waitpid(pid, &st, 0); int code = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0);
    setup_lock();
    if (!j.done && !j.failed) { j.failed = true; if (j.error.empty()) j.error = j.cancelled ? "Cancelled." : "The recompiler stopped unexpectedly (exit code " + std::to_string(code) + ")."; }
    if (code != 0 && !j.cancelled && j.error.empty()) j.error = "The compiler stopped with an error (see the log).";
    j.running = false; j.proc = nullptr;
    setup_unlock();
    if (lf) fclose(lf);
}

// runs a recompiler script with its output read as setup's (@@P / @@E / @@D lines, all into setup.log)
static bool job_start(SetupJob& j, const std::vector<std::string>& argv, const char* what) {
    int fd[2]; if (pipe(fd)) return false;
    j.log.clear(); j.error.clear(); j.pct = 0; j.done = j.failed = j.cancelled = false; j.running = true; j.stage = "Starting"; j.message = "";
    { FILE* f = fopen(join(P.logs, "setup.log").c_str(), "ab"); if (f) { fprintf(f, "\n===== %s %s =====\n", what, now_stamp().c_str()); fclose(f); } }
    pid_t pid = fork();
    if (pid == 0) {
        // its own process group, so cancel ends python and every gcc it started; below normal priority, as on Windows
        setpgid(0, 0); setpriority(PRIO_PROCESS, 0, 5);
        int nul = open("/dev/null", O_RDONLY); if (nul >= 0) dup2(nul, 0);
        dup2(fd[1], 1); dup2(fd[1], 2); close(fd[0]); close(fd[1]);
        if (chdir(P.recompiler.c_str())) {}
        std::vector<char*> a; for (auto& s : argv) a.push_back((char*)s.c_str()); a.push_back(nullptr);
        execvp(a[0], a.data()); fprintf(stderr, "@@E Could not start %s: %s\n", a[0], strerror(errno)); _exit(127);
    }
    close(fd[1]);
    if (pid < 0) { close(fd[0]); j.running = false; j.failed = true; j.error = "Could not start the recompiler."; return false; }
    setpgid(pid, pid);
    j.proc = (void*)(intptr_t)pid;
    std::thread(reader, &j, fd[0], pid).detach();
    return true;
}
bool setup_start(SetupJob& j) {
    std::string py = recompiler_python(), script = join(P.recompiler, "dread_setup.py");
    if (!file_exists(script)) script = join(P.recompiler, "dread/dread_setup.py");   // SWR_RECOMPILER pointing at the repository
    if (!file_exists(script)) { j.failed = true; j.error = "The recompiler is missing: expected " + script + "."; return false; }
    if (py == "python3" && !on_path("python3")) { j.failed = true; j.error = "Python 3 was not found: install python3, or use the AppImage (it brings its own)."; return false; }
    make_dirs(P.game);   // a game folder set by --game-dir may not exist yet
    std::vector<std::string> argv = {py, "-I", "-u", script, "--out", P.game, "--name", P.exename, "--base", j.base};
    if (!j.update.empty()) { argv.push_back("--update"); argv.push_back(j.update); }
    return job_start(j, argv, "setup");
}

// ---------------------------------------------------------------- moving the game folder (AppImage, issues #137 #142)
// linux/move_install.py, next to the recompiler in the AppImage (AppRun: SWR_MOVER)
static std::string mover() { const char* m = getenv("SWR_MOVER"); return m && *m ? m : join(P.recompiler, "../move_install.py"); }
static std::string folder_conf() {   // read by AppRun
    const char* x = getenv("XDG_CONFIG_HOME"); const char* h = getenv("HOME");
    return join(join(x && *x ? std::string(x) : std::string(h ? h : ".") + "/.config", "MetroidDreadRecomp"), "game-folder");
}
static std::string real(const std::string& p) { char b[4096]; return realpath(p.c_str(), b) ? std::string(b) : p; }
// what stays where it is: the save backups (always in ~/.local/share/MetroidDreadRecomp, the default game folder) and
// the AppImage, if it was put in the game folder
static std::vector<std::string> move_extras() {
    std::vector<std::string> a;
    if (real(P.exedir) == real(P.appdata)) { a.push_back("--keep"); a.push_back("save-backups"); }
    const char* ai = getenv("APPIMAGE"); if (ai && *ai) { a.push_back("--skip"); a.push_back(ai); }
    return a;
}
bool install_move_available() {
    const char* ai = getenv("APPIMAGE"); const char* from = getenv("METROID_DREAD_HOME_FROM");
    if (!ai || !*ai || !from || !strcmp(from, "env") || !file_exists(mover())) return false;
    for (int k = 0; k < 6; k++) if (path_set(k)) return false;
    return true;
}
long long free_bytes(const std::string& dir) { struct statvfs v; return statvfs(dir.c_str(), &v) == 0 ? (long long)v.f_bavail * (long long)v.f_frsize : -1; }
static std::string line_after(const std::string& out, const char* tag) {
    size_t i = out.find(tag); if (i == std::string::npos) return {};
    i += strlen(tag); size_t e = out.find('\n', i); return out.substr(i, e == std::string::npos ? std::string::npos : e - i);
}
MoveCheck install_move_check(const std::string& picked) {
    MoveCheck c; int code = 0;
    std::vector<std::string> argv = {recompiler_python(), "-I", "-u", mover(), "check", P.exedir, picked};
    for (auto& x : move_extras()) argv.push_back(x);
    std::string out = run_capture(argv, &code), l = line_after(out, "@@I ");
    char mode[16] = {0}; long long b = 0, f = 0; int n = 0;
    if (!l.empty() && sscanf(l.c_str(), "%15s %lld %lld %n", mode, &b, &f, &n) >= 3 && n > 0) { c.mode = mode; c.bytes = b; c.free = f; c.dest = l.substr((size_t)n); }
    if (c.mode.empty()) { c.error = line_after(out, "@@E "); if (c.error.empty()) c.error = "The folder could not be checked (exit code " + std::to_string(code) + ")."; }
    { FILE* lf = fopen(join(P.logs, "setup.log").c_str(), "ab"); if (lf) { fprintf(lf, "\n===== move check %s =====\n%s -> %s\n%s\n", now_stamp().c_str(), P.exedir.c_str(), picked.c_str(), out.c_str()); fclose(lf); } }
    return c;
}
bool install_move_start(SetupJob& j, const std::string& dest) {
    std::vector<std::string> argv = {recompiler_python(), "-I", "-u", mover(), "move", P.exedir, dest, folder_conf()};
    for (auto& x : move_extras()) argv.push_back(x);
    return job_start(j, argv, "move");
}
bool install_use(const std::string& dest, std::string* err) {
    int code = 0; std::string out = run_capture({recompiler_python(), "-I", "-u", mover(), "use", dest, folder_conf()}, &code);
    if (code == 0 && out.find("@@D") != std::string::npos) return true;
    if (err) { *err = line_after(out, "@@E "); if (err->empty()) *err = "That folder could not be used."; }
    return false;
}
void setup_cancel(SetupJob& j) { setup_lock(); if (j.running && j.proc) { j.cancelled = true; kill(-(pid_t)(intptr_t)j.proc, SIGKILL); } setup_unlock(); }

// ---------------------------------------------------------------- moving an older installation over: Windows-only (the Python launcher)
OldInstall describe_old(const std::string& exe) { OldInstall o; o.exe = exe; return o; }
std::vector<OldInstall> find_old_installs() { return {}; }
MigrateResult migrate(const OldInstall&, bool, bool, bool, bool) { return {}; }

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
    int code = -1; run_capture({recompiler_python(), "-I", "-m", "zipfile", "-e", zip, dir}, &code);   // refuses names that leave dir
    if (code != 0 && err) *err = "The zip could not be extracted.";
    return code == 0;
}
void open_url(const std::string& url) { if (url.rfind("https://", 0) == 0) run_detached({"xdg-open", url}); }
bool ask_yes_no(const std::string& title, const std::string& text) {   // zenity or kdialog, as the file pickers; neither: not asked = No
    int code = -1;
    if (on_path("zenity")) run_capture({"zenity", "--question", "--default-cancel", "--title=" + title, "--text=" + text, "--no-markup"}, &code);
    else if (on_path("kdialog")) run_capture({"kdialog", "--title", title, "--warningyesno", text}, &code);
    else fprintf(stderr, "front end: no dialog to ask \"%s\" (install zenity or kdialog)\n", title.c_str());
    return code == 0;
}
std::string backups_dir() { return join(P.appdata, "save-backups"); }
bool backup_saves(std::string* out, std::string* err) {
    std::string src = P.saves;
    if (!dir_exists(src)) { if (err) *err = "No saves yet."; return false; }
    std::vector<ZipEntry> es; long long before = dir_size(src); std::string bad;   // bad: a file that could not be read whole (locked, disk error)
    walk(src, "", [&](const std::string& r, bool dir, long long) { if (dir || !bad.empty()) return; ZipEntry e; e.name = "save/" + r; e.data = read_text(join(src, r));
        if ((long long)e.data.size() != file_size(join(src, r))) { bad = r; return; } es.push_back(e); });
    if (!bad.empty()) { if (err) *err = "Could not read " + bad + ". Close the game and try again."; return false; }
    if (es.empty()) { if (err) *err = "The save folder is empty."; return false; }
    if (dir_size(src) != before) { if (err) *err = "Saves changed during the backup. Close the game and try again."; return false; }
    std::string z = stored_zip(es);
    make_dirs(backups_dir());
    std::string path = join(backups_dir(), "Metroid-Dread-saves-" + now_stamp() + ".zip");
    for (int k = 2; file_exists(path); k++) path = join(backups_dir(), "Metroid-Dread-saves-" + now_stamp() + "-" + std::to_string(k) + ".zip");   // never over another backup
    if (!write_text(path, z)) { if (err) *err = "Could not write " + path; return false; }
    std::string back = read_text(path);   // verify: same bytes, every entry's CRC still matches
    if (back != z) { if (err) *err = "Backup verification failed."; unlink(path.c_str()); return false; }
    for (auto& e : es) if (crc32(back.substr(e.off + 30 + e.name.size(), e.data.size())) != e.crc) { if (err) *err = "Backup verification failed."; return false; }
    if (out) *out = path; return true;
}

// ---------------------------------------------------------------- problem reports
std::string cpu_name() {
    std::string s = read_text("/proc/cpuinfo"); size_t p = s.find("model name");
    if (p == std::string::npos) return "";
    p = s.find(':', p); if (p == std::string::npos) return "";
    std::string n = s.substr(p + 1, s.find('\n', p) - p - 1);
    while (!n.empty() && n[0] == ' ') n.erase(0, 1); while (!n.empty() && n.back() == ' ') n.pop_back(); return n;
}
std::string reports_dir() { return join(P.logs, "reports"); }
bool make_report(const std::string& info, std::string* out, std::string* err) {
    std::vector<ZipEntry> es; ZipEntry i; i.name = "system.txt"; i.data = info; es.push_back(i);
    const std::string n = P.exename;
    const std::string files[] = {n + ".log", n + ".previous.log", n + ".crash.log", "performance.txt", "threads.txt", "setup.log", n + ".ini"};
    for (auto& f : files) { std::string p = f == n + ".ini" ? P.ini : join(P.logs, f); if (!file_exists(p)) continue; ZipEntry e; e.name = f; e.data = read_text(p);
        if (f == n + ".crash.log" && e.data == es.back().data) continue;   // the last run is the one that crashed: already in as .previous.log
        es.push_back(e); }
    if (es.size() < 2) { if (err) *err = "There are no logs yet. Start the game once, then try again."; return false; }
    make_dirs(reports_dir());
    std::string path = join(reports_dir(), "Metroid-Dread-report-" + now_stamp() + ".zip");
    if (!write_text(path, stored_zip(es))) { if (err) *err = "Could not write " + path; return false; }
    if (out) *out = path; return true;
}

// ---------------------------------------------------------------- mods
std::string mods_dir() { return join(P.data, "mods"); }
void randovania_adopt(const std::string& mod);  // fe_randovania.inc
std::vector<Mod> mods_list() {
    std::vector<Mod> out; std::string d = mods_dir(); if (!dir_exists(d)) return out;
    std::vector<std::string> present;
    if (DIR* dd = opendir(d.c_str())) { while (dirent* e = readdir(dd)) { std::string n = e->d_name; if (n != "." && n != ".." && dir_exists(join(d, n))) present.push_back(n); } closedir(dd); }
    std::sort(present.begin(), present.end());
    std::string lo = read_text(join(d, "load_order.txt")); size_t i = 0;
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
    make_dirs(mods_dir()); std::string s = "# Mod load order: first line = lowest priority. '-' disables a mod.\n";
    for (auto& x : m) s += (x.enabled ? "" : "-") + x.name + "\n";
    write_text(join(mods_dir(), "load_order.txt"), s);
}
static std::string find_romfs(const std::string& root) {
    const char* id = "010093801237C000";
    std::string c[] = {join(root, "romfs"), join(root, std::string("atmosphere/contents/") + id + "/romfs"), join(root, std::string("atmosphere/titles/") + id + "/romfs"),
                       join(root, std::string("contents/") + id + "/romfs"), join(root, std::string(id) + "/romfs")};
    for (auto& x : c) if (dir_exists(x)) return x;
    std::string found; walk(root, "", [&](const std::string& r, bool dir, long long) { if (found.empty() && dir) { size_t s = r.find_last_of('/'); std::string leaf = s == std::string::npos ? r : r.substr(s + 1); if (!strcasecmp(leaf.c_str(), "romfs")) found = join(root, r); } });
    if (!found.empty()) return found;
    for (const char* d : {"packs", "textures", "system", "gui", "sounds", "actors"}) if (dir_exists(join(root, d))) return root;
    if (file_exists(join(root, "config.ini"))) return root;   // the game's own settings file alone (difficulty mods)
    return {};
}
static bool create_randovania_stage(const std::string& path) { return mkdir(path.c_str(), 0755) == 0; }
static bool publish_randovania_stage(const std::string& from, const std::string& to) { return rename(from.c_str(), to.c_str()) == 0; }
static void clean_randovania_stage(const std::string& path) { remove_tree(path); }
#include "fe_randovania.inc"

bool mod_import_folder(const std::string& src, const std::string& name, std::string* err) {
    g_rando_last.clear();
    if (!g_rando_only) {
        int code = mod_import_code(src, name, err);   // a mod with a mod.json (a code mod) goes in whole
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
    const std::string target = join(mods_dir(), name);
    if (file_exists(join(target, SWR_RANDOVANIA_MARKER))) {
        if (err) *err = "A Randovania seed already uses this mod name. Remove it or use a different name.";
        return false;
    }
    if (!copy_tree(rf, join(target, "romfs"), err, true)) return false;
    auto m = mods_list(); mods_write(m); return true;
}
bool mod_import_zip(const std::string& zip, std::string* err) {
    const char* t = getenv("TMPDIR"); std::string dir = join(t && *t ? t : "/tmp", "dreadmod_" + now_stamp()); make_dirs(dir);
    // Python's zipfile (the bundled Python, or the system's): it refuses names that leave the target folder
    int code = -1; run_capture({recompiler_python(), "-I", "-m", "zipfile", "-e", zip, dir}, &code);
    bool ok = code == 0;
    std::string name = zip.substr(zip.find_last_of('/') + 1); name = name.substr(0, name.find_last_of('.'));
    if (!ok) { if (err) *err = "The zip could not be extracted."; }
    else ok = mod_import_folder(dir, name, err);
    remove_tree(dir);
    return ok;
}
// Brazilian Portuguese fan translation (JumpmanClub Brasil, GitHub issue #15) and cheats: as fe_sys.cpp
const char* const PT_PACK_NAME = "Portuguese (Brazil) - JumpmanClub Brasil";
const char* const PT_PACK_URL = "https://www.jumpmanclubbrasil.com.br/post/metroid-dread";
bool pt_pack_installed() { return file_exists(join(join(join(mods_dir(), PT_PACK_NAME), "romfs"), "system/localization/us_english.txt")); }
bool pt_pack_import(const std::string& src, std::string* err) {
    std::string low = src; for (auto& ch : low) ch = (char)tolower((unsigned char)ch);
    bool zip = low.size() > 4 && low.compare(low.size() - 4, 4, ".zip") == 0, ok;
    if (zip) {
        const char* t = getenv("TMPDIR"); std::string dir = join(t && *t ? t : "/tmp", "dreadpt_" + now_stamp()); make_dirs(dir);
        int code = -1; run_capture({recompiler_python(), "-I", "-m", "zipfile", "-e", src, dir}, &code);
        ok = code == 0; if (!ok && err) *err = "The zip could not be extracted.";
        if (ok) ok = mod_import_folder(dir, PT_PACK_NAME, err);
        remove_tree(dir);
    } else ok = mod_import_folder(src, PT_PACK_NAME, err);
    if (!ok) return false;
    if (!pt_pack_installed()) { if (err) *err = "That isn't the Metroid Dread translation: no system/localization/us_english.txt inside."; recycle(join(mods_dir(), PT_PACK_NAME)); return false; }
    return true;
}
std::string cheats_dir() { return P.cheats; }
std::string game_build_id() {
    FILE* f = fopen(join(P.data, "exefs/main").c_str(), "rb"); if (!f) return "";
    unsigned char b[0x48]; size_t n = fread(b, 1, sizeof b, f); fclose(f); if (n < 0x48 || memcmp(b, "NSO0", 4)) return "";
    char s[17]; for (int i = 0; i < 8; i++) snprintf(s + i * 2, 3, "%02X", b[0x40 + i]); return s;
}
unsigned game_text_size() {
    FILE* f = fopen(join(P.data, "exefs/main").c_str(), "rb"); if (!f) return 0;
    unsigned char b[0x20]; size_t n = fread(b, 1, sizeof b, f); fclose(f); if (n < 0x1C || memcmp(b, "NSO0", 4)) return 0;
    return b[0x18] | b[0x19] << 8 | b[0x1A] << 16 | (unsigned)b[0x1B] << 24;   // the text segment's size
}
std::vector<std::string> list_files(const std::string& dir) {
    std::vector<std::string> out;
    if (DIR* dd = opendir(dir.c_str())) { while (dirent* e = readdir(dd)) { std::string n = e->d_name; if (n != "." && n != ".." && file_exists(join(dir, n))) out.push_back(n); } closedir(dd); }
    std::sort(out.begin(), out.end());
    return out;
}
void walk_files(const std::string& root, const std::function<void(const std::string&)>& f) {
    walk(root, "", [&](const std::string& r, bool dir, long long) { if (!dir) f(r); });
}
const IconPack ICON_PACKS[3] = {
    {"Switch to XBOX Layout", "Xbox", "Krydar", "https://gamebanana.com/dl/679191"},
    {"Switch to PS4 Layout", "PlayStation 4", "Nova77", "https://gamebanana.com/dl/680684"},
    {"Switch to PS5 Layout", "PlayStation 5", "xSeRosiSx", "https://gamebanana.com/dl/681751"},
};
// installed under its own name (GET) or under another one of the same pack (added by hand: switch_to_ps4_layout_v1, #134)
bool icon_pack_installed(int i) {
    std::string d = mods_dir(); bool have = dir_exists(join(join(d, ICON_PACKS[i].name), "romfs"));
    if (DIR* dd = have ? nullptr : opendir(d.c_str())) {
        while (dirent* e = readdir(dd)) if (icon_pack_family(e->d_name) == i && dir_exists(join(d, e->d_name))) { have = true; break; }
        closedir(dd); }
    return have;
}
// whichever extractor the system has (bsdtar reads zip, rar and 7z, as Windows' tar.exe does; 7-Zip; unrar; Python's
// zipfile for zip). Each refuses paths that leave the target folder
bool archive_extract(const std::string& arc, const std::string& out, std::string* err) {
    make_dirs(out);
    char magic[6] = {0}; if (FILE* f = fopen(arc.c_str(), "rb")) { size_t n = fread(magic, 1, 6, f); (void)n; fclose(f); }
    bool rar = !memcmp(magic, "Rar!", 4), zip = magic[0] == 'P' && magic[1] == 'K', sz = !memcmp(magic, "7z\xBC\xAF\x27\x1C", 6);
    std::vector<std::vector<std::string>> tries;
    if (on_path("bsdtar")) tries.push_back({"bsdtar", "-xf", arc, "-C", out});
    for (const char* z : {"7z", "7zz", "7za"}) if (on_path(z)) { tries.push_back({z, "x", "-y", "-o" + out, arc}); break; }
    if (rar && on_path("unrar")) tries.push_back({"unrar", "x", "-o+", "-y", arc, out + "/"});
    if (zip) tries.push_back({recompiler_python(), "-I", "-m", "zipfile", "-e", arc, out});
    for (auto& a : tries) { int code = -1; run_capture(a, &code); if (code == 0) return true; remove_tree(out); make_dirs(out); }
    bool tool = false; for (auto& a : tries) if (a[0] != recompiler_python()) tool = true;
    if (err) *err = (rar || sz) && !tool
        ? std::string(rar ? "This download is a .rar" : "This download is a .7z") + ": install bsdtar (libarchive) or 7-Zip, then try again."
        : std::string("The download could not be extracted.");
    return false;
}
// the mod store's thumbnails: GdkPixbuf from the system (loaded at run time; JPEG, PNG, GIF, WebP with its loader).
// Without it the store shows no pictures
bool image_decode(const std::string& bytes, int* w, int* h, std::vector<unsigned char>* rgba) {
    static void* lib = dlopen("libgdk_pixbuf-2.0.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!lib || bytes.empty() || bytes.size() > (64u << 20)) return false;
    typedef void* (*New)(void); typedef int (*Write)(void*, const unsigned char*, size_t, void**); typedef int (*Close)(void*, void**);
    typedef void* (*Get)(void*); typedef int (*Int)(void*); typedef unsigned char* (*Px)(void*); typedef void (*Unref)(void*);
    static New lnew = (New)dlsym(lib, "gdk_pixbuf_loader_new"); static Write lwrite = (Write)dlsym(lib, "gdk_pixbuf_loader_write");
    static Close lclose = (Close)dlsym(lib, "gdk_pixbuf_loader_close"); static Get lget = (Get)dlsym(lib, "gdk_pixbuf_loader_get_pixbuf");
    static Int pw = (Int)dlsym(lib, "gdk_pixbuf_get_width"), ph = (Int)dlsym(lib, "gdk_pixbuf_get_height"), prs = (Int)dlsym(lib, "gdk_pixbuf_get_rowstride");
    static Int pch = (Int)dlsym(lib, "gdk_pixbuf_get_n_channels"), pbits = (Int)dlsym(lib, "gdk_pixbuf_get_bits_per_sample");
    static Px ppx = (Px)dlsym(lib, "gdk_pixbuf_get_pixels"); static Unref unref = (Unref)dlsym(lib, "g_object_unref");
    if (!lnew || !lwrite || !lclose || !lget || !pw || !ph || !prs || !pch || !pbits || !ppx || !unref) return false;
    void* ld = lnew(); if (!ld) return false;
    bool ok = false;
    bool wrote = lwrite(ld, (const unsigned char*)bytes.data(), bytes.size(), nullptr) != 0;
    bool closed = lclose(ld, nullptr) != 0;
    void* pb = wrote && closed ? lget(ld) : nullptr;   // owned by the loader
    if (pb) {
        int W = pw(pb), H = ph(pb), rs = prs(pb), ch = pch(pb); const unsigned char* src = ppx(pb);
        if (W > 0 && H > 0 && W <= 4096 && H <= 4096 && pbits(pb) == 8 && (ch == 3 || ch == 4) && src) {
            rgba->resize((size_t)W * H * 4);
            for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
                const unsigned char* s = src + (size_t)y * rs + (size_t)x * ch; unsigned char* d = &(*rgba)[((size_t)y * W + x) * 4];
                d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = ch == 4 ? s[3] : 255;
            }
            *w = W; *h = H; ok = true;
        }
    }
    unref(ld);
    return ok;
}
// GET (#134): downloads the pack with curl and unpacks it (archive_extract)
bool icon_pack_get(int i, std::string* err) {
    const char* t = getenv("TMPDIR"); std::string dir = join(t && *t ? t : "/tmp", "dreadicons_" + now_stamp()); make_dirs(dir);
    std::string arc = join(dir, "pack.bin"), out = join(dir, "x"); make_dirs(out);
    int code = -1; run_capture({"curl", "-fsSL", "--proto", "=https", "--retry", "2", "--connect-timeout", "15", "--max-filesize", "268435456", "-o", arc, ICON_PACKS[i].url}, &code);
    if (code != 0) {
        if (err) *err = code == 127 ? "curl is not installed: download the pack from GameBanana and add it with Mods > Add." : "Download failed: check the internet connection.";
        if (code == 127) open_in_explorer(ICON_PACKS[i].url);
        remove_tree(dir); return false; }
    std::string e2;
    if (!archive_extract(arc, out, &e2)) {
        if (err) *err = e2.find("install bsdtar") != std::string::npos ? std::string("This pack is a .rar: install bsdtar (libarchive), 7-Zip or unrar, then press GET again.") : std::string("The download could not be extracted.");
        remove_tree(dir); return false; }
    bool ok = mod_import_folder(out, ICON_PACKS[i].name, err);
    remove_tree(dir);
    return ok;
}
bool mod_remove(const std::string& name) {
    bool ok = recycle(join(mods_dir(), name));
    auto m = mods_list(); mods_write(m); return ok;
}
// Add to Steam: fe_steam.cpp; updates: fe_update_linux.cpp

// ---------------------------------------------------------------- controllers: SDL3 as the game loads it (runtime sdl3.c, backend_x11.c)
static bool s_ok; static SdlPad* s_pad[8]; static int s_n; static long long s_scan;
static long long now_ms() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000; }
void pads_init() { s_ok = sdl3_pads_init() != 0; }   // the hints the game sets (sdl3.c)
void pads_shutdown() {
    pads_rumble_off();
    if (s_ok) { for (int i = 0; i < s_n; i++) sdl3_close(s_pad[i]); s_n = 0; sdl3_pads_quit(); s_ok = false; }   // the game starts SDL again with its own state
}
bool pads_sdl_loaded() { return s_ok; }
static void sdl_rescan() {
    if (!s_ok) return; long long now = now_ms(); if (now - s_scan < 1000 && s_scan) return; s_scan = now; sdl3_pump(); sdl3_update();
    for (int i = 0; i < s_n;) if (!sdl3_connected(s_pad[i])) { sdl3_close(s_pad[i]); s_pad[i] = s_pad[--s_n]; } else i++;
    unsigned ids[16]; int n = sdl3_pad_ids(ids, 16);
    for (int j = 0; j < n && s_n < 8; j++) { bool have = false; for (int i = 0; i < s_n; i++) if (sdl3_id(s_pad[i]) == ids[j]) have = true;
        if (have) continue; SdlPad* g = sdl3_open(ids[j]); if (g) s_pad[s_n++] = g; }
}
std::vector<PadInfo> pads_list() {
    std::vector<PadInfo> r;
    if (s_ok) { sdl3_pump(); sdl3_update(); unsigned ids[16]; int n = sdl3_pad_ids(ids, 16);
        for (int j = 0; j < n; j++) { const char* nm = sdl3_name_id(ids[j]); r.push_back({j + 1, nm ? nm : "Controller"}); } }
    return r;
}
PadState pads_read(int, int index) {
    PadState st;
    if (s_ok) {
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
        if (st.sdl && s_n) { int i = index > 0 ? index - 1 : 0; if (i < s_n) { const char* nm = sdl3_name(s_pad[i]); st.name = nm ? nm : "Controller"; } }
    }
    auto dz = [](int& v) { if (v > -7000 && v < 7000) v = 0; }; dz(st.lx); dz(st.ly); dz(st.rx); dz(st.ry);
    return st;
}
void pads_rumble(int pct) {
    unsigned short v = (unsigned short)(65535 * std::min(1.0, std::max(0.0, pct / 100.0 * 0.5)));
    if (s_ok) for (int i = 0; i < s_n; i++) sdl3_rumble(s_pad[i], v, v, 250);
}
void pads_rumble_off() { if (s_ok) for (int i = 0; i < s_n; i++) sdl3_rumble(s_pad[i], 0, 0, 0); }

// ---------------------------------------------------------------- hardware: screen and GPU come from the front end's window (fe.cpp fe_x11_*)
extern void fe_x11_screen(int* w, int* h, int* hz);
extern std::string fe_x11_gpu(int* vram_mb, bool* integrated);
Hardware detect_hardware() {
    Hardware h;
    const char* fake = getenv("SWR_FE_TEST") ? getenv("SWR_FE_FAKE_HW") : nullptr;   // tests: "gpu name|w|h|hz|cores|vram MB|ram GB"
    std::string gpu; int vram = 0; bool igpu = false;
    if (fake) {
        std::string s = fake; std::vector<std::string> v; size_t p = 0; for (;;) { size_t e = s.find('|', p); v.push_back(s.substr(p, e == std::string::npos ? std::string::npos : e - p)); if (e == std::string::npos) break; p = e + 1; }
        if (v.size() == 7) { h.w = atoi(v[1].c_str()); h.h = atoi(v[2].c_str()); h.hz = atoi(v[3].c_str()); h.cores = atoi(v[4].c_str()); gpu = v[0]; vram = atoi(v[5].c_str()); h.ram_gb = atoi(v[6].c_str()); }
    } else {
        h.cores = (int)sysconf(_SC_NPROCESSORS_ONLN);
        fe_x11_screen(&h.w, &h.h, &h.hz);
        gpu = fe_x11_gpu(&vram, &igpu);
        long long pages = sysconf(_SC_PHYS_PAGES), ps = sysconf(_SC_PAGE_SIZE);
        if (pages > 0 && ps > 0) h.ram_gb = (int)(((long long)pages * ps + (1ll << 30) - 1) >> 30);
    }
    // the same ranking as fe_sys.cpp consider_gpu; Mesa says when the GPU shares system memory (an APU, the Steam Deck)
    std::string u = gpu; for (auto& c : u) c = (char)toupper((unsigned char)c);
    auto has = [&](const char* s) { return u.find(s) != std::string::npos; };
    igpu = igpu || (vram && vram < 1024) || has("780M") || has("760M") || has("680M") || has("890M") || has("880M") || has("VANGOGH") || has("RENOIR") || has("CEZANNE") || has("REMBRANDT") || has("PHOENIX")
           || has("RADEON(TM) GRAPHICS") || has("RADEON GRAPHICS") || has("INTEL(R) UHD") || has("INTEL(R) IRIS") || has("MESA INTEL") || (has("VEGA") && !has("RX VEGA"));
    int rank = igpu ? 1
             : (has("RX 64") || has("RX 65")) ? 2
             : (has("RTX 50") || has("RTX 40") || has("RTX 30") || has("RX 9") || has("RX 7") || has("RX 6")) ? 3
             : (has("RTX 20") || has("GTX 16") || has("GTX 10") || has("RX 5") || has("ARC")) ? 2
             : (has("NVIDIA") || has("RADEON RX")) ? 2 : 1;
    size_t paren = gpu.find(" ("); if (paren != std::string::npos) gpu = gpu.substr(0, paren);   // Mesa adds "(radeonsi, renoir, ACO, DRM ...)"
    h.gpu = gpu.empty() ? "unknown graphics card" : gpu; h.tier = rank == 3 ? "high" : rank == 2 ? "mid" : "low";
    h.rtx = has("RTX") && has("NVIDIA"); h.vram_mb = vram; h.integrated = igpu;
    return h;
}

// ---------------------------------------------------------------- the system's language (first start)
std::string system_locale() {   // as programs pick their messages: LANGUAGE (a list), LC_ALL, LC_MESSAGES, LANG
    for (const char* v : {"LANGUAGE", "LC_ALL", "LC_MESSAGES", "LANG"}) {
        const char* e = getenv(v); std::string s = e ? e : ""; s = s.substr(0, s.find_first_of(":.@"));   // pt_BR.UTF-8 -> pt_BR
        for (auto& c : s) if (c == '_') c = '-';
        if (s.size() >= 2 && s != "POSIX") return s;   // "C" and "C.UTF-8" say nothing
    }
    return {};
}

// ---------------------------------------------------------------- restoring a save backup
static bool save_write(const std::string& p, const std::string& s) {
    FILE* f = fopen(p.c_str(), "wb"); if (!f) return false;
    bool ok = fwrite(s.data(), 1, s.size(), f) == s.size() && fflush(f) == 0 && fsync(fileno(f)) == 0; return fclose(f) == 0 && ok;
}
static bool save_move(const std::string& from, const std::string& to) { return rename(from.c_str(), to.c_str()) == 0; }
static std::string save_real_dir(const std::string& p) { return real(p); }
static std::string backup_time(const std::string& p) {
    struct stat st; tm l; char b[32]; if (stat(p.c_str(), &st) || !localtime_r(&st.st_mtime, &l)) return "";
    strftime(b, sizeof b, "%Y%m%d-%H%M%S", &l); return b;
}

} // namespace fe
#include "fe_saves.inc"
