// The self-running AMD test (issue #12; included by fe_sys.cpp, Windows). AMD's OpenGL driver crashes on RDNA3 and newer
// cards within seconds, on a card nobody here has. One start of "... AMD test.exe" runs the game once per entry of AMD_RUNS,
// each time with something else changed: a run that survives where the first one crashes names what the driver trips over.
//   - The game runs in processes of its own (main.c: SWR_AMD_RUN); this one only starts them and waits, so a crash, a hang
//     or a killed run costs nothing. Every result is in results.txt before the next run starts, and progress.txt lets a
//     test the PC itself stopped go on where it was.
//   - The player's saves, settings and shader cache are copied, never written: the runs get folders of their own (paths.inc).
//   - Closing the game's window stops the whole test. Ending this process ends the run too (a job object).
namespace fe {
__attribute__((format(printf, 1, 2))) static std::string amd_fmt(const char* f, ...) {
    va_list a, b; va_start(a, f); va_copy(b, a); int n = vsnprintf(nullptr, 0, f, a); va_end(a); std::string s(n > 0 ? n : 0, '\0');
    if (n > 0) vsnprintf(&s[0], (size_t)n + 1, f, b);
    va_end(b); return s;
}

struct AmdRun { const char* what; const char* env; const char* args; };
#define AMD_SYNC "SWR_GL_FIRST_SYNC=1"
static const AmdRun AMD_RUNS[] = {
    {"as in the crash reports (each new pair of shaders finished at its first draw)", AMD_SYNC, ""},
    {"every change below at once", "SWR_GL_FIRST_SYNC=2 SWR_NO_SEP=1 SWR_GL_NO_BINARIES=1 SWR_GL_NO_OPT=1 SWR_GL_SMALL_UBO=1 SWR_GL_NO_INVARIANT=1 "
        "SWR_GL_NO_UNIFORMS=1 SWR_NO_GLQ=1 SWR_NO_UBO_RING=1 SWR_NO_MULTIBIND=1 SWR_NO_TEXVIEW=1 SWR_NO_RT_PREFILTER=1 SWR_GL_DRIVER_ONE_CPU=1",
        "--taa=0 --resolution=1 --anisotropy=0 --shadow_resolution=1"},
    {"waiting with a fence instead of glFinish", "SWR_GL_FIRST_SYNC=2", ""},
    {"whole programs instead of separate vertex and fragment programs", AMD_SYNC " SWR_NO_SEP=1", ""},
    {"every shader compiled fresh, no stored program binaries", AMD_SYNC " SWR_GL_NO_BINARIES=1", ""},
    {"shaders the driver is asked not to optimize", AMD_SYNC " SWR_GL_NO_OPT=1", ""},
    {"small uniform blocks (16 KB instead of 64 KB)", AMD_SYNC " SWR_GL_SMALL_UBO=1", ""},
    {"no invariant or precise in the shaders", AMD_SYNC " SWR_GL_NO_INVARIANT=1", ""},
    {"no plain uniforms in the shaders (the picture may look wrong)", AMD_SYNC " SWR_GL_NO_UNIFORMS=1", ""},
    {"simple graphics settings: 1x, no TAA, no anisotropic filtering, normal shadows", AMD_SYNC, "--taa=0 --resolution=1 --anisotropy=0 --shadow_resolution=1"},
    {"without the less usual OpenGL features and the OpenGL thread", AMD_SYNC " SWR_NO_GLQ=1 SWR_NO_UBO_RING=1 SWR_NO_MULTIBIND=1 SWR_NO_TEXVIEW=1 SWR_NO_RT_PREFILTER=1", ""},
    {"the driver's own threads on one CPU", AMD_SYNC " SWR_GL_DRIVER_ONE_CPU=1", ""},
};
static const int AMD_N = (int)(sizeof AMD_RUNS / sizeof *AMD_RUNS);
static const int AMD_GAME_MS = 50000;   // how long a run plays: past the title screen and a save's or a new game's first scenes

static void amd_setenv(const std::string& k, const char* v) { SetEnvironmentVariableA(k.c_str(), v); }
// "A=1 B=2" set (on) or cleared
static void amd_env_list(const char* list, bool on) {
    std::string s = list; size_t i = 0;
    while (i < s.size()) { size_t e = s.find(' ', i); if (e == std::string::npos) e = s.size(); std::string kv = s.substr(i, e - i); i = e + 1;
        size_t q = kv.find('='); if (q != std::string::npos) amd_setenv(kv.substr(0, q), on ? kv.c_str() + q + 1 : nullptr); }
}
static std::string amd_line(const std::string& log, const char* key, size_t from = 0) {   // the log line with key, without its time stamp
    size_t p = log.find(key, from); if (p == std::string::npos) return "";
    size_t b = log.rfind('\n', p); b = b == std::string::npos ? 0 : b + 1; size_t e = log.find('\n', p); if (e == std::string::npos) e = log.size();
    std::string l = log.substr(b, e - b); if (!l.empty() && l[0] == '[' && l.find("] ") != std::string::npos) l.erase(0, l.find("] ") + 2);
    while (!l.empty() && (l[0] == ' ')) l.erase(0, 1); while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back(); return l;
}
static int amd_frames(const std::string& log) {   // the last "test heartbeat: frame=N", -1 = none yet
    size_t p = log.rfind("test heartbeat: frame="); return p == std::string::npos ? -1 : atoi(log.c_str() + p + 22);
}

enum AmdEnd { AMD_OK, AMD_CRASH, AMD_HANG, AMD_CLOSED, AMD_NOSTART };
// one run; *text: its lines for results.txt
static AmdEnd amd_run(int n, const std::string& out, HANDLE job, std::string* text) {
    const AmdRun& r = AMD_RUNS[n - 1];
    std::string run = join(out, "run"), logs = join(out, amd_fmt("%02d", n)), log = join(logs, P.exename + ".log"), err;
    remove_tree(run); remove_tree(logs);
    make_dirs(join(run, "settings")); make_dirs(logs);
    if (dir_exists(P.saves)) copy_tree(P.saves, join(run, "saves"), &err, true); else make_dirs(join(run, "saves"));
    if (file_exists(P.ini)) CopyFileW(lp(P.ini).c_str(), lp(join(join(run, "settings"), P.exename + ".ini")).c_str(), FALSE);
    std::string csv = "0,0,0,0,0,0\n"; int t = 4000;   // A every 1.5 s: through the title screen into the first save, or a new game
    for (; t < 26000; t += 1500) csv += amd_fmt("%d,1,0,0,0,0\n%d,0,0,0,0,0\n", t, t + 200);
    for (int k = 0; t < AMD_GAME_MS; t += 1500, k++) { int x = k & 1 ? -32767 : 32767;   // then left and right, shooting (Y), with an A in between for what still waits for one
        csv += amd_fmt("%d,8,%d,0,0,0\n%d,0,%d,0,0,0\n%d,8,%d,0,0,0\n%d,0,0,0,0,0\n%d,1,0,0,0,0\n%d,0,0,0,0,0\n", t, x, t + 200, x, t + 600, x, t + 1100, t + 1200, t + 1400); }
    std::string script = join(run, "input.csv"); write_text(script, csv);
    std::string mode = amd_fmt("AMD test %d of %d (close this window to stop the test): %s", n, AMD_N, r.what), ms = amd_fmt("%d", AMD_GAME_MS);
    const std::pair<const char*, std::string> fixed[] = {{"SWR_AMD_RUN", amd_fmt("%d", n)}, {"SWR_AMD_TEST_MODE", mode}, {"SWR_SAVES_DIR", join(run, "saves")},
        {"SWR_SETTINGS_DIR", join(run, "settings")}, {"SWR_CACHE_DIR", join(out, "cache")}, {"SWR_LOGS_DIR", logs}, {"SWR_RUNTIME_DIR", run},
        {"SWR_TEST_SCRIPT", script}, {"SWR_TEST_SCRIPT_MS", "1"}, {"SWR_TEST_EXIT_MS", ms}, {"SWR_TEST_LAUNCHER", "1"}, {"SWR_SYNC_SHADERS", "1"}, {"SWR_SKIP_INTRO", "1"},   // shaders as in the crash reports: made where they are needed, no compile thread of ours
         {"SWR_NO_FATAL_BOX", "1"}};
    for (auto& a : AMD_RUNS) amd_env_list(a.env, false);
    for (auto& f : fixed) SetEnvironmentVariableW(wide(f.first).c_str(), wide(f.second).c_str());
    amd_env_list(r.env, true);
    const char* te = getenv("SWR_AMD_TEST_EXTRA"); std::string extra;   // tests of this mode: "3:SWR_TEST_GL_CRASH=300" for run 3
    if (te && atoi(te) == n && strchr(te, ':')) { extra = strchr(te, ':') + 1; amd_env_list(extra.c_str(), true); }
    wchar_t self[2048]; GetModuleFileNameW(nullptr, self, 2048);
    std::wstring cmd = L"\"" + std::wstring(self) + L"\" --renderer=opengl --fullscreen=0 " + wide(r.args); std::vector<wchar_t> c(cmd.begin(), cmd.end()); c.push_back(0);
    STARTUPINFOW si = {sizeof si}; PROCESS_INFORMATION pi = {};
    bool started = CreateProcessW(self, c.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr, wide(P.exedir).c_str(), &si, &pi) != 0; DWORD ge = GetLastError();
    if (!extra.empty()) amd_env_list(extra.c_str(), false);
    if (!started) { *text = amd_fmt("could not start (error %lu)\r\n", ge); return AMD_NOSTART; }
    AssignProcessToJobObject(job, pi.hProcess); AllowSetForegroundWindow(pi.dwProcessId); ResumeThread(pi.hThread); CloseHandle(pi.hThread);
    ULONGLONG t0 = GetTickCount64(), moved = t0; int frames = -1; bool hang = false; std::string s;
    while (WaitForSingleObject(pi.hProcess, 500) == WAIT_TIMEOUT) {
        s = read_text(log); ULONGLONG now = GetTickCount64(); int f = amd_frames(s); if (f != frames) { frames = f; moved = now; }
        // the first pictures can wait minutes for the shader pre-build; after them 45 s without a new one is a hang
        ULONGLONG limit = s.find("window: closed by") != std::string::npos ? 10000 : frames > 0 ? 45000 : 300000;
        if (now - moved > limit || now - t0 > 600000) { hang = true; TerminateProcess(pi.hProcess, 99); WaitForSingleObject(pi.hProcess, 10000); break; }
    }
    DWORD code = 0; GetExitCodeProcess(pi.hProcess, &code); CloseHandle(pi.hProcess);
    s = read_text(log); frames = amd_frames(s); double sec = (GetTickCount64() - t0) / 1000.0;
    std::string how = amd_fmt("after %.0f s, %d frames", sec, frames < 0 ? 0 : frames);
    size_t cr = s.find("*** Crash"); AmdEnd e;
    if (s.find("window: closed by") != std::string::npos) { *text = "stopped: the window was closed " + how + "\r\n"; e = AMD_CLOSED; }
    else if (cr != std::string::npos) { *text = "CRASHED " + how + "\r\n      " + amd_line(s, "  in ", cr) + "\r\n"; e = AMD_CRASH;
        std::string fu = amd_line(s, " ms before: vs ", cr); if (!fu.empty()) *text += "      newest shaders: " + fu + "\r\n"; }
    else if (hang) { *text = "HUNG " + how + " (ended by the test)\r\n"; e = AMD_HANG; }
    else if (s.find("test complete: ") != std::string::npos) { *text = "OK " + how + "\r\n"; e = AMD_OK; }
    else if (code == 0 && !s.empty()) { *text = "stopped: the game was closed " + how + "\r\n"; e = AMD_CLOSED; }
    else if (s.empty()) { *text = amd_fmt("did not start (code %08lx, no log)\r\n", code); e = AMD_NOSTART; }
    else { *text = amd_fmt("CRASHED %s (ended with code %08lx and no crash lines)\r\n", how.c_str(), code); e = AMD_CRASH;
        std::string fl = amd_line(s, "FATAL: "); if (!fl.empty()) *text += "      " + fl + "\r\n"; }
    return e;
}

static bool amd_zip(const std::string& out, const std::string& info, std::string* zip) {
    std::vector<ZipEntry> es; auto add = [&](const std::string& name, std::string data) {
        const size_t CAP = 1500000;   // GitHub takes zips up to 25 MB
        if (data.size() > CAP) data = data.substr(0, 400000) + amd_fmt("\n[... %u bytes left out ...]\n", (unsigned)(data.size() - CAP)) + data.substr(data.size() - (CAP - 400000));
        ZipEntry e; e.name = name; e.data = data; es.push_back(e); };
    add("results.txt", read_text(join(out, "results.txt"))); add("system.txt", info);
    if (file_exists(P.ini)) add(P.exename + ".ini", read_text(P.ini));
    for (int i = 1; i <= AMD_N; i++) { std::string d = amd_fmt("%02d", i), l = join(join(out, d), P.exename + ".log"); if (file_exists(l)) add(d + "/" + P.exename + ".log", read_text(l)); }
    std::string path = join(out, "AMD-test-report-" + now_stamp() + ".zip"); if (!write_text(path, stored_zip(es))) return false;
    *zip = path; return true;
}

// the whole test (main.c, once it has the install's lock); info: the PC's lines for the report
int amd_selftest(const std::string& info) {
    bool quiet = getenv("SWR_AMD_REPORT_QUIET") != nullptr;   // tests: no message boxes, no browser
    const wchar_t* T = L"Metroid Dread - AMD test"; std::string out = join(P.exedir, "AMD test results"), prog = join(out, "progress.txt"), res = join(out, "results.txt");
    if (!quiet && MessageBoxW(nullptr, wide(amd_fmt("This looks for the cause of the OpenGL crash on AMD Radeon cards (GitHub issue #12).\n\n"
            "The game starts %d times by itself, each time with something else changed. You don't have to press anything. "
            "Many of these starts are expected to crash: that is what this measures.\n\n"
            "It takes about 5 to 15 minutes. Your saves and settings are not changed: the test works on copies.\n\n"
            "To stop, close the game's window. The next start of this test goes on from there.\n\nStart now?", AMD_N)).c_str(), T, MB_OKCANCEL | MB_ICONINFORMATION | MB_SETFOREGROUND) != IDOK) return 0;
    int first = 1; std::string p = read_text(prog);   // "running N": the PC or this program stopped during run N; "next N": the player stopped before it
    if (p.compare(0, 8, "running ") == 0) first = atoi(p.c_str() + 8) + 1; else if (p.compare(0, 5, "next ") == 0) first = atoi(p.c_str() + 5);
    if (first < 1 || first > AMD_N + 1) first = 1;
    std::string r = read_text(res); if (first == 1 || r.empty()) { first = 1; r.clear(); for (int i = 1; i <= AMD_N; i++) remove_tree(join(out, amd_fmt("%02d", i))); }
    if (!make_dirs(out) || !write_text(prog, amd_fmt("next %d", first))) {
        if (!quiet) MessageBoxW(nullptr, wide("Could not write to " + out).c_str(), T, MB_OK | MB_ICONWARNING); return 1; }
    if (r.empty()) r = "Metroid Dread AMD test, issue #12\r\n" + info + "\r\n";
    else if (p.compare(0, 8, "running ") == 0) r += amd_fmt("%2d. %s\r\n    the PC or the test stopped during this one\r\n", first - 1, AMD_RUNS[first - 2].what);
    write_text(res, r);
    std::string err; if (!dir_exists(join(out, "cache")) && dir_exists(join(P.cache, "shader_cache"))) copy_tree(join(P.cache, "shader_cache"), join(join(out, "cache"), "shader_cache"), &err, true);
    HANDLE job = CreateJobObjectW(nullptr, nullptr); JOBOBJECT_EXTENDED_LIMIT_INFORMATION li = {}; li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li); SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    bool closed = false; int done = first - 1, ok = 0, crashed = 0;
    for (int n = first; n <= AMD_N && !closed; n++) {
        write_text(prog, amd_fmt("running %d", n));
        std::string t; AmdEnd e = amd_run(n, out, job, &t); closed = e == AMD_CLOSED;
        if (closed) { write_text(prog, amd_fmt("next %d", n)); remove_tree(join(out, amd_fmt("%02d", n))); break; }   // this one runs again
        r += amd_fmt("%2d. %s\r\n    ", n, AMD_RUNS[n - 1].what) + t; write_text(res, r); done = n; write_text(prog, amd_fmt("next %d", n + 1));
        ok += e == AMD_OK; crashed += e == AMD_CRASH || e == AMD_HANG;
    }
    remove_tree(join(out, "run"));
    std::string zip; bool zipped = done > 0 && amd_zip(out, info, &zip);
    if (!closed && zipped) { remove_tree(join(out, "cache")); for (int i = 1; i <= AMD_N; i++) remove_tree(join(out, amd_fmt("%02d", i))); DeleteFileW(lp(prog).c_str()); }   // complete: the zip has it all
    if (const char* rp = getenv("SWR_FE_RESULT")) if (FILE* f = fopen(rp, "a")) { fprintf(f, "amd selftest done=%d of %d closed=%d ok=%d crashed=%d zip=%s\n", done, AMD_N, closed, ok, crashed, zip.c_str()); fclose(f); }
    if (quiet) return zipped ? 0 : 1;
    if (!zipped) { if (done > 0) MessageBoxW(nullptr, wide("Could not write the report to " + out).c_str(), T, MB_OK | MB_ICONWARNING | MB_SETFOREGROUND); return 1; }
    if (closed) { MessageBoxW(nullptr, wide(amd_fmt("Stopped after %d of %d. The results so far are saved here:\n%s\n\nStart the test again to go on from there.", done, AMD_N, zip.c_str())).c_str(), T, MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND); return 0; }
    ShellExecuteW(nullptr, L"open", L"explorer.exe", (L"/select,\"" + wide(zip) + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
    open_in_explorer("https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/12");
    MessageBoxW(nullptr, wide("Done. Thank you for testing!\n\nThe report is saved here:\n" + zip + "\n\nThe GitHub page for this problem is now open in your browser. Drag the zip file into a comment there.").c_str(), T, MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
    return 0;
}

} // namespace fe
