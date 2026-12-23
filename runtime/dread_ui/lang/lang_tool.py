#!/usr/bin/env python3
"""Translations of the Play screen and the in-game menu (runtime/dread_ui).

  lang_tool.py extract   the UI's English texts -> lang/template.pot (and each <lang>.po gets the new ones, empty)
  lang_tool.py build     lang/*.po -> ../lang_tables.inc (compiled into ui.cpp); checks % placeholders
  lang_tool.py status    how much of each language is translated

The texts are found in SOURCES: the front end's and menu's files and the runtime's cheats.c (built-in cheat names),
and the achievements in ../achievements.def;
ignore.txt lists literals that are not shown to players (ini keys, sections, values). In the runtime files of MARKED
only a text given to a notice or tr() counts: their other literals are log lines. ui::T() looks a text up by the FNV-1a hash of
its English UTF-8 bytes, so the English text in the source is the key: changing it needs a new translation.
An empty msgstr falls back to English.
"""
import os, re, sys, glob

HERE = os.path.dirname(os.path.abspath(__file__))
UI = os.path.dirname(HERE)
SOURCES = [os.path.join(UI, f) for f in ('ui.cpp', 'fe.cpp', 'ov.cpp', 'fe_mods.cpp', 'fe_store.cpp', 'fe_randovania.inc', 'osk.cpp',
                                         'fe_saves.inc', 'fe_import.inc', 'fe_steam.cpp', 'fe_update.cpp', 'fe_update_linux.cpp',
                                         'fe_sys.cpp', 'fe_sys_linux.cpp')] + [os.path.join(UI, '..', 'cheats.c')]
MARKED = [os.path.join(UI, '..', *f.split('/')) for f in ('photo.c', 'gpu_gl.c', 'snxvk_glue.c', 'plugin/plugin.c', 'save_guard.inc')]
# language files: code -> (C identifier, ui::UiLang name). Order = the UiLang enum after LANG_EN
LANGS = [('ja', 'ja'), ('fr', 'fr'), ('de', 'de'), ('it', 'it'), ('es', 'es'), ('es_419', 'es_419'), ('zh_hans', 'zh_hans'),
         ('ko', 'ko'), ('nl', 'nl'), ('pt_br', 'pt_br'), ('ru', 'ru'), ('zh_hant', 'zh_hant')]
# Latin American Spanish: es.po with these words changed (a separate es_419.po wins where it has a text)
ES_419 = [(r'\bmandos\b', 'controles'), (r'\bMandos\b', 'Controles'), (r'\bMANDOS\b', 'CONTROLES'),
          (r'\bmando\b', 'control'), (r'\bMando\b', 'Control'), (r'\bMANDO\b', 'CONTROL'),
          (r'\bvídeos\b', 'videos'), (r'\bvídeo\b', 'video'), (r'\bVídeos\b', 'Videos'), (r'\bVídeo\b', 'Video'),
          (r'\bVÍDEOS\b', 'VIDEOS'), (r'\bVÍDEO\b', 'VIDEO'), (r'\bordenador\b', 'computadora'), (r'\barchivo de ajustes\b', 'archivo de configuración'),
          (r'\bratón\b', 'mouse'), (r'\bRatón\b', 'Mouse'), (r'\bRATÓN\b', 'MOUSE'),
          (r'\bpulsaciones\b', 'presiones'), (r'\bpulsación\b', 'presión'), (r'\bPULSACIÓN\b', 'PRESIÓN'),
          (r'\bpulsar\b', 'presionar'), (r'\bPulsar\b', 'Presionar'), (r'\bpulsa\b', 'presiona'), (r'\bPulsa\b', 'Presiona'),
          (r'\bpulsado\b', 'presionado'), (r'\bpulsada\b', 'presionada'), (r'\bpulse\b', 'presione'),
          (r'\bañadir\b', 'agregar'), (r'\bAñadir\b', 'Agregar'), (r'\bAÑADIR\b', 'AGREGAR'), (r'\bañade\b', 'agrega'), (r'\bAñade\b', 'Agrega'),
          (r'\bañadido\b', 'agregado'), (r'\bAñadido\b', 'Agregado'), (r'\bañadidos\b', 'agregados'), (r'\bañadas\b', 'agregues'), (r'\bañádelo\b', 'agrégalo'),
          (r'\bIntro\b', 'Enter')]


