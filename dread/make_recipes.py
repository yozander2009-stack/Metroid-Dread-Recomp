"""make_recipes.py ROMFS PROGRAMS [OUTDIR]: adds the pipelines the game's own materials and models ask for to the Native
Vulkan recipe lists (pipeline_recipes_shipped.bin, pipeline_recipes_layouts.bin, here or in OUTDIR).

Recorded lists only know the rooms a recording went through. The rest follows from the game's files:
- a material (MSUR, .bsmat) names a shader file, a pass and a blend state. A shader file's first vertex and first
  fragment program are the ones its passes draw with, and each pass has fixed render targets, so the material decides the
  pipeline (290 of the 314 recorded material pipelines come out byte for byte; the others are effects and dissolves that
  blend in another way than their material says, added below or recorded);
- a model's mesh (MMDL) lists its vertex streams, and the vertex program's header the attributes it reads: together the
  vertex layout, which a device without dynamic vertex input keeps in the pipeline.

ROMFS     the game's RomFS folder (2.1.0), read only
PROGRAMS  "Metroid Dread.vkshipped" of a run with Native Vulkan (vulkan_native/shader_cache): the program hashes and
          lengths as this renderer keys them, so nothing here has to follow the shader hash
The lists hold hashes and pipeline settings, no shader and no other game data. Run it again when RC_MAGIC, PipeKey or the
shader hash of runtime/snxvk/src_new/nx/gpu/vk/pipeline.c change (after recording the lists anew)."""
import collections, os, struct, sys
from multiprocessing import Pool

HERE = os.path.dirname(os.path.abspath(__file__))
MAGIC, KEY, SHADERS = 0x31434552524B5653, 1160, 208  # RC_MAGIC, sizeof(PipeKey), a Recipe before its key
REC = SHADERS + KEY
# offsets in a PipeKey: vertex layout, colour targets, blend states
VI, ATTR, BIND, COLOR, BLEND = 56, 64, 576, 840, 884
R8G8B8A8, RG11B10, R32, RG16 = 37, 122, 100, 83  # VkFormat
GBUFFER, DECALS, FORWARD, BLENDED, UI = (37, 37, 37, 100, 122, 122), (37, 37, 37, 122), (122, 100), (122,), (37,)
NO_BLEND = (0,) * 7
RG32F, RGB32F, RGBA32F = 103, 106, 109
LOCATION = {0: 0, 1: 4, 2: 1, 3: 2, 4: 3, 5: 5, 6: 6, 7: 7, 8: 8}  # a mesh stream's semantic: the attribute it feeds
FORMAT = {2: RG32F, 3: RGB32F, 4: RGBA32F}
ANY = {0: (RGB32F, 0, 12), 1: (RG32F, 0, 8), 4: (RGB32F, 0, 12), 5: (RGBA32F, 0, 16), 6: (RGBA32F, 0, 16),
       7: (RGBA32F, 0, 16), 8: (RGBA32F, 0, 16)}  # the streams most models have (few have a second UV set)
PARTICLE = {0: (RGB32F, 0, 36), 1: (RG32F, 0, 36), 5: (RGBA32F, 0, 36)}
INSTANCE = {n: (RGBA32F, 1, 48) for n in (13, 14, 15)}  # the instance's matrix


def cstr(b, p):
    return b[p:b.index(0, p, p + 400)].decode("ascii")


def find_all(b, what):
    p = b.find(what)
    while p >= 0:
        yield p
        p = b.find(what, p + 4)


def material(b, p):
    """(name, (shader file, pass, state)) of the MSUR at p; state: from the shader's path to the parameters"""
    name = cstr(b, p + 8)
    q = p + 8 + len(name) + 1
    kind = struct.unpack_from("<I", b, q)[0]
    path = cstr(b, q + 8)
    if not path.lower().startswith("system/shd/"):
        raise ValueError(path)
    q += 8 + len(path) + 1
    return name.lower(), (path[11:].lower().replace(".bshdat", ""), kind, b[q:q + 0x55])


