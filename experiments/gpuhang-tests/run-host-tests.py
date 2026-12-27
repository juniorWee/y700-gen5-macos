#!/usr/bin/env python3
"""Host tests of the GPU hang rule. Nothing here touches the tablet or the shared tree.

  test_rule    BaldurGpuHang.h alone: the times, one look after another.
  test_submit  The real submit object with the build script's own edits, the real A840 ring code and upstream's software peers for the memory
               and the registers, once with today's rule and once with baldur-gpuhang-mode=2.

  upstream     UniXNU's tests/test_submit.cpp over the edited file without a boot word.

  python3 work/drivers/gpuhang/tests/run-host-tests.py [DEVICE]     DEVICE: a tree with scripts/ and package/adreno840/ (default: ../b, else src/UniXNU-baldur)
  In the published tree: python3 experiments/gpuhang-tests/run-host-tests.py
"""
import ast
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
WORK = HERE.parent
LAB = next(p for p in HERE.parents if (p / 'src/UniXNU').is_dir())     # the lab, or the published tree (experiments/gpuhang-tests)
DEVICE = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else (WORK / 'b' if (WORK / 'b').is_dir() else LAB / 'src/UniXNU-baldur')
CORE = LAB / 'src/UniXNU/drivers/Adreno740'
KITS = LAB / 'src/UniXNU/kits'
A840 = LAB / 'src/UniXNU-baldur/package/adreno840'
BUILD = HERE / 'build'
SHIM = BUILD / 'shim'

DOUBLES = """#include "XnuMemoryFixture.h"
#include "HostLog.h"
#include "NativeAdrenoMemory.h"
extern "C" __attribute__((weak)) void IOLog(const char *, ...) {}
__attribute__((weak)) IOReturn NativeAdrenoSetPagesCacheMode(const NativeAdrenoPhysicalSpan *, size_t, bool) {return kIOReturnSuccess;}
__attribute__((weak)) IOReturn NativeAdrenoReassertWriteCombined(const NativeAdrenoPhysicalSpan *, size_t, uint32_t *reset) {*reset = 0; return kIOReturnSuccess;}
__attribute__((weak)) IOReturn NativeAdrenoMaintainPhysicalPages(uint64_t, size_t bytes, NativeAdrenoCacheOperation)
{++fixture.physical_calls; fixture.physical_bytes += bytes; return kIOReturnSuccess;}
"""


def edited(name: str, variable: str) -> str:
    """The driver file as the build script compiles it: its edits are data, read without running the script."""
    script = ast.parse((DEVICE / 'scripts/build-baldur-adreno840.py').read_text())
    text = (CORE / name).read_text()
    found = [n.value for n in ast.walk(script) if isinstance(n, ast.Assign) and getattr(n.targets[0], 'id', '') == variable]
    assert len(found) == 1, variable
    for old, new in ast.literal_eval(found[0]):
        assert text.count(old) == 1, f'{name} changed: {old!r}'
        text = text.replace(old, new)
    return text