def fnv1a(b):
    h = 0x811C9DC5
    for c in b:
        h = ((h ^ c) * 0x01000193) & 0xFFFFFFFF
    return h


def c_unescape(s):
    out = bytearray(); i = 0
    while i < len(s):
        c = s[i]
        if c != '\\':
            out += c.encode('utf-8'); i += 1; continue
        n = s[i + 1]
        if n == 'x':
            j = i + 2
            while j < len(s) and s[j] in '0123456789abcdefABCDEF': j += 1
            out.append(int(s[i + 2:j], 16) & 0xFF); i = j; continue
        if n in '01234567':
            j = i + 1
            while j < len(s) and j < i + 4 and s[j] in '01234567': j += 1
            out.append(int(s[i + 1:j], 8) & 0xFF); i = j; continue
        out += {'n': b'\n', 't': b'\t', 'r': b'\r', '"': b'"', "'": b"'", '\\': b'\\', '?': b'?', 'a': b'\a', '0': b'\0'}.get(n, n.encode())
        i += 2
    return bytes(out)


def strip_comments(src):
    # keeps string literals, blanks out // and /* */ comments
    out = []; i = 0; n = len(src)
    while i < n:
        c = src[i]
        if c == '"':
            j = i + 1
            while j < n and src[j] != '"':
                j += 2 if src[j] == '\\' else 1
            out.append(src[i:j + 1]); i = j + 1
        elif c == "'":
            j = i + 1
            while j < n and src[j] != "'":
                j += 2 if src[j] == '\\' else 1
            out.append(src[i:j + 1]); i = j + 1
        elif src.startswith('//', i):
            j = src.find('\n', i); j = n if j < 0 else j; i = j
        elif src.startswith('/*', i):
            j = src.find('*/', i + 2); j = n if j < 0 else j + 2; out.append(' ' * 0); i = j
        else:
            out.append(c); i += 1
    return ''.join(out)


LIT = re.compile(r'(?:u8|L)?"((?:[^"\\\n]|\\.)*)"((?:\s*(?:u8|L)?"(?:[^"\\\n]|\\.)*")*)')
SKIP_CALL = re.compile(r'(getenv|_wgetenv|fprintf|logf_|printf|snprintf|g_ini\.get|ini\.get|settings_get|settings_cli\w*|settings_queue|find_option|'
                       r'strcmp|_stricmp|strncmp|_strnicmp|env|fopen|ufopen|dlsym|dlopen|backend_gl_proc|glXGetProcAddressARB|XInternAtom|'
                       r'Begin|BeginChild|PushID|set|get|getb|val|change|change_display|opt_row|draw_opt|join|has|InvisibleButton|ui_button|'
                       r'GetProcAddress|LoadLibrary\w*|_putenv|SetEnvironmentVariableA|ShellExecuteW|open_in_explorer|open_in_notepad|'
                       r'perror|fputs|puts|setenv|unsetenv|wide|is_display_key|find)\s*\(\s*$')

MARK = re.compile(r'(?<![\w.])(?:tr\(\s*|BK_T\(\s*|ov_notice\((?:[^";]*[?:]\s*)?|sizeof g_flash,\s*)$')   # MARKED: what stands before a shown text


def literals(path):
    src = strip_comments(open(path, encoding='utf-8', errors='replace').read())
    for m in LIT.finditer(src):
        if src[m.start() - 1:m.start()] == "'":
            continue
        prev = src[max(0, m.start() - 60):m.start()]
        if path in MARKED and not MARK.search(prev): continue
        if SKIP_CALL.search(prev) or re.search(r'#\s*include\s*$', prev):
            continue
        parts = [m.group(1)] + re.findall(r'(?:u8|L)?"((?:[^"\\\n]|\\.)*)"', m.group(2))
        yield b''.join(c_unescape(x) for x in parts).decode('utf-8', 'replace'), src.count('\n', 0, m.start()) + 1, re.search(r'\bT\(\s*$', prev)   # T("automatic"): shown, though it looks like a key


