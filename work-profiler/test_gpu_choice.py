# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Which graphics card OpenGL gets on PCs with two (#155): backend_win32.c gpu_make / gpu_amd_rule (AMD's OpenGL driver ->
Native Vulkan), and, with --exe, the NvOptimusEnablement export NVIDIA's driver looks for. No window or game files needed.
Run: python -B work-profiler/test_gpu_choice.py --cc /path/to/gcc [--exe runtime.exe --objdump /path/to/objdump]
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile

ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
ap.add_argument('--exe')
ap.add_argument('--objdump', default='objdump')
a = ap.parse_args()
s = (Path(__file__).resolve().parents[1] / 'runtime/backend_win32.c').read_text(encoding='utf-8')
i = s.index('enum { GPU_NV=1'); code = s[i:s.index('int backend_gpu_amd(void){', i)]
NV, AMD, INTEL = '"NVIDIA Corporation"', '"ATI Technologies Inc."', '"Intel"'
# main display's card, every card, what the driver answers (None = must not be asked), Native Vulkan by default?
CASES = [
    ('NVIDIA only', '10DE', ['10DE'], None, 0),
    ('AMD only', '1002', ['1002'], None, 1),
    ('Intel only', '8086', ['8086'], None, 0),
    ('unknown card (virtual display)', '', [''], None, 0),
    ('desktop: screen on the GeForce, Radeon in the CPU', '10DE', ['10DE', '1002'], None, 0),
    ('laptop #155, OpenGL left on the Radeon', '1002', ['1002', '10DE'], AMD, 1),
    ('laptop #155, moved to the GeForce', '1002', ['1002', '10DE'], NV, 0),
    ('laptop #155, no answer', '1002', ['1002', '10DE'], '""', 1),
    ('laptop Intel + NVIDIA', '8086', ['8086', '10DE'], None, 0),
    ('laptop Intel + Radeon, OpenGL on Intel', '8086', ['8086', '1002'], INTEL, 0),
    ('laptop Intel + Radeon, OpenGL on the Radeon', '8086', ['8086', '1002'], AMD, 1),
    ('laptop Intel + Radeon, no answer', '8086', ['8086', '1002'], '""', 0),
]
rows = '\n'.join('  asked=0; answer=%s; got=gpu_amd_rule(gpu_make("VEN_%s"),%s,vendor); if(got!=%d || asked!=%d){ printf("FAIL %s: %%d, asked %%d\\n",got,asked); bad++; }'
                 % (v or '""', p, '|'.join('gpu_make("VEN_%s")' % x for x in al), want, v is not None, name) for name, p, al, v, want in CASES)
with tempfile.TemporaryDirectory() as d:
    c, exe = os.path.join(d, 't.c'), os.path.join(d, 't.exe')
    Path(c).write_text('#include <stdio.h>\n#include <string.h>\n' + code + '\nstatic int asked; static const char* answer; static const char* vendor(void){ asked++; return answer; }\n'
                       'int main(void){ int bad=0, got;\n' + rows + '\n  return bad; }\n', encoding='utf-8')
    subprocess.run([a.cc, '-O1', '-w', c, '-o', exe], check=True)
    r = subprocess.run([exe], capture_output=True, text=True); print(r.stdout, end='')
    if r.returncode: raise SystemExit('%d of %d cases failed' % (r.returncode, len(CASES)))
if a.exe:
    out = subprocess.run([a.objdump, '-p', a.exe], capture_output=True, text=True, errors='replace').stdout
    if not re.search(r'\bNvOptimusEnablement\b', out): raise SystemExit('the EXE does not export NvOptimusEnablement')
    print('export: NvOptimusEnablement')
print('PASS: %d cases' % len(CASES))
