"""Compile our own Vulkan shaders (runtime/snxvk/src_new/nx/gpu/vk/shaders) with glslang 16.6.0 into the headers the
renderer includes: hdr_out.{vert,frag} -> hdr_spv.h (HDR / FXAA present pass), hdr_out.frag with SWR_PICTURE defined ->
hdr_pic_spv.h (the same pass with the picture step), flash.comp -> flash_spv.h (its flash damping), dlss_mv.{vert,frag} -> dlss_mv_spv.h
(DLSS motion vectors), shrink.frag -> shrink_spv.h (the frame shrunk to the window; its vertex shader is hdr_out's), tonemap_hdr.frag ->
tonemap_hdr_spv.h and, with SWR_TM_FX defined, tonemap_fx_spv.h (the game's two tone map passes); fsr1_fold.frag and, with
SWR_TM_HDR defined, fsr1_{easu,rcas}{,16}_hdr_spv.h (FSR 1 on that HDR).
glslang: GLSLANG=path, or on PATH, or third_party/glslang/bin.
Usage: gen_spv_headers.py [--check]   (--check: compile and compare with the headers, write nothing)"""
import os, re, shutil, struct, subprocess, sys, tempfile
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VK = os.path.join(ROOT, 'runtime', 'snxvk', 'src_new', 'nx', 'gpu', 'vk')
SH = os.path.join(VK, 'shaders')
GLSLANG = (os.environ.get('GLSLANG') or shutil.which('glslang')
           or os.path.join(ROOT, 'third_party', 'glslang', 'bin', 'glslang.exe'))
HEADERS = [('hdr_spv.h', 'hdr_out', 'g_hdr_out',
            '/* generated from hdr_out.vert / hdr_out.frag by glslang 16.6.0 (glslang -V); see work-profiler/gen_spv_headers.py */'),
           ('hdr_pic_spv.h', 'hdr_out', 'g_hdr_pic',
            '/* generated from hdr_out.frag with SWR_PICTURE defined by glslang 16.6.0 (glslang -V -DSWR_PICTURE); see work-profiler/gen_spv_headers.py */'),
           ('dlss_mv_spv.h', 'dlss_mv', 'g_dlss_mv',
            '/* generated from dlss_mv.vert / dlss_mv.frag by glslang 16.6.0 (glslang -V); see work-profiler/gen_spv_headers.py */'),
           ('shrink_spv.h', 'shrink', 'g_shrink',
            '/* generated from shaders/shrink.frag by glslang (glslang -V); see work-profiler/gen_spv_headers.py */'),
           ('up_spv.h', 'up', 'g_up',
            '/* generated from shaders/up.frag by glslang 16.6.0 (glslang -V); see work-profiler/gen_spv_headers.py */'),
           ('taa_spv.h', 'taa', 'g_taa',
            '/* generated from shaders/taa.frag by glslang 16.6.0 (glslang -V); see work-profiler/gen_spv_headers.py */')] + [
           ('%s_spv.h' % b, b, 'g_' + b, '/* generated from shaders/%s.%s by glslang 16.6.0 (glslang -V); see work-profiler/gen_spv_headers.py */' % (b, e))
           for b, e in (('ao_pre', 'comp'), ('ao_main', 'comp'), ('ao_den', 'comp'), ('ao_apply', 'frag'), ('room_fade', 'frag'), ('cam_mv', 'comp'), ('flash', 'comp'), ('rtao_cvt', 'comp'), ('rtao_trace', 'comp'), ('rtao_blur', 'comp'), ('rtao_up', 'comp'), ('fsr1_easu', 'frag'), ('fsr1_rcas', 'frag'), ('fsr1_fxaa', 'frag'), ('ov', 'frag'), ('tonemap_hdr', 'frag'), ('fsr1_fold', 'frag'))] + [
           ('fsr1_%s16_spv.h' % b, 'fsr1_' + b, 'g_fsr1_%s16' % b, '/* generated from shaders/fsr1_%s.frag with FSR_FP16 defined by glslang 16.6.0 (glslang -V -DFSR_FP16); see work-profiler/gen_spv_headers.py */' % b)
           for b in ('easu', 'rcas')] + [
           ('fsr1_%s%s_hdr_spv.h' % (b, h), 'fsr1_' + b, 'g_fsr1_%s%s_hdr' % (b, h), '/* generated from shaders/fsr1_%s.frag with %sSWR_TM_HDR defined by glslang 16.6.0 (glslang -V%s -DSWR_TM_HDR); see work-profiler/gen_spv_headers.py */' % (b, 'FSR_FP16 and ' if h else '', ' -DFSR_FP16' if h else ''))
           for b in ('easu', 'rcas') for h in ('', '16')] + [
            ('tonemap_fx_spv.h', 'tonemap_hdr', 'g_tonemap_fx',
             '/* generated from shaders/tonemap_hdr.frag with SWR_TM_FX defined by glslang 16.6.0 (glslang -V -DSWR_TM_FX); see work-profiler/gen_spv_headers.py */')]