def run(cmd) -> int:
    res = subprocess.run([str(x) for x in cmd], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    print(res.stdout.strip()[-6000:]) if res.stdout.strip() else None
    return res.returncode


def main() -> int:
    (SHIM / 'IOKit').mkdir(parents=True, exist_ok=True)
    (SHIM / 'pexpert').mkdir(exist_ok=True)
    (SHIM / 'kern').mkdir(exist_ok=True)
    for name in ('IOKit/IOLib.h', 'IOKit/IOBufferMemoryDescriptor.h', 'IOKit/IOMemoryDescriptor.h', 'IOKit/IOReturn.h', 'IOKit/IOTypes.h',
                 'IOKit/IOLocks.h', 'pexpert/pexpert.h', 'kern/task.h'):
        (SHIM / name).write_text('#include "XnuMemoryFixture.h"\n#include "HostLog.h"\n')
    (SHIM / 'HostLog.h').write_text('#pragma once\n#include "XnuMemoryFixture.h"\nconstexpr IOReturn kIOReturnAborted = 12;\nextern "C" void IOLog(const char *, ...) __attribute__((format(printf, 1, 2)));\n')
    (BUILD / 'HostLog.cpp').write_text(DOUBLES)
    flags = ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-g', '-O1', '-fsanitize=address,undefined']
    failed = 0
    rule = BUILD / 'test_rule'
    if run(['clang++', '-std=c++17', *flags, '-I', DEVICE / 'package/adreno840', HERE / 'test_rule.cpp', '-o', rule]) or run([rule]):
        failed += 1
    submit = edited('NativeAdrenoSubmit.cpp', 'submit_edits')
    (BUILD / 'NativeAdrenoSubmit.cpp').write_text(submit)
    # Upstream's test opens many submit objects in one process, each counting its fences from 1; the list of lost fences is one per boot and would
    # mix them up. Its copy goes without that question, which test_submit asks.
    lost = '    if(baldurFenceLost(fence))return kIOReturnAborted;\n'
    assert submit.count(lost) == 1
    (BUILD / 'upstream').mkdir(exist_ok=True)
    (BUILD / 'upstream/NativeAdrenoSubmit.cpp').write_text(submit.replace(lost, ''))
    includes = [x for d in (SHIM, CORE / 'tests', DEVICE / 'package/adreno840', A840, CORE, KITS / 'ArmSmmu4K', KITS / 'AdrenoPM4', KITS / 'AdrenoFirmware')
                for x in ('-I', d)]
    objects = []
    sources = [KITS / 'ArmSmmu4K' / f for f in ('ArmSmmu4K.c', 'ArmSmmu4KAudit.c', 'ArmSmmu4KContext.c', 'ArmSmmu4KLive.c', 'ArmSmmu4KMmio.c',
                                              'ArmSmmu4KProgram.c', 'ArmSmmu4KStreams.c', 'ArmSmmu4KTableMemory.c')]
    sources += [KITS / 'AdrenoPM4/AdrenoPM4.c', CORE / 'NativeAdrenoMemory.cpp', CORE / 'NativeAdrenoSmmuMemory.cpp', CORE / 'NativeAdrenoVm.cpp',
                CORE / 'NativeAdrenoPreempt.cpp', CORE / 'tests/HostKernelHooks.cpp', BUILD / 'HostLog.cpp']
    # Ours runs over the A840's ring code, upstream's own test over the A740's: its register numbers are that chip's.
    tests = {'test_submit': (A840 / 'NativeAdrenoRing.cpp', BUILD / 'NativeAdrenoSubmit.cpp', HERE / 'test_submit.cpp'),
             'upstream_submit': (CORE / 'NativeAdrenoRing.cpp', BUILD / 'upstream/NativeAdrenoSubmit.cpp', CORE / 'tests/test_submit.cpp')}
    linked = {}
    for src, tag in [(s, '') for s in sources] + [(s, name) for name, pair in tests.items() for s in pair]:
        obj = BUILD / (tag + src.stem + '.o')
        lang = ['clang', '-std=gnu11'] if src.suffix == '.c' else ['clang++', '-std=c++20']
        # Upstream's own files are not ours to warn about.
        if run([*lang, *flags, '-Wno-everything', *includes, '-c', src, '-o', obj]):
            print(f'{src.name}: build FAILED')
            return 1
        (linked.setdefault(tag, []) if tag else objects).append(obj)
    for name in tests:
        if run(['clang++', '-fsanitize=address,undefined', *objects, *linked[name], '-o', BUILD / name]):
            return 1
    # the old rule; rule 2 with its 30 s; baldur-gpuhang-long=10, =1 and =600 (the ends); a word out of range (30 again)
    for args in (['0'], ['2'], ['2', '10'], ['2', '1'], ['2', '600'], ['2', '700']):
        failed += 1 if run([BUILD / 'test_submit', *args]) else 0
    # Upstream's test with the edited file and no boot word: everything it knows about hangs and restarts still holds.
    if run([BUILD / 'upstream_submit']):
        failed += 1
    else:
        print('PASS upstream tests/test_submit.cpp over the edited file, no boot word')
    print('all host tests passed' if not failed else f'{failed} host test runs FAILED')
    return 1 if failed else 0


if __name__ == '__main__':
    raise SystemExit(main())
