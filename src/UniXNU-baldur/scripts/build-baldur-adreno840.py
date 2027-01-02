#!/usr/bin/env python3
"""Build pure UniXNU Adreno 840 (SM8850P) kernel GPU driver archive for TB323FU macOS 27.3 (26C5035r, arm64e).

Produces build/adreno740/libAdreno740.a consumed by build-xnu-4k-baseline.sh when CONFIG_XNU_NATIVE_ADRENO=y.
Uses ONLY clean upstream UniXNU kits (ArmSmmu4K, AdrenoFirmware, AdrenoPM4), drivers/Adreno740 core,
staged AGXAccelerator bound against IOGraphicsFamily IOAccelerator (26C5035r), A8XX register overrides,
and verified TB323FU gen80200 firmware blobs.
"""
import argparse
import hashlib
import json
import os
import shutil
import struct
import subprocess
from pathlib import Path

DEVICE_DEFAULT = Path(__file__).resolve().parents[1]

EXPECTED_FIRMWARE = {
    'iceland_gmu_firmware': ('gen80200_gmu.bin', '06f4484fa06f91638aa4ae2412051bcddffdad69a7e2f83849c72412e6daa44d'),
    'iceland_sqe_firmware': ('gen80200_sqe.fw', 'e2d4e74282f50e40788b83b9ba4a5f5894c7975ed356c03a0161372d78f12932'),
    'iceland_aqe_firmware': ('gen80200_aqe.fw', 'ed7916ca84e663d63fa94b0d40cc8c222e362e6cff860c539a8cca30d3721b68'),
    'iceland_zap_firmware': ('gen80200_zap.mbn', (
        'a2c5c9159e30ce7267997a47d6221e136711cfad43829d228b3401b23cc84a35',  # original digest expected by this tree
        '19309d420db552f2d55087f1a048a57a010c42c549652286451cb5fc6c557e16',  # TB323FU on ZUXOS 2.0.12.088
    )),
}


def require(cond, msg):
    if not cond:
        raise SystemExit(f'FATAL: {msg}')