STAGES = {'shrink': ('frag',), 'up': ('frag',), 'taa': ('frag',), 'ao_pre': ('comp',), 'ao_main': ('comp',), 'ao_den': ('comp',), 'ao_apply': ('frag',), 'room_fade': ('frag',), 'cam_mv': ('comp',), 'flash': ('comp',), 'rtao_cvt': ('comp',), 'rtao_trace': ('comp',), 'rtao_blur': ('comp',), 'rtao_up': ('comp',), 'fsr1_easu': ('frag',), 'fsr1_rcas': ('frag',), 'fsr1_fxaa': ('frag',), 'ov': ('frag',), 'tonemap_hdr': ('frag',), 'fsr1_fold': ('frag',)}   # the others have a vertex and a fragment shader
TARGET = {'rtao_trace': 'vulkan1.2'}   # ray queries need SPIR-V 1.4
VARIANTS = {'hdr_pic_spv.h': (('frag',), ('SWR_PICTURE',)), 'fsr1_easu16_spv.h': (('frag',), ('FSR_FP16',)), 'fsr1_rcas16_spv.h': (('frag',), ('FSR_FP16',)), 'tonemap_fx_spv.h': (('frag',), ('SWR_TM_FX',)),
            'fsr1_easu_hdr_spv.h': (('frag',), ('SWR_TM_HDR',)), 'fsr1_rcas_hdr_spv.h': (('frag',), ('SWR_TM_HDR',)),
            'fsr1_easu16_hdr_spv.h': (('frag',), ('FSR_FP16', 'SWR_TM_HDR')), 'fsr1_rcas16_hdr_spv.h': (('frag',), ('FSR_FP16', 'SWR_TM_HDR'))}   # header: (stages, defines), for a second build of a shader


