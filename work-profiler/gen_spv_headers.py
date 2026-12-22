"""Compile our own Vulkan shaders (runtime/snxvk/src_new/nx/gpu/vk/shaders) with glslang 16.6.0 into the headers the
renderer includes: hdr_out.{vert,frag} -> hdr_spv.h (HDR / FXAA present pass), hdr_out.frag with SWR_PICTURE defined ->
hdr_pic_spv.h (the same pass with the picture step), flash.comp -> flash_spv.h (its flash damping), dlss_mv.{vert,frag} -> dlss_mv_spv.h
(DLSS motion vectors), shrink.frag -> shrink_spv.h (the frame shrunk to the window; its vertex shader is hdr_out's).
glslang: GLSLANG=path, or on PATH, or third_party/glslang/bin.
Usage: gen_spv_headers.py [--check]   (--check: compile and compare with the headers, write nothing)"""
import os, shutil, struct, subprocess, sys, tempfile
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
           for b, e in (('ao_pre', 'comp'), ('ao_main', 'comp'), ('ao_den', 'comp'), ('ao_apply', 'frag'), ('room_fade', 'frag'), ('cam_mv', 'comp'), ('flash', 'comp'), ('rtao_cvt', 'comp'), ('rtao_trace', 'comp'), ('rtao_up', 'comp'))]
STAGES = {'shrink': ('frag',), 'up': ('frag',), 'taa': ('frag',), 'ao_pre': ('comp',), 'ao_main': ('comp',), 'ao_den': ('comp',), 'ao_apply': ('frag',), 'room_fade': ('frag',), 'cam_mv': ('comp',), 'flash': ('comp',), 'rtao_cvt': ('comp',), 'rtao_trace': ('comp',), 'rtao_up': ('comp',)}   # the others have a vertex and a fragment shader
TARGET = {'rtao_trace': 'vulkan1.2'}   # ray queries need SPIR-V 1.4
VARIANTS = {'hdr_pic_spv.h': (('frag',), ('SWR_PICTURE',))}   # header: (stages, defines), for a second build of a shader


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


check = '--check' in sys.argv
ok = True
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
