"""Guest hooks for plugins (runtime/plugin/swr_plugin.h): weave the hook points that installed mods declare in their
mod.json into the generated code, after the verified patches and Randovania.

Every mod folder in <game>_data/mods/ with a mod.json "hooks" list counts, enabled or not: the runtime fills a hook only
for an enabled mod's plugin, so turning a mod on or off needs no rebuild. The list of hooks is part of setup's
generation key, so installing a mod with hooks (or changing them) regenerates the code.

  "hooks": [ { "name": "frame", "kind": "label", "at": "0x8006A60" },
             { "name": "canfire", "kind": "call", "at": "0x8853C74" } ]

label: at the block label L_<at> (a function entry, a branch target or the instruction after a call):
         if the hook returns non-zero, the guest function returns.
call:  around the call instruction at <at> (its generated line sets c->x[30] = at + 4): non-zero skips the call.

The code DLL exports swr_hook_fn[] (the runtime fills it) and swr_hook_names[] ("<mod>/<name>", 0-terminated).
Fails closed: a hook that matches nothing stops setup with the mod's name, nothing half-applied is kept.
"""
import json, os, re

MAX_HOOKS = 256
DECL = ('/* plugin hooks (dread/plugin_hooks.py) */\n'
        'extern int (*swr_hook_fn[])(CPU*);\n'
        '#define SWR_HOOK(i) (swr_hook_fn[i] && swr_hook_fn[i](c))\n')
_NAME = re.compile(r'^[A-Za-z0-9_.-]{1,48}$')


class HookError(Exception):
    pass


def collect(data_dir, log=lambda s: None):
    """The hooks of every mod in <data_dir>/mods (sorted by mod, then name): [{mod, name, kind, at}]. Only a mod.json
    that mentions "hooks" can stop setup (the same test as hooked_mods and the front end): any other one that can't be
    read is only logged"""
    out = []
    root = os.path.join(data_dir, 'mods')
    if not os.path.isdir(root):
        return out
    for mod in sorted(os.listdir(root)):
        mj = os.path.join(root, mod, 'mod.json')
        if not os.path.isfile(mj):
            continue
        raw = b''
        try:
            with open(mj, 'rb') as f:
                raw = f.read()
            spec = json.loads(raw.decode('utf-8-sig'))   # -sig: Notepad and others save a BOM
            if not isinstance(spec, dict):
                raise ValueError('it must be one object: { ... }')
        except (OSError, ValueError, RecursionError) as e:
            if b'"hooks"' in raw:
                raise HookError('The mod "%s" has an unreadable mod.json (%s). Correct the file, or remove the mod from the '
                                'mods folder.' % (mod, e))
            log('Warning: the mod "%s" has an unreadable mod.json (%s): setup goes on without it.' % (mod, e))
            continue
        hooks = spec.get('hooks') or []
        if not isinstance(hooks, list):
            raise HookError('The mod "%s": "hooks" in mod.json must be a list.' % mod)
        if hooks and not _NAME.match(mod):   # the folder name goes into the generated C code (swr_hook_names)
            raise HookError('The mod folder "%s" has hooks, so its name may only use letters, digits, "_", "-" and "." '
                            '(at most 48). Rename the folder.' % mod)
        seen = set()
        for h in hooks:
            if not isinstance(h, dict):
                raise HookError('The mod "%s": each entry of "hooks" in mod.json must be an object with "name", "kind" and '
                                '"at", not %.60r.' % (mod, h))
            name, kind, at = h.get('name'), h.get('kind', 'label'), h.get('at')
            if not isinstance(name, str) or not _NAME.match(name) or name in seen:
                raise HookError('The mod "%s" has a hook with a missing, invalid or repeated name: %r.' % (mod, name))
            if kind not in ('label', 'call'):
                raise HookError('The mod "%s", hook "%s": kind must be "label" or "call".' % (mod, name))
            try:
                addr = int(at, 16) if isinstance(at, str) else int(at)
            except (TypeError, ValueError, OverflowError):
                raise HookError('The mod "%s", hook "%s": "at" must be a guest address such as "0x8006A60".' % (mod, name))
            seen.add(name)
            out.append({'mod': mod, 'name': name, 'kind': kind, 'at': addr})
    if len(out) > MAX_HOOKS:
        raise HookError('Installed mods declare %d hooks; at most %d are supported.' % (len(out), MAX_HOOKS))
    return out


def key(hooks):
    """bytes for setup's generation key"""
    return json.dumps(hooks, sort_keys=True).encode()


def _fp_part(s):
    return ''.join(c if c.isascii() and (c.isalnum() or c in '_-.') else '_' for c in s)