def linked(b, node):
    while node:
        item, node = struct.unpack_from("<2Q", b, node)
        if item:
            yield item


def package(path):
    """the materials of a package or a .bsmat and, per material, the stream sets of the meshes that use it"""
    b = open(path, "rb").read()
    mats, meshes = {}, set()
    for p in find_all(b, b"MSUR"):
        try:
            n, m = material(b, p)
            mats[n] = m
        except (ValueError, UnicodeDecodeError, struct.error):
            pass
    for p in find_all(b, b"MMDL"):
        d = b[p:p + 0x40000]
        try:
            for info in linked(d, struct.unpack_from("<5Q", d, 8)[4]):
                mesh, mat = struct.unpack_from("<2Q", d, info)
                v = struct.unpack_from("<Q", d, mesh + 0x58)[0]
                streams = tuple(sorted(struct.unpack_from("<I4x2H", d, v + 0x28 + 16 * i)[::2]
                                       for i in range(struct.unpack_from("<I", d, v + 0x20)[0])))
                for q in struct.unpack_from("<3Q", d, mat):
                    if 0 < q < len(d) and d[q:q + 1].isalnum() and cstr(d, q).lower().endswith(".bsmat"):
                        meshes.add((os.path.basename(cstr(d, q)).lower()[:-6], streams))
                        break
        except (ValueError, UnicodeDecodeError, struct.error):
            pass  # a model without meshes
    return list(mats.values()), {(mats.get(n), n, s) for n, s in meshes}


def programs(path):
    """{hash: (qh, qh_a, stage, len, len_a, clip)} of a .vkshipped file (pipeline_file.c)"""
    b = open(path, "rb").read()
    if b[:8] != b"SNXVKSH\n":
        sys.exit(path + ": not a file of translated shaders")
    at, out = (16 + struct.unpack_from("<I", b, 12)[0] + 7) & ~7, {}
    while len(b) - at >= 16:
        kind, n = struct.unpack_from("<2I", b, at)
        if kind == 1:
            h, qh, qa, stage, size, size_a = struct.unpack_from("<3Q3I", b, at + 16)
            out[h] = (qh, qa, stage, size, size_a, struct.unpack_from("<I", b, at + 16 + 48 + 24)[0])
        at += 16 + n
    return out


