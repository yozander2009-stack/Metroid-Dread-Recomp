# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""decomp_names.py: known game functions resolve to their decomp names, addresses outside the main module and
instruction words stay untouched, and log lines are annotated in place. No game files needed.
Run: python -B work-profiler/test_decomp_names.py
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import decomp_names as d

nm = d.Names()
fails = 0
def check(what, got, want):
    global fails
    ok = got == want
    fails += not ok
    print('%s %s: %r%s' % ('ok  ' if ok else 'FAIL', what, got, '' if ok else ' (want %r)' % (want,)))

# frame timer and allocator, named in the project notes (F_8085CB8, F_8086860)
check('frame timer', nm.label(d.parse_addr('F_8085CB8')), 'AdvanceFrameTimer+0')
check('decomp address form', nm.label(d.parse_addr('0x7100080cb8')), 'AdvanceFrameTimer+0')
check('inside a function', nm.label(0x8085CB8 + 0x10), 'AdvanceFrameTimer+10')
check('mspace_malloc', nm.find(0x8086860)[1], 'mspace_malloc')
check('unnamed -> fn_', nm.label(0x8173AE4), 'fn_710016eae4+0')
check('rtld (before main)', nm.label(0x800179C), None)
check('sdk module', nm.label(0x7B600F14), None)
check('crash line', d.annotate('  inside the recompiled code of game function 8085cb8 (+1cb on the host)\n', nm),
      '  inside the recompiled code of game function 8085cb8 [AdvanceFrameTimer+0] (+1cb on the host)\n')
check('instruction word kept', d.annotate('  code 1: 08085cb8 aa0103ea\n', nm), '  code 1: 08085cb8 aa0103ea\n')
check('register dump kept', d.annotate('x30=00000000081d14f8\n', nm), 'x30=00000000081d14f8\n')
print('FAIL' if fails else 'PASS')
sys.exit(1 if fails else 0)