def words(src, defines=()):
    env = TARGET.get(os.path.basename(src).split('.')[0])
    with tempfile.TemporaryDirectory() as t:
        out = os.path.join(t, 'o.spv')
        subprocess.run([GLSLANG, '-V'] + (['--target-env', env] if env else []) + ['-D' + d for d in defines] + [src, '-o', out],
                       check=True, capture_output=True)
        d = open(out, 'rb').read()
    return struct.unpack('<%dI' % (len(d) // 4), d)


def parse(path):   # the word arrays of an existing header, by name
    arrays, cur = {}, None
    for line in open(path):
        if line.startswith('static const unsigned int'):
            cur = line.split()[4].split('[')[0]; arrays[cur] = []
        elif cur and line.strip().startswith('0x'):
            arrays[cur] += [int(x, 16) for x in line.replace(',', ' ').split()]
    return arrays


def fsr_glsl():   # runtime/fsr/fsr1.glsl as the C string the OpenGL renderer compiles (the Vulkan shaders include the file)
    src = re.sub(r'/\*.*?\*/', '', open(os.path.join(ROOT, 'runtime', 'fsr', 'fsr1.glsl')).read(), flags=re.S)
    return ('/* generated from fsr1.glsl (AMD FSR 1, MIT: LICENSE-FSR1.txt); see work-profiler/gen_spv_headers.py */\n#define FSR1_GLSL \\\n'
            + ' \\\n'.join('  "%s\\n"' % l.rstrip() for l in src.splitlines() if l.strip()) + '\n')


def ssgi_glsl(n='ssgi'):   # runtime/ssgi/ssgi.glsl (and ssr/ssr.glsl) for the OpenGL renderer, the same way
    src = re.sub(r'/\*.*?\*/', '', open(os.path.join(ROOT, 'runtime', n, n + '.glsl')).read(), flags=re.S)
    return ('/* generated from %s.glsl; see work-profiler/gen_spv_headers.py */\n#define %s_GLSL \\\n' % (n, n.upper())
            + ' \\\n'.join('  "%s\\n"' % l.rstrip() for l in src.splitlines() if l.strip()) + '\n')


def ssgi_header(name='ssgi', passes=(1, 2, 3, 4, 5, 6), frag=5):   # vk/ssgi_spv.h: its six passes for the Vulkan renderer; ssr_spv.h the same way
    src, out = open(os.path.join(ROOT, 'runtime', name, name + '.glsl')).read(), ['/* generated from runtime/%s/%s.glsl by glslang 16.6.0; see work-profiler/gen_spv_headers.py */' % (name, name)]
    n = {}
    with tempfile.TemporaryDirectory() as t:
        for i in passes:
            f = os.path.join(t, 'p.' + ('frag' if i == frag else 'comp'))
            open(f, 'w').write('#version 450\n#define %s_PASS %d\n' % (name.upper(), i) + src)
            w = words(f); n[i] = len(w)
            out += ['static const unsigned int g_%s_%d[%d] = {' % (name, i, len(w))] + ['    ' + ','.join('0x%x' % x for x in w[j:j + 16]) + ',' for j in range(0, len(w), 16)] + ['};']
    out.append('static const struct { const unsigned int* code; unsigned int words; } g_%s_pass[%d] = {%s};' % (name, max(n) + 1, ', '.join('{g_%s_%d, %d}' % (name, i, n[i]) if i in n else '{0, 0}' for i in range(max(n) + 1))))
    return '\n'.join(out) + '\n'


FFX = os.path.join(ROOT, 'runtime', 'fsr', 'ffx-sdk-1.1.4')   # AMD FidelityFX SDK v1.1.4's FSR 3 upscaler shaders, unchanged files (MIT)
FFX_PASSES = ['prepare_inputs', 'luma_pyramid', 'shading_change_pyramid', 'shading_change', 'prepare_reactivity', 'luma_instability',
              'accumulate', 'accumulate_sharpen', 'rcas']
FFX_DEFS = ['FFX_GPU=1', 'FFX_GLSL=1', 'FFX_SPD_NO_WAVE_OPERATIONS=1', 'FFX_FSR3UPSCALER_OPTION_UPSAMPLE_SAMPLERS_USE_DATA_HALF=0',
            'FFX_FSR3UPSCALER_OPTION_ACCUMULATE_SAMPLERS_USE_DATA_HALF=0', 'FFX_FSR3UPSCALER_OPTION_REPROJECT_SAMPLERS_USE_DATA_HALF=1',
            'FFX_FSR3UPSCALER_OPTION_POSTPROCESSLOCKSTATUS_SAMPLERS_USE_DATA_HALF=0', 'FFX_FSR3UPSCALER_OPTION_UPSAMPLE_USE_LANCZOS_TYPE=2',
            'FFX_FSR3UPSCALER_OPTION_REPROJECT_USE_LANCZOS_TYPE=0', 'FFX_FSR3UPSCALER_OPTION_HDR_COLOR_INPUT=1',
            'FFX_FSR3UPSCALER_OPTION_LOW_RESOLUTION_MOTION_VECTORS=1', 'FFX_FSR3UPSCALER_OPTION_JITTERED_MOTION_VECTORS=0',
            'FFX_FSR3UPSCALER_OPTION_INVERTED_DEPTH=0']
# made in the copy the compiler reads: the samplers' bindings behind the resources', and the luma history's format as
# AMD's own code creates the image (its shader says rgba8, which is undefined on a GPU that goes by it)
FFX_EDITS = [('binding = 1000', 'binding = 20'), ('binding = 1001', 'binding = 21'),
             ('FSR3UPSCALER_BIND_UAV_LUMA_HISTORY, rgba8', 'FSR3UPSCALER_BIND_UAV_LUMA_HISTORY, rgba16f')]


def fsr3_header():
    """vk/fsr3_spv.h: every pass of the FSR 3 upscaler, in 32-bit math, and what
    each binds: names from the #defines in the pass (fsr3.c turns them into its images)."""
    out = ['/* generated from runtime/fsr/ffx-sdk-1.1.4 (AMD FidelityFX SDK v1.1.4, MIT) by glslang 16.6.0; see work-profiler/gen_spv_headers.py */']
    names, table = [], []
    with tempfile.TemporaryDirectory() as t:
        inc = os.path.join(t, 'ffx')
        shutil.copytree(FFX, inc)
        cb = os.path.join(inc, 'fsr3upscaler', 'ffx_fsr3upscaler_callbacks_glsl.h')
        s = open(cb, encoding='utf-8').read()
        for a, b in FFX_EDITS:
            assert a in s, a
            s = s.replace(a, b)
        open(cb, 'w', encoding='utf-8').write(s)
        for p in FFX_PASSES:
            f = os.path.join(inc, 'passes', 'ffx_fsr3upscaler_%s_pass.glsl' % p.replace('_sharpen', ''))
            binds = []
            for m in re.finditer(r'#define FSR3UPSCALER_BIND_(\w+)\s+(\d+)', open(f, encoding='utf-8').read()):
                if m.group(1) == 'SRV_INPUT_MOTION_VECTORS' and p.startswith('accumulate'): continue   # full-size motion vectors only
                binds.append((m.group(1), int(m.group(2))))
            for n, _ in binds:
                if n not in names: names.append(n)
            o = os.path.join(t, 'o.spv')
            r = subprocess.run([GLSLANG, '-V', '--target-env', 'vulkan1.3', '-S', 'comp', '-g0', '-I' + inc, '-I' + os.path.join(inc, 'fsr3upscaler')] +
                               ['-D' + d for d in FFX_DEFS + ['FFX_HALF=0', 'FFX_FSR3UPSCALER_OPTION_APPLY_SHARPENING=%d' % (p == 'accumulate_sharpen')]] +
                               ['-o', o, f], capture_output=True, text=True)
            if r.returncode: raise SystemExit(r.stdout + r.stderr)
            d = open(o, 'rb').read()
            w = struct.unpack('<%dI' % (len(d) // 4), d)
            sym = 'g_fsr3_%s' % p
            out.append('static const unsigned int %s[%d] = {' % (sym, len(w)))
            out += ['    ' + ','.join('0x%x' % x for x in w[i:i + 16]) + ',' for i in range(0, len(w), 16)] + ['};']
            table.append((p, sym, len(w), binds))
    out.append('enum { ' + ', '.join('F3_' + n for n in names) + ', F3_NAMES };')
    out.append('static const struct { const unsigned int* code; unsigned int words; int n; struct { unsigned char what, at; } b[16]; } g_fsr3_pass[%d] = {' % len(FFX_PASSES))
    for p, sym, n, binds in table:
        out.append('    {%s, %d, %d, {%s}},' % (sym, n, len(binds), ', '.join('{F3_%s, %d}' % x for x in binds)))
    out.append('};')
    out.append('enum { ' + ', '.join('F3P_' + p.upper() for p in FFX_PASSES) + ', F3P_COUNT };')
    return '\n'.join(out) + '\n'


check = '--check' in sys.argv
ok = True
f3 = os.path.join(VK, 'fsr3_spv.h')
if check:
    same = open(f3).read() == fsr3_header(); ok &= same
    print('%-14s %s' % ('fsr3_spv.h', 'identical' if same else 'DIFFERENT'))
else:
    open(f3, 'w', newline='\n').write(fsr3_header()); print('fsr3_spv.h written')
fh = os.path.join(ROOT, 'runtime', 'fsr', 'fsr1_glsl.h')
if check:
    same = open(fh).read() == fsr_glsl(); ok &= same
    print('%-14s %s' % ('fsr1_glsl.h', 'identical' if same else 'DIFFERENT'))
else:
    open(fh, 'w', newline='\n').write(fsr_glsl())
for gh, made in ((os.path.join(ROOT, 'runtime', 'ssgi', 'ssgi_glsl.h'), ssgi_glsl()), (os.path.join(VK, 'ssgi_spv.h'), ssgi_header()),
                 (os.path.join(ROOT, 'runtime', 'ssr', 'ssr_glsl.h'), ssgi_glsl('ssr')), (os.path.join(VK, 'ssr_spv.h'), ssgi_header('ssr', (1, 2, 3, 4, 7), 3))):
    if check:
        same = open(gh).read() == made; ok &= same
        print('%-14s %s' % (os.path.basename(gh), 'identical' if same else 'DIFFERENT'))
    else:
        open(gh, 'w', newline='\n').write(made)
for header, base, sym, comment in HEADERS:
    stages, defines = VARIANTS.get(header, (STAGES.get(base, ('vert', 'frag')), ()))
    made = {sym + '_' + st: words(os.path.join(SH, '%s.%s' % (base, st)), defines) for st in stages}
    hp = os.path.join(VK, header)
    if check:
        have = parse(hp)
        for k, w in made.items():
            same = list(w) == have.get(k)
            ok &= same
            print('%-14s %-16s %s (%d words)' % (header, k, 'identical' if same else 'DIFFERENT', len(w)))
        continue
    out = [comment]
    for k, w in made.items():
        out.append('static const unsigned int %s[%d] = {' % (k, len(w)))
        for i in range(0, len(w), 8): out.append('    ' + ', '.join('0x%08x' % x for x in w[i:i + 8]) + ',')
        out.append('};')
    open(hp, 'w', newline='\n').write('\n'.join(out) + '\n')
    print(header, 'written')
sys.exit(0 if ok else 1)
