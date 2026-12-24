"""ui_id_sweep.py EXE [INSTALL [LISTS]]: every Play-screen page in each update state; fails if any clickable item shares an
ID in one frame ("ui duplicate id", runtime/dread_ui/ui.cpp ui_button). States: normal, update available (a local list
with a newer version), rebuild needed (game code older than its patches), and "dup" (the #72 state, SWR_FE_TEST_DUP=1,
which must be reported: proves the check works).
Each run also has to have shown its page in its state, or it fails: the rows of a state that never came up were not
checked. So that this holds in any test install, the sweep sets what decides the state (setup.ok, update.txt,
check_updates) itself. Test install only; restores what it changes, and never starts the game or a rebuild.
LISTS: a folder with a release's update.txt and update.txt.sig. Needed once the EXE has a public key (fe_sign.h): it then
refuses the made-up list used otherwise."""
import functools, http.server, json, os, re, shutil, subprocess, sys, tempfile, threading
EXE = sys.argv[1]
D = sys.argv[2] if len(sys.argv) > 2 else r'C:\Users\yozan\Downloads\MetroidDreadRecomp-test\rel060\Metroid Dread'
LISTS = sys.argv[3] if len(sys.argv) > 3 else None
if 'games' in os.path.normpath(D).lower().split(os.sep): raise SystemExit('refusing a games folder')
IDLE, AVAILABLE = 0, 3   # fe.h UpStage
STATES = {'normal': (IDLE, 0), 'available': (AVAILABLE, 0), 'rebuild': (IDLE, 1), 'dup': (AVAILABLE, 0)}   # update stage, game code stale
MIN_PAGES = 10           # fe.cpp PG_PLAY .. PG_ABOUT; pages added later are found by themselves

path = lambda *p: os.path.join(D, *p)
G, OK, INI, UPD = path('Metroid Dread.exe'), path('Metroid Dread_data', 'setup.ok'), path('Metroid Dread.ini'), path('update.txt')
srv_dir = tempfile.mkdtemp(); res = os.path.join(srv_dir, 'result.txt'); keep = G + '.idsweep'
saved = {p: open(p, 'rb').read() if os.path.exists(p) else None for p in (OK, INI, UPD)}
if saved[OK] is None: raise SystemExit('not an installed game: no ' + OK)

def put(p, data):
    if data is not None: open(p, 'wb').write(data)
    elif os.path.exists(p): os.remove(p)

def setup_ok(stale):   # what fe.cpp code_patches_stale compares: no recorded inputs = nothing differs, a wrong hash = stale
    ok = json.loads(saved[OK].decode('utf-8'))
    ok.update(dll_size=os.path.getsize(path('Metroid Dread_code.dll')), inputs={'dread_setup.py': '0' * 64} if stale else {})
    return json.dumps(ok, indent=1).encode('utf-8')

class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *a): pass

def show(state, page, frames):
    """one start of the front end: its duplicate reports, and what is wrong with the run itself ('' = page and state were shown)"""
    put(OK, setup_ok(STATES[state][1]))
    if os.path.exists(res): os.remove(res)
    env = {k: v for k, v in os.environ.items() if not k.startswith('SWR_')}
    env.update(SWR_FE_TEST='1', SWR_FE_PAGE=str(page), SWR_FE_EXIT_FRAME=str(frames), SWR_FE_RESULT=res, SWR_FE_NO_REBUILD='1', SWR_SAVE_BACKUPS='0')
    if STATES[state][0] == AVAILABLE: env['SWR_UPDATE_URL'] = 'http://127.0.0.1:%d' % srv.server_address[1]
    if state == 'dup': env['SWR_FE_TEST_DUP'] = '1'
    rc = subprocess.run([G, '--launcher'], cwd=D, env=env, timeout=120, capture_output=True).returncode   # --launcher: also with skip_launcher=1
    lines = open(res, encoding='utf-8', errors='replace').read().splitlines() if os.path.exists(res) else []
    seen = [m.groups() for m in (re.match(r'frame=(\d+) page=(\S+) .* update=(\d+)/.* stale=(\d) error=(.*)', l) for l in lines) if m]
    dups = [l for l in lines if l.startswith('ui duplicate id')]
    if rc or not seen: return dups, None, 'exit code %d, %d state lines (an EXE without "stale=" in them is older than this check)' % (rc, len(seen))
    name, at = seen[0][1], (int(seen[-1][2]), int(seen[-1][3]))
    moved = next(((f, p) for f, p, *_ in seen if p != name), None)
    if moved: return dups, name, 'went from %s to %s at frame %s (a key or a controller button pressed meanwhile?)' % (name, moved[1], moved[0])
    first = next((int(f) for f, p, u, s, _ in seen if (p, int(u), int(s)) == (name,) + STATES[state]), None)
    if at != STATES[state] or int(seen[-1][0]) - first < 10:
        return dups, name, 'update stage %d, stale %d at the end, wanted %d, %d for 10 frames; %s' % (at + STATES[state] + (seen[-1][4],))
    return dups, name, ''

shutil.copy2(G, keep)
srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Quiet, directory=srv_dir))
threading.Thread(target=srv.serve_forever, daemon=True).start()
fails, n, pages = [], 0, []
try:
    shutil.copy2(EXE, G)
    if LISTS:
        for f in ('update.txt', 'update.txt.sig'): shutil.copy2(os.path.join(LISTS, f), srv_dir)
    else:
        open(os.path.join(srv_dir, 'update.txt'), 'w').write(
            'version 9.9.9\ntag v9.9.9\npackage update-9.9.9.zip ' + '0' * 64 + ' 1\nfile ' + '0' * 64 + ' 1 Metroid Dread.exe\n')
    put(UPD, b'version 0.0.1\n')
    if saved[INI] is not None: put(INI, re.sub(rb'(?m)^check_updates=.*\r?\n?', b'', saved[INI]))
    for state in STATES:
        page = 0
        while state == 'normal' or page < len(pages):
            page += 1
            dups, name, wrong = show(state, page, 150)
            if wrong:   # once more, longer: the update check had not answered yet, or somebody pressed a key
                print('%s, page %d again: %s' % (state, page, wrong)); d1 = dups
                dups, name, wrong = show(state, page, 1000); dups += [d for d in d1 if d not in dups]
            if state == 'normal':
                if page > 1 and name == 'PLAY': break   # past the last page the front end stays on PLAY
                pages.append(name)
            n += 1; at = '%s, page %d (%s): ' % (state, page, pages[page - 1])
            if name != pages[page - 1] or name == 'SETUP' or not name: wrong = wrong or 'showed page %s' % name
            if wrong: fails.append(at + 'NOT CHECKED: ' + wrong)
            if state != 'dup': fails += [at + d for d in dups]
            elif page == 1 and any('"##upd"' in d for d in dups): print('dup state, play page: reported as expected:', next(d for d in dups if '"##upd"' in d))
            elif page == 1 and not wrong: fails.append('dup state: the #72 duplicate was NOT reported')
            if not name: break   # it does not run: the other pages would only say the same
    if len(pages) < MIN_PAGES: fails.append('only %d pages opened: %s' % (len(pages), pages))
finally:
    srv.shutdown()
    for p, data in saved.items(): put(p, data)
    shutil.copy2(keep, G); os.remove(keep); shutil.rmtree(srv_dir, ignore_errors=True)
print('%d runs, %d pages; %s' % (n, len(pages), 'PASS: no duplicate IDs' if not fails else 'FAIL'))
for f in fails: print('  ', f)
sys.exit(1 if fails else 0)