def shader_file(job):
    """(name, its first vertex and fragment programs' hashes, the vertex program's attributes)"""
    path, by_len = job
    b, found = open(path, "rb").read(), []
    for p in find_all(b, b"\x78\x56\x34\x12"):
        s = p + 0x30
        w = struct.unpack_from("<I", b, s)[0] if s + 80 <= len(b) else 0
        if (w & 31) not in (1, 2) or (w >> 10 & 15) not in (1, 5):
            continue
        h, hit = 1469598103934665603, 0
        for n, c in enumerate(b[s:s + max(by_len)], 1):
            h = (h ^ c) * 1099511628211 & 0xFFFFFFFFFFFFFFFF
            if h in by_len.get(n, ()):
                hit = h
                break
        found.append((w >> 10 & 15, hit, s))
        if len(found) == 2:
            break
    if [f[0] for f in found] != [1, 5] or not all(f[1] for f in found):
        return os.path.basename(path)[:-7].lower(), None, ()
    m = b[found[0][2] + 24:found[0][2] + 40]
    return os.path.basename(path)[:-7].lower(), (found[0][1], found[1][1]), tuple(a for a in range(32) if m[a // 2] >> a % 2 * 4 & 15)


def with_layout(key, layout):
    k = bytearray(key)
    k[VI:COLOR] = bytes(COLOR - VI)
    if layout:
        struct.pack_into("<2I", k, VI, len(layout[0]), len(layout[1]))
        for i, a in enumerate(layout[0]):
            struct.pack_into("<4I", k, ATTR + 16 * i, *a)
        for i, b in enumerate(layout[1]):
            struct.pack_into("<2I", k, BIND + 8 * i, *b)
    return bytes(k)


def layout_of(r):
    n, m = struct.unpack_from("<2I", r, SHADERS + VI)
    return (tuple(struct.unpack_from("<4I", r, SHADERS + ATTR + 16 * i) for i in range(n)),
            tuple(struct.unpack_from("<2I", r, SHADERS + BIND + 8 * i) for i in range(m)))


def with_state(key, targets, blend, mask):
    k = bytearray(with_layout(key, None))
    struct.pack_into("<9I", k, COLOR, len(targets), *targets, *([0] * (8 - len(targets))))
    k[BLEND:BLEND + 256] = bytes(256)
    for i in range(len(targets)):
        struct.pack_into("<8I", k, BLEND + 32 * i, *blend, mask)
    return bytes(k)


def states(kind, state, on_mesh):
    """the (targets, blend, write mask)s a pass draws a material with"""
    on, src, dst, alpha_test = state[0], *struct.unpack_from("<2I", state, 5), state[46]
    blend = (1, src, dst, 0, src, dst, 0) if on else NO_BLEND
    if kind == 1 and on:
        return [(DECALS, blend, 7)]
    if kind == 1:
        return [(GBUFFER, NO_BLEND, 15)] + ([(UI, NO_BLEND, 0)] if alpha_test else [])  # a dissolve's depth pass
    if kind == 16:
        return [(FORWARD, blend, 15)]
    if kind == 8:  # an effect sets additive or alpha blending itself
        other = [(BLENDED, (1, 6, d, 0, 6, d, 0), 15) for d in (1, 7)] if on and not on_mesh else []
        return [(BLENDED, blend, 15)] + [o for o in other if o[1] != blend]
    return []


def layouts(attrs, fed):
    """an attribute a stream feeds has a binding of its own, the others share one constant value's"""
    at, bind, const = [], [], None
    for a in attrs:
        if a in fed:
            at.append((a, len(bind), fed[a][0], 0))
            bind.append(fed[a][1:])
        else:
            if const is None:
                const = len(bind)
                bind.append((0, 0))
            at.append((a, const, RGBA32F, 0))
    return tuple(at), tuple(bind)


def with_colour(layout):
    """the layout with a lone constant attribute (a colour) read from a buffer instead"""
    at, bind = layout
    used = [a[1] for a in at]
    for i, (rate, stride) in enumerate(bind):
        if not rate and not stride and used.count(i) == 1:
            yield at, bind[:i] + ((0, 16),) + bind[i + 1:]


def read(path):
    b = open(path, "rb").read()
    magic, key, n = struct.unpack_from("<QII", b)
    if magic != MAGIC or key != KEY or len(b) != 16 + n * REC:
        sys.exit(path + ": not a recipe list of this layout (see RC_MAGIC and PipeKey in pipeline.c)")
    return [b[16 + REC * i:16 + REC * (i + 1)] for i in range(n)]


def write(path, recipes):
    with open(path, "wb") as f:
        f.write(struct.pack("<QII", MAGIC, KEY, len(recipes)) + b"".join(recipes))


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    romfs, prog, out = sys.argv[1], programs(sys.argv[2]), sys.argv[3] if len(sys.argv) > 3 else HERE
    by_len = collections.defaultdict(set)
    for h, v in prog.items():
        by_len[v[3]].add(h)
    shd = os.path.join(romfs, "system", "shd")
    packs = [os.path.join(d, f) for d, _, fs in os.walk(os.path.join(romfs, "packs")) for f in fs if f.endswith(".pkg")]
    surfaces = os.path.join(romfs, "system", "engine", "surfaces")  # materials effects name, one file each
    packs += [os.path.join(surfaces, f) for f in sorted(os.listdir(surfaces)) if f.endswith(".bsmat")]
    pair, attrs, mats, meshes = {}, {}, set(), collections.defaultdict(set)
    with Pool(min(6, os.cpu_count() or 1)) as pool:
        for n, p, a in pool.imap_unordered(shader_file, [(os.path.join(shd, f), dict(by_len)) for f in sorted(os.listdir(shd))], 8):
            if p:
                pair[n] = p
                attrs[p[0]] = a
        for m, s in pool.imap_unordered(package, packs):
            mats.update(m)
            for mat, name, streams in s:
                meshes[mat if mat else name].add(streams)
    ship, lay = read(os.path.join(HERE, "pipeline_recipes_shipped.bin")), read(os.path.join(HERE, "pipeline_recipes_layouts.bin"))
    ids = lambda r: (struct.unpack_from("<Q", r)[0], struct.unpack_from("<Q", r, 160)[0])
    # the fields no material changes (depth target, provoking vertex, fill): any recorded blended pipeline's
    base = next(r[SHADERS:] for r in ship if struct.unpack_from("<2I", r, SHADERS + COLOR) == (1, RG11B10)
                and struct.unpack_from("<2I", r, SHADERS + COLOR + 36) == (129, 129))
    base = base[:44] + struct.pack("<3I", 3, 0, 0)[:12] + base[VI:]
    on_mesh = {k[0] if isinstance(k, tuple) else k for k in meshes}
    want = {}
    for m in sorted(mats):
        if m[0] in pair:
            for targets, blend, mask in states(m[1], m[2], m[0] in on_mesh):
                want.setdefault((pair[m[0]], with_state(base, targets, blend, mask)), []).append(m)

    def recipe(p, key):
        r = bytearray(SHADERS)
        for i, h in ((0, p[0]), (4, p[1])):
            v = prog[h]
            struct.pack_into("<3Q4I", r, 40 * i, h, v[0], v[1], v[3], v[4], v[2], v[5])
        struct.pack_into("<I", r, 200, 0x11)
        return bytes(r) + key

    have = {(ids(r), r[SHADERS:]) for r in ship}
    more = [recipe(*w) for w in want if w not in have]
    seen, lay_more = {(ids(r), r[SHADERS:]) for r in lay}, []
    known, by_vs = {ids(r) for r in lay}, collections.defaultdict(set)
    for r in lay:
        by_vs[ids(r)[0]].add(layout_of(r))
    for (p, key), src in want.items():
        found = set()
        for m in src:
            sets = meshes.get(m, set()) | meshes.get(m[0], set()) or {
                s for k, v in meshes.items() if m[1] != 8 and isinstance(k, tuple) and k[0] == m[0] for s in v}
            a = attrs[p[0]]
            for s in sets:
                fed = {LOCATION[x]: (FORMAT[n], 0, 4 * n) for x, n in s if x in LOCATION and n in FORMAT and LOCATION[x] in a}
                found.add(layouts(a, fed))
                if 13 in a:
                    found.add(layouts(a, {**fed, **INSTANCE}))
            if m[1] == 8 or m not in meshes:  # an effect can draw it as particles or on a mesh
                found.add(layouts(a, PARTICLE))
                found.add(layouts(a, {x: ANY[x] for x in PARTICLE}))
            if m not in meshes:  # no model names it: the game puts it on any, rigid or skinned (damage, dissolves)
                fed = {x: ANY[x] for x in a if x in ANY}
                found.add(layouts(a, fed))
                found.add(layouts(a, {x: f for x, f in fed.items() if x not in (6, 7)}))
        if p not in known:  # rc_add_layouts takes the vertex program's other layouts only for a pair without any
            found |= by_vs[p[0]]
        for x in sorted(found):
            k = with_layout(key, x)
            if (p, k) not in seen:
                seen.add((p, k))
                lay_more.append(recipe(p, k))
    for r in lay + lay_more[:]:
        for x in with_colour(layout_of(r)):
            k = with_layout(r[SHADERS:], x)
            if (ids(r), k) not in seen:
                seen.add((ids(r), k))
                lay_more.append(r[:SHADERS] + k)
    print("%d shader files, %d materials, %d pipelines: %d were known, %d new; %d new with a vertex layout"
          % (len(pair), len(mats), len(want), len(want) - len(more), len(more), len(lay_more)))
    write(os.path.join(out, "pipeline_recipes_shipped.bin"), ship + more)
    write(os.path.join(out, "pipeline_recipes_layouts.bin"), lay + lay_more)


if __name__ == "__main__":
    main()