def is_ui_text(s):
    if not re.search(r'[A-Za-z]', s): return False
    if s.startswith('##') or s.startswith('SWR_') or '##' in s: return False
    if re.search('[\x00-\x1f\ufffd]', s) or re.search(r'\w=%|^(cheats|watch|menu|front end):', s): return False   # logs, test output, file signatures
    if re.fullmatch(r'[a-z0-9_.:+\-/ ]+', s) and ' ' not in s: return False   # keys and values
    if re.fullmatch(r'(?:[0-9A-Fa-f]{6}|0123456789\w*|#?(?:%0?\d*[sdX])+)', s): return False   # colour codes
    if re.search(r'https?://|\.(ttf|ttc|otf|dll|so|exe|txt|ini|json|zip|bin|log|ppm|py)\b|[\\/]\w+[\\/]', s) and ' ' not in s: return False
    if re.fullmatch(r'%[-0-9.]*[a-z]+.*', s) and not re.search(r'[A-Za-z]{3}', re.sub(r'%[-0-9.]*[a-z]+', '', s)): return False
    if ' ' not in s and (re.fullmatch(r'_\w+', s) or s.startswith('/') or re.search(r'[&=\[\]]', s)): return False   # GameBanana's JSON keys, URL parts, HTML entities
    return True


def po_quote(s):
    s = s.replace('\\', '\\\\').replace('"', '\\"').replace('\n', '\\n').replace('\t', '\\t')
    return '"' + s + '"'


def po_unquote(s):
    return re.sub(r'\\(.)', lambda m: {'n': '\n', 't': '\t'}.get(m.group(1), m.group(1)), s)   # in one pass: the t of "\\tar" is no tab


def read_po(path):
    entries = {}; order = []; cur = None; field = None
    def flush():
        if cur is not None and cur['id'] != '':
            entries[cur['id']] = cur['str']; order.append(cur['id'])
    for line in open(path, encoding='utf-8'):
        line = line.rstrip('\n')
        if line.startswith('msgid '):
            flush(); cur = {'id': '', 'str': ''}; field = 'id'; line = line[6:]
        elif line.startswith('msgstr '):
            field = 'str'; line = line[7:]
        elif not line.startswith('"'):
            continue
        if cur is None: continue
        m = re.fullmatch(r'"(.*)"', line.strip())
        if m: cur[field] += po_unquote(m.group(1))
    flush()
    return entries, order


def write_po(path, ids, old, header, refs):
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write(header)
        for i in ids:
            if refs.get(i): f.write('#: ' + ' '.join(refs[i][:3]) + '\n')
            f.write('msgid ' + po_quote(i) + '\nmsgstr ' + po_quote(old.get(i, '')) + '\n\n')


def catalog():
    ignore = set()
    ig = os.path.join(HERE, 'ignore.txt')
    if os.path.exists(ig):
        for l in open(ig, encoding='utf-8'):
            l = l.rstrip('\n')
            if l and not (l == '#' or l.startswith('# ')): ignore.add(po_unquote(l))
    ids = []; refs = {}
    for p in SOURCES + MARKED:
        for s, line, shown in literals(p):
            if s in ignore or not (is_ui_text(s) or shown): continue
            if s not in refs: ids.append(s); refs[s] = []
            refs[s].append('%s:%d' % (os.path.basename(p), line))
    for s, line in achievement_texts():
        if s not in refs: ids.append(s); refs[s] = []
        refs[s].append('achievements.def:%d' % line)
    return ids, refs


def achievement_texts():
    """titles and descriptions of ../achievements.def: ACH("id", KIND, points, hidden, "event", "title", "description", ..."""
    src = open(os.path.join(UI, '..', 'achievements.def'), encoding='utf-8').read()
    for m in re.finditer(r'^ACH\("[^"]*", (\w+), \d+, \d, "[^"]*", "([^"]*)", "([^"]*)", "([^"]*)"', src, re.M):
        yield m.group(2), src.count('\n', 0, m.start()) + 1
        yield m.group(3), src.count('\n', 0, m.start()) + 1
        if m.group(1) == 'BOSS' and m.group(4): yield m.group(4), src.count('\n', 0, m.start()) + 1   # bosses have names of their own in each language; areas don't


def specs(s):
    return re.findall(r'%[-+#0]*\d*(?:\.\d+)?(?:ll|l|h|z)?[a-zA-Z%]', s)


