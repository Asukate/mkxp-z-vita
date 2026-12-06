#!/usr/bin/env python3
"""Write vita-build/build.ninja: V8's target objects (from the gn arm.lean build)
recompiled with the vitasdk GCC. Generated sources (torque, snapshot, embedded
builtins) are reused from out/arm.lean/gen."""
import json, os, re, shlex, sys

HERE = os.path.dirname(os.path.abspath(__file__))
# Work folder with the V8 checkout in v8/ and compdb-arm.json (see README.md).
WORK = os.environ.get('V8_WORK', os.getcwd())
V8 = os.path.join(WORK, 'v8')
OUT = os.path.join(V8, 'out', 'arm.lean')
SDK = os.environ.get('VITASDK', '/usr/local/vitasdk')
BUILD = os.path.join(WORK, 'vita-build')

DROP_DEFINES = re.compile(r'^(CRC32_ARMV8_CRC32|ARMV8_OS_LINUX|USE_|_LIBCPP|_LIBCXXABI|CR_|_FORTIFY_SOURCE|V8_ENABLE_FUZZTEST|V8_WIN64_UNWINDING_INFO|'
                          r'__DATE__|__TIME__|__TIMESTAMP__|V8_ENABLE_MAGLEV_GRAPH_PRINTER)')
SKIP_OBJ = re.compile(r'^obj/(buildtools|d8|test)/|elf_mem_image|vdso_support|failure_signal_handler|time_zone_libc|'
                      r'zlib_arm_crc32/')
# Linux-only sources replaced by our own
SKIP_SRC = re.compile(r'src/base/platform/platform-linux\.cc$|src/base/debug/stack_trace_posix\.cc$')
EXTRA_SRC = [os.path.join(HERE, 'vita-src', f) for f in ('platform-vita.cc', 'stack_trace_vita.cc')]

ARCH = ('-march=armv7-a -mtune=cortex-a9 -mfpu=neon -mfloat-abi=hard -mthumb '
        '-ffunction-sections -fdata-sections -fno-strict-aliasing -fno-delete-null-pointer-checks '
        '-fno-math-errno -ffp-contract=off -fno-omit-frame-pointer -O2 -w')
COMMON_DEFS = '-D__vita__ -DV8_VITA=1'

def main():
    db = json.load(open(os.path.join(WORK, 'compdb-arm.json')))
    by_out = {e['output']: e for e in db}
    objs = [l.strip() for l in open(os.path.join(HERE, 'd8-objs.txt')) if l.startswith('obj/')]
    rules = []
    lines = ['ninja_required_version = 1.7',
             'cxx = %s/bin/arm-vita-eabi-g++' % SDK,
             'cc = %s/bin/arm-vita-eabi-gcc' % SDK,
             'rule cxx\n  command = $cxx -MMD -MF $out.d $flags -c $in -o $out\n  depfile = $out.d\n  deps = gcc\n  description = CXX $out',
             'rule cc\n  command = $cc -MMD -MF $out.d $flags -c $in -o $out\n  depfile = $out.d\n  deps = gcc\n  description = CC $out',
             'rule asm\n  command = $cc $flags -c $in -o $out\n  description = ASM $out',
             'rule ar\n  command = rm -f $out && %s/bin/arm-vita-eabi-ar rcs $out @$out.rsp\n  rspfile = $out.rsp\n  rspfile_content = $in\n  description = AR $out' % SDK]
    built = []; skipped = 0; seen_src = set()
    def add(src, outname, kind, defs, incs, std):
        flags = ' '.join([ARCH, COMMON_DEFS] + ['-D' + d for d in defs] + ['-I' + i for i in incs])
        if kind == 'cxx':
            flags += ' ' + std + ' -fno-exceptions -fno-rtti'
        o = os.path.join(BUILD, outname)
        lines.append('build %s: %s %s\n  flags = %s' % (o, kind, src, flags))
        built.append(o)
    first = None
    for ob in objs:
        if SKIP_OBJ.search(ob):
            skipped += 1; continue
        e = by_out.get(ob)
        if e is None:
            print('no compile command for', ob, file=sys.stderr); continue
        args = shlex.split(e['command'])
        src = os.path.normpath(os.path.join(OUT, e['file']))
        if SKIP_SRC.search(src):
            skipped += 1; continue
        defs = [a[2:] for a in args if a.startswith('-D') and not DROP_DEFINES.match(a[2:])]
        incs = [os.path.normpath(os.path.join(OUT, a[2:])) for a in args if a.startswith('-I')
                and 'libc++' not in a]
        std = next((a for a in args if a.startswith('-std=')), '-std=c++20').replace('-std=c++', '-std=gnu++')
        kind = 'asm' if src.endswith('.S') else ('cc' if src.endswith('.c') else 'cxx')
        if kind == 'cc': std = ''
        add(src, ob, kind, defs, incs, std)
        if first is None and kind == 'cxx': first = (defs, incs, std)
    for src in EXTRA_SRC:
        add(src, 'obj/vita/' + os.path.basename(src)[:-3] + '.o', 'cxx', first[0], first[1], first[2])
    lines.append('build %s/libv8_vita.a: ar %s' % (BUILD, ' '.join(built)))
    lines.append('default %s/libv8_vita.a' % BUILD)
    os.makedirs(BUILD, exist_ok=True)
    open(os.path.join(BUILD, 'build.ninja'), 'w').write('\n'.join(lines) + '\n')
    print('objects %d, skipped %d' % (len(built), skipped))

main()