def fingerprint(hooks):
    """the hook points woven into the game code, as setup.ok "hooks" records them: "mod/name:kind@ADDR;" for each hook
    of collect(). The front end makes the same string from the installed mods (fe_mods.cpp mod_hooks_fingerprint) and
    rebuilds only when it differs: a mod's other mod.json changes (version, options, text) need no rebuild"""
    return ''.join('%s/%s:%s@%X;' % (_fp_part(h['mod']), _fp_part(h['name']), h['kind'], h['at']) for h in hooks)


_FUNC = re.compile(r'^void F_([0-9A-F]+)\(CPU[^;\n]*\{', re.M)


def functions(text, spans):
    """the guest functions (addresses) of generated code that the character ranges [(first, end)] touch"""
    out = set()
    for m in _FUNC.finditer(text):
        end = text.find('\n}', m.end())
        if any(a < (end if end >= 0 else len(text)) and b > m.start() for a, b in spans):
            out.add(int(m.group(1), 16))
    return out


def _site(text, h):
    """the function a hook of this kind and address is in, or None"""
    p = text.find('\nL_%X:\n' % h['at'] if h['kind'] == 'label' else 'c->x[30]=%d;' % (h['at'] + 4))
    f = functions(text, [(p + 1, p + 2)]) if p >= 0 else ()
    return next(iter(f), None)


def _weave(text, index, h):
    """returns (text, matches)"""
    if h['kind'] == 'label':
        lab = '\nL_%X:\n' % h['at']
        n = text.count(lab)
        if n:
            text = text.replace(lab, lab + ' if(SWR_HOOK(%d)) { c->pc=c->x[30]; return; }\n' % index)
        return text, n
    ret = 'c->x[30]=%d;' % (h['at'] + 4)
    lines = text.split('\n')
    n = 0
    for i, line in enumerate(lines):
        if ret in line and ('CALLDYN' in line or re.search(r'\bF_[0-9A-F]+\(c,', line)):
            lines[i] = ' if(!SWR_HOOK(%d)) {%s }' % (index, line)
            n += 1
    return '\n'.join(lines), n


def apply(build, files, hooks, log, patched=()):
    """patched: the functions setup's own patches change (dread_setup.py apply_patches). A hook in one of them is woven as
    any other, and named in the log: it is the kind that can stop fitting when a new version changes that patch

    weave hooks into the generated files (paths), then add the tables to module.c. No hooks: nothing is changed, so
    the game code is the same as without plugin support (the runtime treats a code DLL without the tables as one with
    no hooks: plugin.c pl_hook)"""
    if not hooks:
        log('Plugin hooks: none')
        return
    module = next(f for f in files if os.path.basename(f) == 'module.c')
    found = [0] * len(hooks)
    woven = []   # (path, new content): written only once every hook has matched
    shared = []  # hooks in a function that setup patches too
    if hooks:
        for path in files:
            if path == module:
                continue
            raw = open(path, 'rb').read().decode('latin-1')
            crlf = '\r\n' in raw
            raw = raw.replace('\r\n', '\n')   # as setup's own patches (apply_patches)
            text = raw
            for i, h in enumerate(hooks):
                if h['kind'] == 'label' and ('L_%X:' % h['at']) not in text:
                    continue
                if h['kind'] == 'call' and ('c->x[30]=%d;' % (h['at'] + 4)) not in text:
                    continue
                f = _site(text, h) if patched else None
                if f in patched:
                    shared.append('%s/%s in F_%X' % (h['mod'], h['name'], f))
                text, n = _weave(text, i, h)
                found[i] += n
            if text != raw:
                text = text.replace('#include "cpu.h"\n', '#include "cpu.h"\n' + DECL, 1)
                if crlf:
                    text = text.replace('\n', '\r\n')
                woven.append((path, text.encode('latin-1')))
        missing = [h for h, n in zip(hooks, found) if not n]
        if missing:
            h = missing[0]
            raise HookError('The mod "%s" needs a hook at %X ("%s", %s) that is not in this game build. Update the mod, or '
                            'remove it from the mods folder.' % (h['mod'], h['at'], h['name'], h['kind']))
    for path, new in woven:
        with open(path, 'wb') as f:
            f.write(new)
    names = ''.join('"%s/%s",' % (h['mod'], h['name']) for h in hooks)
    tail = ('\n/* plugin hooks (dread/plugin_hooks.py): filled by the runtime */\n'
            'SWR_EXPORT int (*swr_hook_fn[%d])(CPU*);\n'
            'SWR_EXPORT const char* const swr_hook_names[] = {%s0};\n' % (MAX_HOOKS, names))
    with open(module, 'ab') as f:
        f.write(tail.encode('latin-1'))
    log('Plugin hooks: %d woven (%s)' % (len(hooks), ', '.join('%s/%s x%d' % (h['mod'], h['name'], n) for h, n in zip(hooks, found)) or 'none'))
    if shared:
        log('Plugin hooks: note for mod authors: %s. This version changes that function too, so the hook runs in the changed '
            'code and a later version may need another place for it' % ', '.join(shared))