def cmd_extract():
    ids, refs = catalog()
    head = '# Metroid Dread PC: Play screen and in-game menu texts. Made by lang_tool.py extract; do not edit by hand.\nmsgid ""\nmsgstr "Content-Type: text/plain; charset=UTF-8\\n"\n\n'
    write_po(os.path.join(HERE, 'template.pot'), ids, {}, head, refs)
    for code, _ in LANGS:
        p = os.path.join(HERE, code + '.po')
        if not os.path.exists(p): continue
        old, _ = read_po(p)
        h = open(p, encoding='utf-8').read().split('\nmsgid ', 1)[0] + '\n'
        h = re.sub(r'\n+$', '\n', h) + '\nmsgid ""\nmsgstr "Content-Type: text/plain; charset=UTF-8\\n"\n\n' if 'msgid ""' not in h else open(p, encoding='utf-8').read().split('msgstr "Content-Type', 1)[0] + 'msgstr "Content-Type: text/plain; charset=UTF-8\\n"\n\n'
        gone = [k for k in old if k not in refs and old[k]]
        write_po(p, ids, old, h, refs)
        if gone: print('%s: %d translations no longer used (removed)' % (code, len(gone)))
    print('%d texts' % len(ids))


def c_str(s):
    b = s.encode('utf-8'); out = '"'
    for i, c in enumerate(b):
        if c == 0x22: out += '\\"'
        elif c == 0x5C: out += '\\\\'
        elif c == 0x0A: out += '\\n'
        elif 0x20 <= c < 0x7F:
            # a hex escape swallows following hex digits: split the literal there
            if out.endswith('"') is False and re.search(r'\\x[0-9A-F]{2}$', out) and chr(c) in '0123456789abcdefABCDEF': out += '""'
            out += chr(c)
        else: out += '\\x%02X' % c
    return out + '"'


def cmd_build():
    ids, refs = catalog(); known = set(ids); errors = 0
    seen = {}
    for i in ids:
        h = fnv1a(i.encode('utf-8'))
        if h in seen and seen[h] != i: print('hash collision: %r / %r' % (seen[h], i)); errors += 1
        seen[h] = i
    tables = {}
    for code, _ in LANGS:
        p = os.path.join(HERE, code + '.po'); t = {}
        if code == 'es_419':
            es, _ = read_po(os.path.join(HERE, 'es.po')) if os.path.exists(os.path.join(HERE, 'es.po')) else ({}, [])
            for k, v in es.items():
                w = v
                for a, b in ES_419: w = re.sub(a, b, w)
                if v and w != v: t[k] = w
        if os.path.exists(p):
            e, _ = read_po(p); t.update({k: v for k, v in e.items() if v})
        for k, v in list(t.items()):
            if k not in known: del t[k]; continue
            if v == k: del t[k]; continue
            if specs(k) != specs(v):
                print('%s: placeholders differ: %r -> %r' % (code, k, v)); errors += 1; del t[k]
        tables[code] = t
    with open(os.path.join(UI, 'lang_tables.inc'), 'w', encoding='utf-8', newline='\n') as f:
        f.write('// Made by lang/lang_tool.py build from lang/*.po: do not edit by hand. {FNV-1a hash of the English text, translation}\n')
        for code, _ in LANGS:
            rows = sorted((fnv1a(k.encode('utf-8')), v) for k, v in tables[code].items())
            f.write('static const LangEntry LT_%s[] = {\n' % code.upper())
            for h, v in rows: f.write('    {0x%08Xu, %s},\n' % (h, c_str(v)))
            if not rows: f.write('    {0u, ""},\n')
            f.write('};\n')
        f.write('static const struct { const LangEntry* e; int n; } LANG_TABLES[] = {\n')
        for code, _ in LANGS:
            n = len(tables[code]); f.write('    {LT_%s, %d},\n' % (code.upper(), n))
        f.write('};\n')
    for code, _ in LANGS: print('%-8s %4d / %d' % (code, len(tables[code]), len(ids)))
    if errors: print('%d errors' % errors); sys.exit(1)


def cmd_status():
    ids, _ = catalog()
    for code, _ in LANGS:
        p = os.path.join(HERE, code + '.po')
        e = read_po(p)[0] if os.path.exists(p) else {}
        miss = [i for i in ids if not e.get(i)]
        print('%-8s %4d / %d translated' % (code, len(ids) - len(miss), len(ids)))
        if len(sys.argv) > 2 and sys.argv[2] == code:
            for m in miss: print('   ', repr(m))


if __name__ == '__main__':
    {'extract': cmd_extract, 'build': cmd_build, 'status': cmd_status}.get(sys.argv[1] if len(sys.argv) > 1 else '', lambda: print(__doc__))()