def sha(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run(cmd, **kw):
    res = subprocess.run([str(x) for x in cmd], text=True,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, **kw)
    if res.returncode != 0:
        raise SystemExit(f'Command failed ({res.returncode}): {cmd}\n{res.stdout[-5000:]}')
    return res.stdout


def globalize_macho_symbol(obj_path: Path, sym_name: str):
    data = bytearray(obj_path.read_bytes())
    magic, _, _, _, ncmds, _, _, _ = struct.unpack_from('<8I', data, 0)
    require(magic == 0xfeedfacf, f'Not 64-bit Mach-O: {obj_path}')
    off = 32
    symtab_off = dysymtab_off = None
    sections = []
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from('<II', data, off)
        if cmd == 0x19:
            nsects = struct.unpack_from('<I', data, off + 64)[0]
            sect_off = off + 72
            for _ in range(nsects):
                reloff, nreloc = struct.unpack_from('<II', data, sect_off + 56)
                sections.append((reloff, nreloc))
                sect_off += 80
        elif cmd == 0x02:
            symtab_off = off
        elif cmd == 0x0b:
            dysymtab_off = off
        off += cmdsize
    require(symtab_off is not None, f'No LC_SYMTAB in {obj_path}')
    symoff, nsyms, stroff, strsize = struct.unpack_from('<4I', data, symtab_off + 8)
    target_idx = None
    for i in range(nsyms):
        n_strx, n_type, _, _, _ = struct.unpack_from('<IBBHQ', data, symoff + i * 16)
        end = data.find(b'\0', stroff + n_strx, stroff + strsize)
        name = data[stroff + n_strx:end].decode('ascii', 'replace')
        if name == sym_name:
            target_idx = i
            data[symoff + i * 16 + 4] = n_type | 0x01
            break
    require(target_idx is not None, f'Symbol {sym_name} not found in {obj_path}')
    if dysymtab_off is not None:
        ilocalsym, nlocalsym, iextdefsym, nextdefsym = struct.unpack_from('<4I', data, dysymtab_off + 8)
        if ilocalsym <= target_idx < ilocalsym + nlocalsym and iextdefsym == ilocalsym + nlocalsym:
            swap_idx = ilocalsym + nlocalsym - 1
            if target_idx != swap_idx:
                a_off = symoff + target_idx * 16
                b_off = symoff + swap_idx * 16
                tmp = bytes(data[a_off:a_off + 16])
                data[a_off:a_off + 16] = data[b_off:b_off + 16]
                data[b_off:b_off + 16] = tmp
                for reloff, nreloc in sections:
                    for r in range(nreloc):
                        ro = reloff + r * 8
                        _, info = struct.unpack_from('<II', data, ro)
                        if (info >> 27) & 1:
                            snum = info & 0xffffff
                            if snum == target_idx:
                                struct.pack_into('<I', data, ro + 4, (info & ~0xffffff) | swap_idx)
                            elif snum == swap_idx:
                                struct.pack_into('<I', data, ro + 4, (info & ~0xffffff) | target_idx)
            struct.pack_into('<4I', data, dysymtab_off + 8, ilocalsym, nlocalsym - 1, iextdefsym - 1, nextdefsym + 1)
    obj_path.write_bytes(data)


def make_late(objcopy: str, src_o: Path, late_o: Path, src_filename: str):
    run([objcopy, '--remove-section=__DATA,__mod_init_func', str(src_o), str(late_o)])
    globalize_macho_symbol(late_o, f'__GLOBAL__sub_I_{src_filename}')


def macho(data: bytes):
    magic, cpu, _, _, count = struct.unpack_from('<5I', data)
    require(magic == 0xfeedfacf and cpu == 0x100000c, 'arm64 Mach-O object expected')
    commands, segments, offset = [], [], 32
    for _ in range(count):
        command, size = struct.unpack_from('<2I', data, offset)
        commands.append((command, offset, size))
        if command == 0x19:
            nsects = struct.unpack_from('<I', data, offset + 64)[0]
            sections = []
            for i in range(nsects):
                at = offset + 72 + 80 * i
                va, length, fileoff = struct.unpack_from('<QQI', data, at + 32)
                sections.append({'name': data[at:at + 16].rstrip(b'\0').decode(),
                                 'va': va, 'size': length, 'fileoff': fileoff, 'command_offset': at})
            segments.append({'sections': sections})
        offset += size
    return {'commands': commands, 'segments': segments}


def object_symbols(data: bytes):
    st = next(p for c, p, _ in macho(data)['commands'] if c == 2)
    sy, count, strings, _ = struct.unpack_from('<4I', data, st + 8)
    found = []
    for i in range(count):
        ix, kind, _, _, va = struct.unpack_from('<IBBHQ', data, sy + i * 16)
        found.append((data[strings + ix:data.index(b'\0', strings + ix)].decode(), va, kind))
    return found


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, default=Path.cwd())
    parser.add_argument('--device', type=Path, default=Path(os.environ.get('UNIXNU_DEVICE', str(DEVICE_DEFAULT))))
    args = parser.parse_args()

    tree = args.tree.resolve()
    device = args.device.resolve()
    unixnu = Path(os.environ.get('UNIXNU_ROOT', str(device.parent / 'UniXNU'))).resolve()
    a840_dir = device / 'package/adreno840'

    def locate(rel: str) -> Path:
        p = tree / rel
        return p if p.exists() else (unixnu / rel)

    adreno_dir = locate('drivers/Adreno740')
    # "held" in upstream.lock.json: this driver stays older than the framework's own, and the builder's submodule step would move it without a word.
    held = json.loads((device / 'upstream.lock.json').read_text()).get('held', {}).get('drivers/Adreno740')
    if held and subprocess.check_output(['git', '-C', str(adreno_dir), 'rev-parse', 'HEAD'], text=True).strip() != held:
        raise SystemExit(f'drivers/Adreno740 is not at {held}, which upstream.lock.json holds it at')
    metal_dir = locate('drivers/AdrenoMetal')
    smmu_dir = locate('kits/ArmSmmu4K')
    fw_kit_dir = locate('kits/AdrenoFirmware')
    pm4_dir = locate('kits/AdrenoPM4')
    default_fw_dir = device.parents[1] / 'inputs/gpu-fw'
    fw_dir = Path(os.environ.get('BALDUR_GPU_FW_DIR', str(default_fw_dir)))

    # baldur (gpu-power): BALDUR_GPU_OUT lets a side branch build into its own folder instead of the shared tree.
    out = Path(os.environ.get('BALDUR_GPU_OUT', str(tree / 'build/adreno740')))
    objs_dir = out / 'objs'
    objs_dir.mkdir(parents=True, exist_ok=True)

    objcopy = next(p for p in ('/opt/homebrew/opt/llvm/bin/llvm-objcopy', shutil.which('llvm-objcopy') or '') if p and Path(p).exists())
    recipe_path = tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
    rec = json.loads(recipe_path.read_text().strip().rstrip(','))

    clang_bin = rec['arguments'][0]
    asm_base = [clang_bin]
    for idx, tok in enumerate(rec['arguments']):
        if tok in ('-target', '-isysroot', '-arch') and idx + 1 < len(rec['arguments']):
            asm_base += [tok, rec['arguments'][idx + 1]]
        elif tok.startswith('--target='):
            asm_base.append(tok)

    common_includes = (
        '-I', str(a840_dir),
        '-I', str(adreno_dir),
        '-I', str(smmu_dir),
        '-I', str(fw_kit_dir),
        '-I', str(pm4_dir),
        '-I', str(metal_dir),
        '-I', str(tree / '.cache/xnu-work/osfmk'),
    )

    def compile_cpp(src: Path, dst: Path, extra=()):
        cmd, argv, i = [], rec['arguments'], 0
        while i < len(argv):
            val = argv[i]
            if val == rec['file']:
                cmd.append(str(src))
            elif val == '-o':
                cmd += ['-o', str(dst)]
                i += 1
            elif val in ('-MF', '-MT', '-MQ', '-MJ'):
                i += 1
            elif val in ('-MD', '-MMD', '-MP'):
                pass
            elif val == '-Xclang' and argv[i + 1].startswith('-W'):
                i += 1
            elif not val.startswith('-W'):
                cmd.append(val)
            i += 1
        cmd += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unnecessary-virtual-specifier',
                '-Wno-c99-designator', '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion',
                '-Wno-missing-designated-field-initializers', '-Wno-overloaded-virtual',
                *common_includes, *extra]
        run(cmd, cwd=rec['directory'])

    def compile_c(src: Path, dst: Path, extra=()):
        cmd, argv, i = [], rec['arguments'], 0
        while i < len(argv):
            val = argv[i]
            if val == rec['file']:
                cmd += ['-x', 'c', str(src)]
            elif val == '-o':
                cmd += ['-o', str(dst)]
                i += 1
            elif val in ('-MF', '-MT', '-MQ', '-MJ', '-x'):
                i += 1
            elif val == '-mllvm' and i + 1 < len(argv) and 'global-dtor' in argv[i + 1]:
                i += 1
            # -mkernel stays: it makes C sign function pointers with their type as C++ does. Without it the first register access through
            # ArmSmmu4KIo was a PAC failure panic (m3-log18); tools/check-pac.py finds such objects.
            elif val in ('-xc++', '--driver-mode=g++', '-MD', '-MMD', '-MP', '-fno-rtti', '-fno-exceptions',
                         '-fapple-kext', '-fno-use-cxa-atexit', '-fsized-deallocation',
                         '-fc++-static-destructors=none') or val.startswith('-std=') or val.startswith('-stdlib='):
                pass
            elif val == '-Xclang' and (argv[i + 1].startswith('-W') or 'c++' in argv[i + 1]):
                i += 1
            elif not val.startswith('-W'):
                cmd.append(val)
            i += 1
        cmd += ['-std=gnu11', '-ffreestanding', '-fno-builtin', '-Wall', '-Wextra', '-Werror',
                '-Wno-unused-parameter', '-Wno-unused-command-line-argument', *common_includes, *extra]
        run(cmd, cwd=rec['directory'])

    def assemble(src_s: Path, dst_o: Path):
        run([*asm_base, '-c', str(src_s), '-o', str(dst_o)])

    objects = []

    # 1. Embed verified TB323FU gen80200 GPU firmware blobs
    fw_asm = ['\t.section __DATA,__const\n']
    for sym, (fname, expected_sha) in EXPECTED_FIRMWARE.items():
        fpath = fw_dir / fname
        require(fpath.is_file(), f'Missing GPU firmware: {fpath}')
        actual = sha(fpath)
        expected = (expected_sha,) if isinstance(expected_sha, str) else expected_sha
        require(actual in expected, f'SHA-256 mismatch for {fname}: got {actual}, want {" or ".join(expected)}')
        size = fpath.stat().st_size
        fw_asm.append(
            f'\t.p2align 4\n'
            f'\t.globl _{sym}\n'
            f'_{sym}:\n'
            f'\t.incbin "{fpath}"\n'
            f'\t.p2align 3\n'
            f'\t.globl _{sym}_size\n'
            f'_{sym}_size:\n'
            f'\t.quad {size}\n'
        )
    fw_s = objs_dir / 'iceland_gpu_firmware.S'
    fw_o = objs_dir / 'iceland_gpu_firmware.o'
    fw_s.write_text(''.join(fw_asm))
    assemble(fw_s, fw_o)
    objects.append(fw_o)

    # 2. Compile upstream UniXNU C kits (ArmSmmu4K, AdrenoFirmware, AdrenoPM4)
    c_sources = [
        smmu_dir / 'ArmSmmu4K.c',
        smmu_dir / 'ArmSmmu4KAudit.c',
        smmu_dir / 'ArmSmmu4KContext.c',
        smmu_dir / 'ArmSmmu4KLive.c',
        smmu_dir / 'ArmSmmu4KMmio.c',
        smmu_dir / 'ArmSmmu4KProgram.c',
        smmu_dir / 'ArmSmmu4KStreams.c',
        smmu_dir / 'ArmSmmu4KTableMemory.c',
        fw_kit_dir / 'AdrenoFirmware.c',
        fw_kit_dir / 'AdrenoHfi.c',
        pm4_dir / 'AdrenoPM4.c',
        a840_dir / 'IcelandCmdDb.c',
        a840_dir / 'IcelandGmu.c',
        a840_dir / 'IcelandHfi.c',
        a840_dir / 'BaldurGpuDefaults.c',
    ]
    for src in c_sources:
        dst = objs_dir / (src.stem + '.o')
        compile_c(src, dst)
        objects.append(dst)

    # 3. Compile upstream UniXNU Adreno740 runtime + A8XX overrides + IcelandGpuPower
    cpp_sources = [
        adreno_dir / 'NativeAdrenoCpu.cpp',
        adreno_dir / 'NativeAdrenoGmuContext.cpp',
        adreno_dir / 'NativeAdrenoGmuMemory.cpp',
        adreno_dir / 'NativeAdrenoMemory.cpp',
        adreno_dir / 'NativeAdrenoPool.cpp',
        adreno_dir / 'NativeAdrenoSmmuContext.cpp',
        adreno_dir / 'NativeAdrenoSmmuMemory.cpp',
        adreno_dir / 'NativeAdrenoVm.cpp',
        adreno_dir / 'NativeAdrenoSubmit.cpp',
        adreno_dir / 'NativeAdrenoPreempt.cpp',
        adreno_dir / 'NativeAdrenoUserClient.cpp',
        adreno_dir / 'NativeAdrenoPublish.cpp',
        a840_dir / 'NativeAdrenoGpuContext.cpp',
        a840_dir / 'NativeAdrenoCpInit.cpp',
        a840_dir / 'NativeAdrenoIrq.cpp',
        a840_dir / 'NativeAdrenoTimer.cpp',
        a840_dir / 'NativeAdrenoRing.cpp',
        a840_dir / 'IcelandGpuPower.cpp',
        a840_dir / 'GpuCalls.cpp',
        a840_dir / 'GpuQueue.cpp',
        a840_dir / 'LockTimes.cpp',
        a840_dir / 'DriverLock.cpp',
        a840_dir / 'ImportSteps.cpp',
        a840_dir / 'GpuFree.cpp',
        a840_dir / 'GpuUse.cpp',
    ]
    # A connection the driver refuses stayed attached to the accelerator for ever: a restart then waited 30 s for it (m3-log19).
    publish = (adreno_dir / 'NativeAdrenoPublish.cpp').read_text()
    for old, count in (('    if(type!=NativeAdrenoPluginOpenType) {\n        connection->release();\n', 1),
                       ('    if(refusal) {\n        connection->release();\n', 1)):
        require(publish.count(old) == count, f'NativeAdrenoPublish.cpp changed: {old!r}')
        publish = publish.replace(old, old.replace('        connection->release();\n',
            '        if(attach_state==1) {connection->stop(provider);connection->detach(provider);}\n        connection->release();\n'))
    # The pages of a freed buffer go back on another thread (GpuFree.cpp).
    for old, new in (('        if(freed.held()) {native_adreno_freed_outside=native_adreno_freed_outside+1;NativeAdrenoMemory::discardSystem(&freed);}\n',
                      '        if(freed.held()) {native_adreno_freed_outside=native_adreno_freed_outside+1;if(!baldur_gpu_free_later(&freed))NativeAdrenoMemory::discardSystem(&freed);}\n'),
                     ('extern "C" {volatile uint32_t native_adreno_freed_outside;}\n',
                      'extern "C" {volatile uint32_t native_adreno_freed_outside;bool baldur_gpu_free_later(NativeAdrenoSystemPages *);}\n')):
        require(publish.count(old) == 1, f'NativeAdrenoPublish.cpp changed: {old!r}')
        publish = publish.replace(old, new)
    # baldur-gpuhang-mode=2 throws away jobs that the ring then passes as if they had run. A program that looks only at the shared status page
    # would take them for finished; with this flag it asks the kernel, and wait() below tells it the truth.
    for old, new in (('    if(poisoned)flags|=NativeAdrenoStatusPoisoned;\n',
                      '    if(poisoned || baldur_gpu_hang_ask(g.clock.now_us?g.clock.now_us(g.clock.cookie):0))flags|=NativeAdrenoStatusPoisoned;\n'),
                     ('static void publishSharedStatus()\n',
                      'extern "C" {bool baldur_gpu_hang_ask(uint64_t now_us);unsigned baldur_gpu_hang_tries(void);}\n'
                      'static bool baldurClosePause() {IOLockUnlock(g.lock);IOSleep(10);IOLockLock(g.lock);waitRetireIdleLocked();return true;}\n'
                      'static void publishSharedStatus()\n'),
                     # A program that ends waits 2 s for the GPU and then gives up, its memory held until the next start. Under rule 2 somebody
                     # else's job may run for 30 s: it waits in pieces, with the driver's lock free in between for the hang check and the others.
                     ('        status=core_->releaseAll(&g.clock,2000000);\n',
                      '        unsigned tries=baldur_gpu_hang_tries();\n'
                      '        do status=core_->releaseAll(&g.clock,tries>1?500000:2000000);\n'
                      '        while(status==kIOReturnTimeout && --tries && baldurClosePause() && live_);\n'),
                     ('        if(!status && space_)status=g.submit->forgetVm(space_->vm(),&g.clock,2000000);\n',
                      '        if(!status && space_)do status=g.submit->forgetVm(space_->vm(),&g.clock,tries>1?500000:2000000);\n'
                      '        while(status==kIOReturnTimeout && --tries && baldurClosePause() && live_ && space_);\n')):
        require(publish.count(old) == 1, f'NativeAdrenoPublish.cpp changed: {old!r}')
        publish = publish.replace(old, new)
    # baldur-gpu-calls=1 notes who waits for the driver's lock and who holds it (DriverLock.inc). The macros there stand for every use of the lock behind them.
    require(publish.index('} g;\n') < publish.index('(g.lock'), 'NativeAdrenoPublish.cpp changed: the lock is used before g is there')
    for old, new in (('} g;\n', '} g;\n#include "DriverLock.h"\n#include "DriverLock.inc"\n'),
                     ('enum {LockWaited,LockHeld,LockSince,LockClockWords};\n', 'enum {LockWaited,LockHeld,LockSince,LockMethod,LockClockWords};\n'),
                     ('    uint64_t lockClock[LockClockWords]={};\n', '    uint64_t lockClock[LockClockWords]={};\n    lockClock[LockMethod]=method;\n'),
                     ('    if(!clock) {IOLockLock(g.lock);return;}\n', '    if(!clock) {IOLockLock(g.lock);return;}\n    const uint64_t asked=baldurLockAsk();\n'),
                     ('        clock[LockWaited]+=mach_absolute_time()-began;\n', '        clock[LockWaited]+=mach_absolute_time()-began;\n        baldurLockAsked(asked);\n'),
                     ('    clock[LockSince]=mach_absolute_time();\n', '    clock[LockSince]=mach_absolute_time();\n    baldurLockMethod(clock[LockMethod]);\n')):
        require(publish.count(old) == 1, f'NativeAdrenoPublish.cpp changed: {old!r}')
        publish = publish.replace(old, new)
    # baldur-gpu-calls=2 reads the clock between the parts of an import and a map (ImportSteps.inc). Readings only: no line of the driver is changed or moved.
    for old, new in (('    const uint64_t entered=mach_absolute_time();\n    const IOReturn status=runTimed(method,input,input_size,output,output_size,lockClock);\n',
                      '    const uint64_t entered=mach_absolute_time();\n'
                      '    BaldurSteps baldurSteps(method==NativeAdrenoMethodBoImport?StepImport:method==NativeAdrenoMethodBoMap?StepMap:0);\n    baldurSteps.at(0);\n'
                      '    const IOReturn status=runTimed(method,input,input_size,output,output_size,lockClock);\n    baldurSteps.leave(lockClock[LockWaited],uint32_t(status),lockClock+LockBooks);\n'),
                     ('enum {LockWaited,LockHeld,LockSince,LockMethod,LockClockWords};\n', 'enum {LockWaited,LockHeld,LockSince,LockMethod,LockBooks,LockClockWords=LockBooks+4};\n'),
                     ('        const IOReturn status=live_?core_->importBo(&request,current_task(),&reply,&prepared):kIOReturnNotReady;\n',
                      '        uint64_t *const baldurBooks=lockWait?lockWait+LockBooks:nullptr;baldurStepsBooks(baldurBooks,0);\n'
                      '        const IOReturn status=live_?core_->importBo(&request,current_task(),&reply,&prepared):kIOReturnNotReady;\n        baldurStepsBooks(baldurBooks,1);\n'),
                     ('} g;\n#include "DriverLock.h"\n', '} g;\n#include "ImportSteps.inc"\n#include "DriverLock.h"\n')):
        require(publish.count(old) == 1, f'NativeAdrenoPublish.cpp changed: {old!r}')
        publish = publish.replace(old, new)
    steps = {
        'NativeAdrenoMemory.cpp': (
            ('#include "NativeAdrenoPool.h"\n', '#include "NativeAdrenoPool.h"\n#include <mach/mach_time.h>\n#include "ImportSteps.inc"\n'),
            ('    uint8_t pkind=0;\n    IOMemoryDescriptor *desc=importRangeRaw(address,bytes,kIODirectionInOut,task,&pkind);\n    out->stage=14;\n',
             '    uint8_t pkind=0;\n    BaldurSteps baldurSteps(StepPages);baldurSteps.at(0);\n'
             '    IOMemoryDescriptor *desc=importRangeRaw(address,bytes,kIODirectionInOut,task,&pkind);\n    baldurSteps.at(1);\n    out->stage=14;\n'),
            ('        desc->release();desc=nullptr;\n        pkind=0;\n', '        baldurSteps.how(1);\n        desc->release();desc=nullptr;\n        pkind=0;\n'),
            ('    out->stage=16;\n', '    baldurSteps.at(2);\n    out->stage=16;\n'),
            ('    size_t count=0;\n    for(size_t offset=0;offset<bytes;) {\n        IOByteCount length=0;\n        const addr64_t physical=desc->getPhysicalSegment(',
             '    size_t count=0;\n    baldurSteps.at(3);\n    for(size_t offset=0;offset<bytes;) {\n        IOByteCount length=0;\n        baldurSteps.ask();\n        const addr64_t physical=desc->getPhysicalSegment('),
            ('    out->stage=19;\n    out->owner_uncached=NativeAdrenoPagesUncached(spans,count);\n',
             '    out->stage=19;\n    baldurSteps.at(4);\n    out->owner_uncached=NativeAdrenoPagesUncached(spans,count);\n    baldurSteps.at(5);\n'),
            ('    out->read_only=read_only;out->status=kIOReturnSuccess;\n    return kIOReturnSuccess;\n',
             '    out->read_only=read_only;out->status=kIOReturnSuccess;\n    if(out->owner_uncached)baldurSteps.how(2);\n    baldurSteps.tell(bytes,count);\n    return kIOReturnSuccess;\n')),
        'NativeAdrenoVm.cpp': (
            ('namespace {\nstruct PhaseClock {\n', '#include <mach/mach_time.h>\n#include "ImportSteps.inc"\nnamespace {\nstruct PhaseClock {\n    BaldurSteps steps{StepTables};\n'),
            ('    void lap(unsigned row,unsigned slot) {\n',
             '    void lap(unsigned row,unsigned slot) {\n        static constexpr uint8_t places[6]={0,2,4,5,6,1};\n        if(!row && slot<6)steps.at(places[slot]);\n'),
            ('    const bool owns_any=memory && memory->imported() && memory->backed() && memory->spanCount() &&\n',
             '    clock.steps.at(0);\n    const bool owns_any=memory && memory->imported() && memory->backed() && memory->spanCount() &&\n'),
            ('    clock.lap(0,4);clock.done(0,memory->bytes());\n',
             '    clock.lap(0,4);clock.done(0,memory->bytes());\n'
             '    if(clock.steps.on())clock.steps.how(uint8_t((memory->imported()?1:0)|(permissions&ArmSmmu4KWrite?2:0)|(exclusive?4:0)|(coherentMapping(writeback)?8:0)));\n'
             '    if(clock.steps.on())clock.steps.tell(memory->bytes(),spans);\n'),
            ('    if(coherentMapping(writeback))native_adreno_coherent_skips[0]=', '    clock.steps.at(3);\n    if(coherentMapping(writeback))native_adreno_coherent_skips[0]='),
            ('        checked=memory->publishForDevice(0,memory->bytes(),permissions&ArmSmmu4KWrite,distrust_write_combined_);\n',
             '        clock.steps.how(16);\n        checked=memory->publishForDevice(0,memory->bytes(),permissions&ArmSmmu4KWrite,distrust_write_combined_);\n')),
    }
    # How long the GPU worked for each connection, for Activity Monitor (GpuUse.cpp).
    for old, new in (('extern "C" {volatile uint32_t native_adreno_freed_outside;',
                      'extern "C" {void baldur_gpu_use_open(IOService *connection,uint64_t queue);void baldur_gpu_use_close(IOService *connection);}\n'
                      'extern "C" {volatile uint32_t native_adreno_freed_outside;'),
                     ('row_=row;kernel_=kernel;live_=true;ok=true;\n', 'row_=row;kernel_=kernel;live_=true;ok=true;\n            if(!kernel)baldur_gpu_use_open(this,base);\n'),
                     ('IOReturn AGXDeviceUserClient::clientClose()\n{\n', 'IOReturn AGXDeviceUserClient::clientClose()\n{\n    baldur_gpu_use_close(this);\n')):
        require(publish.count(old) == 1, f'NativeAdrenoPublish.cpp changed: {old!r}')
        publish = publish.replace(old, new)
    # Keep a short shared-ring queue for applications when the budget is
    # enabled. Do not postpone WindowServer, kernel, or fence-wait methods.
    for old, new in (
        ('#include <IOKit/IOUserClient.h>\n',
         '#include <IOKit/IOUserClient.h>\n#include <IOKit/IOKitKeysPrivate.h>\n#include <sys/errno.h>\n#include <sys/sysctl.h>\n'),
        ('    OSDeclareDefaultStructors(NativeAdrenoGpuPublished)\npublic:\n',
         '    OSDeclareDefaultStructors(NativeAdrenoGpuPublished)\npublic:\n'
         '    void stop(IOService *provider) APPLE_KEXT_OVERRIDE;\n'),
        ('IOReturn NativeAdrenoGpuPublished::newUserClient(',
         'void NativeAdrenoGpuPublished::stop(IOService *provider)\n{\n'
         '    stopGpuBudget();\n    IOService::stop(provider);\n}\n'
         'IOReturn NativeAdrenoGpuPublished::newUserClient('),
        ('    g.service=service;__atomic_store_n(&g.published,true,__ATOMIC_RELEASE);\n',
         '    publishGpuBudget();\n    g.service=service;__atomic_store_n(&g.published,true,__ATOMIC_RELEASE);\n'),
        ('void fencePass(bool periodic)\n',
         'void wakeGpuBudgetWaiter();\nvoid fencePass(bool periodic)\n'),
        ('(after.triggers-before.triggers)+(after.completed-before.completed);\n    IOLockUnlock(g.lock);\n',
         '(after.triggers-before.triggers)+(after.completed-before.completed);\n'
         '    wakeGpuBudgetWaiter();\n    IOLockUnlock(g.lock);\n'),
        ('static IOReturn dispatchWithScanoutWait(',
         '#include "GpuSubmitBudget.inc"\nstatic IOReturn dispatchWithScanoutWait('),
        ('const void *input,size_t inputSize,void *output,size_t outputSize,uint64_t *lockWait)\n'
         '{\n    uint64_t deadline=0;\n    for(;;) {\n        if(!live || !client)return kIOReturnNotReady;\n',
         'const void *input,size_t inputSize,void *output,size_t outputSize,uint64_t *lockWait,bool budgeted)\n'
         '{\n    uint64_t deadline=0;\n    for(;;) {\n'
         '        if(budgeted)waitForGpuBudget(live,lockWait);\n        if(!live || !client)return kIOReturnNotReady;\n'),
        ('        status=dispatchWithScanoutWait(connection->live_,connection->core_,method,input,input_size,output,output_size,lockWait);\n',
         '        const bool budgeted=is_submit && !connection->kernel_ && !isRenderServer(connection->name_,sizeof connection->name_);\n'
         '        status=dispatchWithScanoutWait(connection->live_,connection->core_,method,input,input_size,output,output_size,lockWait,budgeted);\n'),
        ('                    if(freeing)connection->core_->collectFreedPages(&freed);\n'
         '                    status=connection->core_->dispatch(method,input,input_size,output,output_size,&g.clock);\n',
         '                    if(budgeted)waitForGpuBudget(connection->live_,lockWait);\n'
         '                    if(freeing)connection->core_->collectFreedPages(&freed);\n'
         '                    status=connection->live_?connection->core_->dispatch(method,input,input_size,output,output_size,&g.clock):kIOReturnNotReady;\n'),
    ):
        require(publish.count(old) == 1, f'NativeAdrenoPublish.cpp changed: {old!r}')
        publish = publish.replace(old, new)
    # baldur-gpu-turn: the display lets the GPU turn its pictures. Needs that file's globals, so it is compiled as its end.
    publish += '\n#include "BaldurGpuTurn.inc"\n'
    patched = objs_dir / 'patched/NativeAdrenoPublish.cpp'
    patched.parent.mkdir(exist_ok=True)
    patched.write_text(publish)
    cpp_sources = [patched if src.name == patched.name else src for src in cpp_sources]
    for name, edits in steps.items():
        text = (adreno_dir / name).read_text()
        for old, new in edits:
            require(text.count(old) == 1, f'{name} changed: {old!r}')
            text = text.replace(old, new)
        copy = objs_dir / 'patched' / name
        copy.write_text(text)
        cpp_sources = [copy if src.name == name else src for src in cpp_sources]

    # baldur: a hang that the GPU recovery cannot replay is thrown away, and the restart writes its fence word so
    # that everything behind it still runs: the process that submitted it would otherwise be told its work was
    # done. wait() answers kIOReturnAborted for such a fence, which NativeMetal turns into an error on that one
    # command buffer (patches/nm/0002-lost-fence.patch).
    submit = (adreno_dir / 'NativeAdrenoSubmit.cpp').read_text()
    submit_edits = (
        # A finished job's time, for its connection (GpuUse.cpp).
        ('void NativeAdrenoSubmit::noteJobTime(const Job &job,', 'extern "C" void baldur_gpu_use_job(uint64_t queue,uint64_t us,uint64_t age);\nvoid NativeAdrenoSubmit::noteJobTime(const Job &job,'),
        ('    if(!source)return;\n    const uint32_t n=native_adreno_job_time[0];\n', '    if(!source)return;\n    baldur_gpu_use_job(job.queue,us,now>job.submit_us && job.submit_us?now-job.submit_us:0);\n    const uint32_t n=native_adreno_job_time[0];\n'),
        ('extern "C" boolean_t PE_parse_boot_argn(const char *,void *,int);\n',
         'extern "C" boolean_t PE_parse_boot_argn(const char *,void *,int);\n'
         '/* baldur: the fences a GPU recovery threw away; wait() answers kIOReturnAborted for them. */\n'
         'static uint32_t baldur_lost_fences[256];\n'
         'static unsigned baldur_lost_next,baldur_lost_count;\n'
         'static bool baldurFenceLost(uint32_t fence)\n'
         '{\n'
         '    for(unsigned i=0;i<baldur_lost_count;++i)if(baldur_lost_fences[i]==fence)return true;\n'
         '    return false;\n'
         '}\n'
         'static void baldurNoteLostFence(uint32_t fence)\n'
         '{\n'
         '    if(!fence || baldurFenceLost(fence))return;\n'
         '    baldur_lost_fences[baldur_lost_next]=fence;\n'
         '    baldur_lost_next=(baldur_lost_next+1)%(sizeof baldur_lost_fences/sizeof baldur_lost_fences[0]);\n'
         '    if(baldur_lost_count<sizeof baldur_lost_fences/sizeof baldur_lost_fences[0])++baldur_lost_count;\n'
         '}\n'),
        ('    if(!attached_ || poisoned_)return kIOReturnNotReady;\n'
         '    if(hasRetiringFenceAtOrBefore(fence))return kIOReturnBusy;\n',
         '    if(!attached_ || poisoned_)return kIOReturnNotReady;\n'
         '    if(baldurFenceLost(fence))return kIOReturnAborted;\n'
         '    if(hasRetiringFenceAtOrBefore(fence))return kIOReturnBusy;\n'),
        ('        vm->noteHang(vm!=vm_);out->guilty=vm;\n',
         '        vm->noteHang(vm!=vm_);out->guilty=vm;\n        baldurNoteLostFence(hung);\n'),
        # baldur: the board is told that the GPU is needed before a single word of the ring is written: that is
        # what takes the GX vote back (IFPC), what brings the GPU out of a slumber and what ends its rest on a dark
        # panel, with the caller's lock keeping every other ring user out; and again when the job is in the ring or
        # refused. Null without baldur-gpupower.
        ('    if(!attached_ || poisoned_)return kIOReturnNotReady;\n'
         '    /* msm_ioctl_gem_submit refuses a VM a hang made unusable. */\n',
         '    if(!attached_ || poisoned_)return kIOReturnNotReady;\n'
         '    const BaldurBoardJob board;\n'
         '    /* msm_ioctl_gem_submit refuses a VM a hang made unusable. */\n'),
        ('static uint32_t baldur_lost_fences[256];\n',
         'extern "C" {void (*native_adreno_board_job)(bool comes);}\n'
         'struct BaldurBoardJob {\n'
         '    void (*const tell)(bool);\n'
         '    BaldurBoardJob():tell(native_adreno_board_job) {if(tell)tell(true);}\n'
         '    ~BaldurBoardJob() {if(tell)tell(false);}\n'
         '    BaldurBoardJob(const BaldurBoardJob &)=delete;\n'
         '    BaldurBoardJob &operator=(const BaldurBoardJob &)=delete;\n'
         '};\n'
         'static uint32_t baldur_lost_fences[256];\n'),
        # baldur-gpuhang-mode=2 (BaldurGpuHang.h): a job may work for 30 s (baldur-gpuhang-long=<s>) as long as the status register says that it works.
        ('static bool baldurFenceLost(uint32_t fence)\n',
         '#include "BaldurGpuHang.h"\n'
         'static bgh_state baldur_hang;\n'
         'static uint64_t baldur_hang_ask_until;\n'
         'static unsigned baldur_hang_lines;\n'
         'static unsigned baldurHangMode()\n'
         '{\n'
         '    static unsigned mode=~0u;\n'
         '    if(mode==~0u) {\n'
         '        unsigned value=0;\n'
         '        const unsigned chosen=PE_parse_boot_argn("baldur-gpuhang-mode",&value,sizeof value) && value==BGH_MODE_BUSY?BGH_MODE_BUSY:BGH_MODE_OLD;\n'
         '        unsigned seconds=BGH_WORKING_US/1000000u;\n'
         '        if(PE_parse_boot_argn("baldur-gpuhang-long",&seconds,sizeof seconds) && (seconds<1u || seconds>600u))seconds=BGH_WORKING_US/1000000u;\n'
         '        baldur_hang.working_us=uint64_t(seconds)*1000000u;       /* before the mode is seen: whoever sees the mode sees the cap */\n'
         '        mode=chosen;\n'
         '        if(mode==BGH_MODE_BUSY)IOLog("BALDUR GpuHang: rule 2: %u s while the GPU works, 0.5 s while it does not\\n",seconds);\n'
         '    }\n'
         '    return mode;\n'
         '}\n'
         '/* The driver\'s lock is held (publishSharedStatus). After jobs were thrown away, waiters ask the kernel for a while. */\n'
         'extern "C" bool baldur_gpu_hang_patient(void) {return baldurHangMode()==BGH_MODE_BUSY;}\n'
         '/* How often a program that ends waits for the GPU: half a second a try but the last, 2 s; so the cap on a working job and 3.5 s more. Old rule: 2 s. */\n'
         'extern "C" unsigned baldur_gpu_hang_tries(void) {return baldurHangMode()==BGH_MODE_BUSY?unsigned(bgh_working_us(&baldur_hang)/500000u)+4u:1u;}\n'
         'extern "C" bool baldur_gpu_hang_ask(uint64_t now_us) {return baldur_hang_ask_until && now_us<baldur_hang_ask_until;}\n'
         '/* A job that today\'s rule would have taken for a hang has finished. */\n'
         'static void baldurHangFinished()\n'
         '{\n'
         '    if(!baldur_hang.armed || !baldur_hang.old_rule || baldur_hang_lines>=64)return;\n'
         '    ++baldur_hang_lines;\n'
         '    IOLog("BALDUR GpuHang: fence %u finished after more than %u ms, %u of %u looks saw it work (status 0x%08x); the old rule would have "\n'
         '          "restarted the GPU\\n",baldur_hang.fence+1u,unsigned((baldur_hang.now_us-baldur_hang.armed_us)/1000u),baldur_hang.working,\n'
         '          baldur_hang.looks,baldur_hang.status);\n'
         '}\n'
         '/* True: the job behind `fence` is a hang. The words are the ones madeProgress() compares, and RBBM_STATUS. */\n'
         'static bool baldurHangJudge(NativeAdrenoRing *ring,uint32_t fence,uint32_t last,uint64_t now)\n'
         '{\n'
         '    uint32_t cp[BGH_CP_WORDS]={},words[NativeAdrenoRingStallWords]={};\n'
         '    if(baldur_hang.armed && fence!=baldur_hang.fence)baldurHangFinished();\n'
         '    if(fence>=last) {bgh_rest(&baldur_hang);return false;}\n'
         '    const bool read=!ring->progressState(cp) && !ring->bvProgressState(cp+6) && !ring->stallState(words);\n'
         '    if(!read)for(uint32_t &word:cp)word=0;\n'
         '    const bgh_verdict verdict=bgh_look(&baldur_hang,now,fence,cp,read?words[0]:0);\n'
         '    if(verdict==BGH_GO_ON)return false;\n'
         '    IOLog("BALDUR GpuHang: fence %u hangs: %s, %u ms after the first look, %u of %u looks saw it work, %u saw the CP move (status 0x%08x)\\n",\n'
         '          fence+1u,verdict==BGH_HUNG_IDLE?"nothing works any more":"it has worked too long",\n'
         '          unsigned((baldur_hang.now_us-baldur_hang.armed_us)/1000u),baldur_hang.working,baldur_hang.looks,baldur_hang.retries,baldur_hang.status);\n'
         '    bgh_rest(&baldur_hang);\n'
         '    return true;\n'
         '}\n'
         'static bool baldurFenceLost(uint32_t fence)\n'),
        ('    if(fence!=hang_fence_) {hang_fence_=fence;progress_retries_=0;return kIOReturnSuccess;}\n'
         '    if(fence>=last || madeProgress())return kIOReturnSuccess;\n',
         '    if(baldurHangMode()==BGH_MODE_BUSY) {\n'
         '        hang_fence_=fence;\n'
         '        if(!baldurHangJudge(ring(0),fence,last,clock_now_?clock_now_(clock_cookie_):0))return kIOReturnSuccess;\n'
         '    } else {\n'
         '    if(fence!=hang_fence_) {hang_fence_=fence;progress_retries_=0;return kIOReturnSuccess;}\n'
         '    if(fence>=last || madeProgress())return kIOReturnSuccess;\n'
         '    }\n'),
        # The first aid of a timed-out wait (translations dropped at 50 ms, the memory bus stopped at 200 ms) is for a stopped GPU. Where the
        # command processor stands says nothing during one long dispatch, the status register does.
        ('        const Job *const owner=find(next);\n'
         '        native_adreno_stall_kick[20]=moved;native_adreno_stall_kick[21]=0;\n',
         '        if(!moved && baldurHangMode()==BGH_MODE_BUSY) {\n'
         '            uint32_t words[NativeAdrenoRingStallWords]={};\n'
         '            if(!stalled->stallState(words) && (words[0]&BGH_STATUS_WORKING))moved=16;\n'
         '        }\n'
         '        const Job *const owner=find(next);\n'
         '        native_adreno_stall_kick[20]=moved;native_adreno_stall_kick[21]=0;\n'),
        # The other jobs of that program: their words are dropped, so the replay below gives the ring an empty job with their fence.
        # WindowServer and the kernel keep theirs.
        ('        baldurNoteLostFence(hung);\n',
         '        baldurNoteLostFence(hung);\n'
         '        if(baldurHangMode()==BGH_MODE_BUSY) {\n'
         '            const uint64_t now=clock && clock->now_us?clock->now_us(clock->cookie):0;\n'
         '            unsigned dropped=0;\n'
         '            if(vm!=vm_ && !guilty->is_ws)for(auto &job:jobs_)\n'
         '                if(job.active && !job.is_ws && job.vm==vm && (int32_t)(job.fence-hung)>0) {\n'
         '                    baldurNoteLostFence(job.fence);job.word_count=0;++dropped;\n'
         '                }\n'
         '            baldur_hang_ask_until=now?now+BGH_ASK_US:~0ull;\n'
         '            IOLog("BALDUR GpuHang: fence %u thrown away, and %u more of the same program\\n",hung,dropped);\n'
         '        }\n'),
    )
    for old_text, new_text in submit_edits:
        require(submit.count(old_text) == 1, f'NativeAdrenoSubmit.cpp changed: {old_text!r}')
        submit = submit.replace(old_text, new_text)
    patched_submit = objs_dir / 'patched/NativeAdrenoSubmit.cpp'
    patched_submit.write_text(submit)
    cpp_sources = [patched_submit if src.name == patched_submit.name else src for src in cpp_sources]
    for src in cpp_sources:
        dst = objs_dir / (src.stem + '.o')
        extra = ('-include', str(a840_dir / 'NativeAdrenoGpuContext.h')) if src.name == 'NativeAdrenoPublish.cpp' else ()
        compile_cpp(src, dst, extra)
        objects.append(dst)

    # 4. Build staged AGXAccelerator against macOS 27.3 (26C5035r) IOGraphicsFamily IOAccelerator ABI
    plan_path = tree / 'scripts/data/ioaccelerator-base-abi-26C5035r.json'
    require(plan_path.is_file(), f'Missing IOAccelerator ABI plan: {plan_path}')
    plan = json.loads(plan_path.read_text())
    require(not plan['operational_overrides'] and plan['instance_bytes'] == 136 and plan['virtual_entries'] == 272,
            'Unexpected macOS 27.3 IOAccelerator base ABI')
    acc_src = adreno_dir / 'NativeAdrenoAccelerator.cpp'
    acc_obj = objs_dir / 'NativeAdrenoAccelerator.o'
    acc_late = objs_dir / 'NativeAdrenoAccelerator.late.o'
    compile_cpp(acc_src, acc_obj)
    raw = acc_obj.read_bytes()
    syms = object_symbols(raw)
    mangled = '13IOAccelerator'
    bindings = {
        f'__ZN{mangled}C2EPK11OSMetaClass': int(plan['protected_compatible_constructor_aliases'][0], 16),
        f'__ZN{mangled}D2Ev': int(plan['nondeleting_destructor'], 16),
        f'__ZN{mangled}10gMetaClassE': int(plan['metaclass'], 16),
    }
    undefined = {n for n, _, k in syms if k == 1 and mangled in n}
    extra = undefined - set(bindings)
    require(not extra and (undefined & set(bindings)), f'Unexpected IOAccelerator imports: {sorted(extra)}')
    slide = int(plan['collection_slide'], 16)
    text, addrs = '.text\n.p2align 2\n', ''
    for name, addr in sorted(bindings.items()):
        if name not in undefined:
            continue
        if name.endswith('gMetaClassE'):
            addrs += f'.globl {name}\n.set {name}, {addr + slide:#x}\n'
        else:
            addrs += f'.globl {name}.original\n.set {name}.original, {addr + slide:#x}\n'
            text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
    (objs_dir / 'acc-bindings.S').write_text(text)
    (objs_dir / 'acc-addresses.S').write_text(addrs)
    assemble(objs_dir / 'acc-bindings.S', objs_dir / 'acc-bindings.o')
    assemble(objs_dir / 'acc-addresses.S', objs_dir / 'acc-addresses.o')
    make_late(objcopy, acc_obj, acc_late, 'NativeAdrenoAccelerator.cpp')
    objects += [acc_late, objs_dir / 'acc-bindings.o', objs_dir / 'acc-addresses.o']

    # 5. Archive into build/adreno740/libAdreno740.a
    archive = out / 'libAdreno740.a'
    archive.unlink(missing_ok=True)
    run(['xcrun', 'ar', 'rcs', str(archive), *map(str, objects)])
    print(f'SUCCESS Adreno840 (TB323FU pure UniXNU): {len(objects)} objects -> {archive} ({archive.stat().st_size} B)')


if __name__ == '__main__':
    main()
