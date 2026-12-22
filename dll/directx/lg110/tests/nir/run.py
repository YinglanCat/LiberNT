#!/usr/bin/env python3
# PROJECT:     LiberNT LG110 tests
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Run the D3D to NIR tests using existing Mesa and vkd3d generated files
# COPYRIGHT:   Copyright 2026 LiberNT

import argparse
import os
import re
import resource
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[4]
DWM = ROOT / 'base/system/dwm'
MESA = ROOT / 'submodules/mesa'
FRONT = MESA / 'src/gallium/frontends/d3d10umd'
VKD3D = ROOT / 'sdk/lib/3rdparty/vkd3d'
HOST = ROOT / 'submodules/host-tests/hostwdk/include'


def dwm_entries():
    runtime = (DWM / 'gpud3d.cpp').read_text().split('BOOL CreateShaders()', 1)[-1].split('\n}', 1)[0]
    names = list(dict.fromkeys(re.findall(r'"(\w+[VP]S)"', runtime)))
    definitions = re.findall(r'^\s*"(?:Vertex|float4) (\w+[VP]S)\(',
                             (DWM / 'gpud3dshader.h').read_text(), re.M)
    if not names or sorted(names) != sorted(definitions):
        raise SystemExit(f'DWM entry mismatch: CreateShaders={names}, HLSL={definitions}')
    return names


def sources(directory, names):
    return [directory / (name + '.c') for name in names.split()]


def mesa_sources(generated):
    src = MESA / 'src'
    compiler = src / 'compiler'
    yield from sources(src / 'util', '''
        blob double float8 half_float hash_table memstream mesa-blake3 os_file os_misc ralloc
        range_minimum_query rb_tree set simple_mtx softfloat u_call_once u_cpu_detect u_debug
        u_dynarray u_printf u_thread u_vector u_worklist''')
    yield from sources(src / 'util/blake3', 'blake3 blake3_dispatch blake3_portable')
    yield from sources(compiler, 'glsl_types shader_enums')
    yield from sources(compiler / 'spirv', '''
        spirv_to_nir vtn_alu vtn_amd vtn_cfg vtn_cmat vtn_debug vtn_glsl450 vtn_opencl
        vtn_structured_cfg vtn_subgroup vtn_variables''')
    yield from sources(compiler / 'nir', '''
        nir nir_builder nir_builtin_builder nir_clone nir_control_flow nir_convert_address_format
        nir_deref nir_divergence_analysis nir_dominance nir_dominance_lca nir_format_convert
        nir_from_ssa nir_functions nir_gather_info nir_gather_types nir_instr_set nir_linking_helpers
        nir_liveness nir_loop_analyze nir_lower_alu nir_lower_alu_width nir_lower_array_deref_of_vec
        nir_lower_continue_constructs nir_lower_double_ops nir_lower_explicit_io nir_lower_global_vars_to_local
        nir_lower_goto_ifs nir_lower_int64 nir_lower_io nir_lower_io_array_vars_to_elements
        nir_lower_io_vars_to_temporaries nir_lower_is_helper_invocation nir_lower_memcpy
        nir_lower_non_uniform_access nir_lower_packing nir_lower_phis_to_scalar nir_lower_reg_intrinsics_to_ssa
        nir_lower_returns nir_lower_samplers nir_lower_system_values nir_lower_sysvals_to_varyings nir_lower_tex
        nir_lower_var_copies nir_lower_variable_initializers nir_lower_vars_to_ssa nir_metadata
        nir_opt_constant_folding nir_opt_copy_prop_vars nir_opt_copy_propagate nir_opt_cse nir_opt_dce
        nir_opt_dead_cf nir_opt_dead_write_vars nir_opt_if nir_opt_loop_unroll nir_opt_non_uniform_access
        nir_opt_remove_phis nir_opt_undef nir_phi_builder nir_print nir_range_analysis nir_remove_dead_variables
        nir_repair_ssa nir_search nir_serialize nir_split_per_member_structs nir_split_var_copies nir_sweep
        nir_to_lcssa nir_validate''')
    yield from sources(generated / 'src', '''
        compiler/builtin_types compiler/nir/nir_constant_expressions compiler/nir/nir_intrinsics
        compiler/nir/nir_opcodes compiler/nir/nir_opt_algebraic compiler/spirv/spirv_info
        compiler/spirv/vtn_gather_types util/format/u_format_table''')


def includes(*paths):
    return ['-I' + str(path) for path in paths]


def build(args, work):
    mirror = args.host_build / 'hostwdk-mirror'
    rt = args.host_build / 'CMakeFiles/hostwdk_rt.dir/hostwdk/hostrt.c.o'
    gen = args.build / 'sdk/lib/3rdparty/vkd3d'
    vk = (sources(VKD3D / 'libs/vkd3d-common', 'debug memory') +
          sorted((VKD3D / 'libs/vkd3d-shader').glob('*.c')) +
          sources(gen, 'hlsl.tab hlsl.yy preproc.tab preproc.yy'))
    common = '''-O0 -ffunction-sections -fdata-sections -fno-strict-aliasing -D_GNU_SOURCE
        -Wno-ignored-attributes -Wno-macro-redefined -Wno-pragma-pack -Wno-microsoft-enum-value
        -Wno-incompatible-pointer-types-discards-qualifiers -Wno-unknown-pragmas'''.split()
    host = '''-D_WIN32_WINNT=0x0A00 -D_AMD64_ -D_M_AMD64 -D_WIN64 -DNTDDI_VERSION=0x0A000010
        -D__ROS_LONG64__ -fshort-wchar -fms-extensions -mcx16 -DWIN32_LEAN_AND_MEAN'''.split()
    host += ['-include', ROOT / 'sdk/include/vcruntime/ntwidth.h', '-include', HOST / 'hostprelude.h']
    host += includes(HOST, mirror)
    host += ['-idirafter' + str(root / 'sdk/include' / folder) for root in (args.build, ROOT)
             for folder in ('psdk', 'ddk', 'xdk', 'libernt', 'ndk', 'libernt/libs', 'dxsdk', 'vcruntime', '')]
    vflags = host + includes(VKD3D, VKD3D / 'include', VKD3D / 'include/private',
                             VKD3D / 'libs/vkd3d-common', VKD3D / 'libs/vkd3d-shader', gen, ROOT / 'sdk/include/reactos')
    vflags += '''-DLIBVKD3D_SHADER_SOURCE -D_locale_t=locale_t -D_create_locale(c,x)=newlocale(LC_ALL_MASK,x,0)
        -D_free_locale=freelocale -DHAVE_STRTOF_L -DHAVE_NEWLOCALE -DHAVE_STRTOD_L -DWINE_NO_NAMELESS_EXTENSION'''.split()
    folders = '''src/compiler/nir src/compiler/spirv src/compiler src include src/util src/util/format
                 src/gallium/include src/gallium/auxiliary include/winddk'''.split()
    mesa = includes(*(root / folder for folder in folders for root in (args.mesa_build, MESA)))
    mesa += ['-DHAVE_' + feature for feature in '''
        UNISTD_H SYSCONF SYS_SYSINFO_H STRUCT_TIMESPEC TIMESPEC_GET ENDIAN_H PTHREAD PTHREAD_SETAFFINITY
        STRTOF STRTOD_L POSIX_MEMALIGN MEMFD_CREATE UINT128 FUNC_ATTRIBUTE_PACKED FUNC_ATTRIBUTE_FORMAT
        FUNC_ATTRIBUTE_CONST FUNC_ATTRIBUTE_PURE FUNC_ATTRIBUTE_UNUSED FUNC_ATTRIBUTE_NORETURN
        FUNC_ATTRIBUTE_RETURNS_NONNULL __BUILTIN_CLZ __BUILTIN_CLZLL __BUILTIN_FFS __BUILTIN_FFSLL
        __BUILTIN_POPCOUNT __BUILTIN_POPCOUNTLL __BUILTIN_UNREACHABLE __BUILTIN_EXPECT __BUILTIN_BSWAP32
        __BUILTIN_BSWAP64 __BUILTIN_TYPES_COMPATIBLE_P PTHREAD_CONDATTR_SETCLOCK PTHREAD_SETNAME_NP
        FLOCK ZLIB C11_THREADS QSORT_R GFX_COMPUTE'''.split()]
    mesa += '''-DUSE_GCC_ATOMIC_BUILTINS -DMESA_DEBUG=1 -DBLAKE3_NO_AVX512 -DBLAKE3_NO_AVX2
               -DBLAKE3_NO_SSE2 -DBLAKE3_NO_SSE41'''.split()
    # Parse the host C++ and Gallium headers before the WDK prelude defines SAL and Win32 macros.
    prelude = '''algorithm vector cmath cstring pipe/p_context.h pipe/p_screen.h util/u_inlines.h
                 compiler/nir/nir.h compiler/nir/nir_builder.h'''.split()
    front = [arg for header in prelude for arg in ('-include', header)] + mesa + host
    front += includes(FRONT, VKD3D / 'include', DWM)
    front += '''-DNOMINMAX -DHAVE_VKD3D_SHADER=1 -DDXGKDDI_INTERFACE_VERSION=0x11007
                -DD3D_UMD_INTERFACE_VERSION=0x6003'''.split()
    tasks = [(FRONT / 'ShaderNIR.cpp', front), (HERE / 'main.cpp', front)]
    tasks += [(src, []) for src in sources(HERE.parent.parent, 'shader vertex')]
    tasks += [(src, vflags) for src in vk] + [(src, mesa) for src in mesa_sources(args.mesa_build)]
    if args.lg1xx:
        driver = args.lg1xx / 'src/userspace/mesa-lg1xx/src/gallium/drivers/lg1xx'
        aco = driver / 'lg1xx_aco'
        backend = mesa + includes(driver, aco) + ['-DLG1XX_HAVE_NIR', '-DLG1XX_ACO_LINKED']
        tasks[1] = (HERE / 'main.cpp', front + includes(driver) + ['-DLG110_TEST_ISA'])
        files = [HERE / 'isa.c', driver / 'lg1xx_compiler.c', driver / 'lg1xx_encoder.c',
                 aco / 'instruction_selection/lg1xx_aco_isel.cpp']
        files += [aco / f'lg1xx_aco_{part}.cpp' for part in ('assembler', 'ir', 'pipeline', 'ra', 'scheduler')]
        tasks += [(src, backend) for src in files]
        tasks += [(src, mesa) for src in sources(MESA / 'src/compiler/nir', '''
            nir_lower_indirect_derefs_to_if_else_trees nir_opt_peephole_select nir_lower_io_indirect_loads
            nir_recompute_io_bases nir_io_add_xfb_info nir_lower_io_to_scalar''')]
    for path in [mirror, rt, args.build / 'sdk/include/psdk/d3dcommon.h', *(src for src, _ in tasks)]:
        if not path.exists():
            raise SystemExit(f'Missing build input: {path}')

    def compile_one(task):
        src, flags = task
        obj = work / (src.name + '.o')
        compiler = [args.cxx, '-std=gnu++17'] if src.suffix == '.cpp' else [args.cc, '-std=gnu11']
        result = subprocess.run([*compiler, *common, *flags, '-c', src, '-o', obj], stderr=subprocess.PIPE)
        if result.returncode or src.parent == HERE:
            sys.stderr.buffer.write(result.stderr)
        if result.returncode:
            raise SystemExit(f'Compilation failed: {src}')
        return obj

    with ThreadPoolExecutor(args.jobs) as pool:
        objects = list(pool.map(compile_one, tasks))
    exe = work / 'nir-test'
    link = subprocess.run([args.cxx, '-Wl,--gc-sections', *objects, rt, '-o', exe, '-lm', '-lz', '-pthread'])
    if link.returncode:
        raise SystemExit('Linking the host NIR test failed')
    return exe


def run_integer_isa(code, u, v):
    if code[:5] != [0xd400097c, 0xdc000002, 0xdc010003, 0xdd000102, 0xdd010103]:
        raise SystemExit('Unexpected interpolation prologue')
    vgpr = {2: u, 3: v}
    sgpr = {0xc1: 0xffffffff, **{0x80 + i: i for i in range(65)}}
    i = 5
    while i < len(code) - 3:
        op = code[i]
        i += 1
        dst, src = op & 255, (op >> 8) & 255
        if op == 0xe000000c:
            continue
        if op >> 16 == 0xd901:
            vgpr[dst] = vgpr[src]
            continue
        if op & 0xffff00ff == 0xd401006a:
            sgpr[dst] = sgpr[src]
            continue
        args = code[i]
        i += 1
        if op & 0xff00ffff == 0xc9000402:
            if args not in (0, 16, 32, 48):
                raise SystemExit(f'Out-of-range uniform offset {args}')
            base = (op >> 16) & 255
            for lane in range(4):
                sgpr[base + lane] = 100 + args // 4 + lane
            continue
        a = (vgpr if op & 1 else sgpr)[args & 255]
        b = (vgpr if op & 8 else sgpr)[(args >> 8) & 255]
        dst = args >> 24
        if op == 0xe80c2001:
            sgpr[dst] = a == b
        elif op == 0xe8041009:
            sgpr[dst] = a < b
        elif op in (0xe8100040, 0xe8100041) and (args >> 16) & 255 == 0x6a:
            vgpr[dst] = b if sgpr[0x6a] else a
        elif op == 0xe8113001:
            vgpr[dst] = a & b
        elif op == 0xe8115001:
            vgpr[dst] = a ^ b
        elif op == 0xe8119001:
            vgpr[dst] = (a + b) & 0xffffffff
        else:
            raise SystemExit(f'Unexpected integer probe instruction {op:08x} {args:08x}')
    if i != len(code) - 3 or code[i] != 0xf000180f or code[-1] != 0xe0000001:
        raise SystemExit('Unexpected integer probe export')
    return [vgpr[(code[i + 1] >> shift) & 255] for shift in range(0, 32, 8)]


def check_lowering(exe, runtime):
    source = (HERE / 'sample.hlsl').read_bytes()

    def probe(entry, error=None, single_mip=True):
        options = ['--single-mip'] if single_mip else []
        result = subprocess.run([exe, *options, entry, entry], input=source, env=runtime, capture_output=True)
        output = result.stdout.decode()
        prefix = rf'^  {entry}\s+raw=(?:yes|no) ISA'
        if error:
            if result.returncode == 1 and re.search(prefix + rf' rejected: {error}$', output, re.M):
                return
        elif result.returncode == 0:
            if entry == 'Indexed':
                bindings = 'CB=3 bytes=64 indexed=1 b2i=0 kill=0 SRV=-1 sampler=-1 lod0=0'
            elif entry == 'BoolToInt':
                bindings = 'CB=-1 bytes=0 indexed=0 b2i=1 kill=0 SRV=-1 sampler=-1 lod0=0'
            else:
                bindings = f"SRV=5 sampler=1 lod0={int(entry == 'ZeroLod')}"
            match = re.search(prefix + rf'=(\d+) .* {bindings}$', output, re.M)
            words = re.findall(r'^[0-9a-f]{8}(?: [0-9a-f]{8})*$', output, re.M)
            code = ' '.join(words).split()
            if match and len(code) == int(match[1]):
                return [int(word, 16) for word in code]
        sys.stderr.buffer.write(result.stdout + result.stderr)
        raise SystemExit(f'{entry}: expected {error or "valid ISA"} (single-mip={single_mip})')

    zero = probe('ZeroLod')
    if zero.count(0xf4800f00) != 4 or zero != probe('Implicit'):
        raise SystemExit('SampleLevel(..., 0) and Sample emitted different ISA')
    probe('ZeroLod', 'explicit-lod', single_mip=False)
    probe('ExplicitLod', 'nonzero-lod')
    probe('DynamicLod', 'dynamic-lod')
    probe('OffsetLod', 'sample-offset')
    probe('Biased', 'sample-bias')
    print(f'LOD PASS: SampleLevel(..., 0) == Sample ({len(zero)} DWORDs); '
          'rejected missing contract, nonzero LOD, dynamic LOD, offset and bias')

    index = probe('Indexed')
    for i in range(8):
        first = 100 + 4 * (i & 3)
        if run_integer_isa(index, 0x3f800000 + i, 0) != list(range(first, first + 4)):
            raise SystemExit(f'Wrong table selection for index {i}')
    boolean = probe('BoolToInt')
    for u, v in [(0.25, 0.75), (0.5, 0.5), (1.0, -0.5)]:
        bit = int(u < v)
        if run_integer_isa(boolean, u, v) != [bit, (-bit) & 0xffffffff, 7 + bit, bit]:
            raise SystemExit(f'Wrong boolean conversion for {u}, {v}')
    probe('Unbounded', 'dynamic-ubo')
    probe('WideIndex', 'dynamic-ubo')
    probe('TwoBuffers', 'multiple-ubos')
    probe('TwoPairs', 'multiple-sample-pairs')
    probe('TwoSamples', 'multiple-samples')
    probe('DiscardAll', 'demote')
    print(f'ISA PASS: masked UBO ({len(index)} DWORDs, 8 inputs), b2i32 ({len(boolean)} DWORDs, 3 inputs); '
          'rejected unbounded/wide UBO, multiple buffers, sample pairs, samples and unconditional discard')


def main():
    parser = argparse.ArgumentParser(description='Offline SM4 to Mesa NIR regression (Linux x86-64, Clang)')
    env = os.environ
    mesa = env.get('MESA_BUILD') or (Path(env['LA64_HOME']) / 'mesa/mesa-build' if 'LA64_HOME' in env else None)
    host = Path(env['B']) / 'host-tests' if 'B' in env else None
    parser.add_argument('--mesa-build', type=Path, default=mesa, required=not mesa, help='Mesa generated source tree')
    parser.add_argument('--host-build', type=Path, default=host, required=not host, help='host-tests build directory')
    parser.add_argument('--build', type=Path, default=env.get('F'), required='F' not in env, help='LiberNT build directory')
    parser.add_argument('--cc', default=shutil.which('clang-21') or 'clang')
    parser.add_argument('--cxx', default=shutil.which('clang++-21') or 'clang++')
    parser.add_argument('-j', '--jobs', type=int, default=min(8, os.cpu_count() or 1))
    parser.add_argument('--lg1xx', type=Path, help='lg110-open-gpu checkout (tested db2c49b86b94); require ISA for the baseline subset and --ps')
    parser.add_argument('--single-mip', action='store_true',
                        help='assume LG110 mip-0-only 2D views, clamp, identical point or linear MIN/MAG, '
                             'zero bias and LOD range including 0; lower only offset-free constant SampleLevel(..., 0)')
    parser.add_argument('--ps', type=Path, help='also compile a standalone ps_4_0 HLSL source')
    parser.add_argument('--entry', default='main', help='entry point for --ps')
    parser.add_argument('--dump', default='', help='print NIR and any generated LG110 words for a named entry')
    args = parser.parse_args()
    if args.single_mip and not args.lg1xx:
        parser.error('--single-mip requires --lg1xx')
    if args.jobs < 1:
        parser.error('expected a positive job count')
    names = dwm_entries()
    extra = args.entry if args.ps else ''
    if args.dump and args.dump not in names + ['ArithmeticPS', 'SamplePS', extra]:
        parser.error('unknown shader: ' + args.dump)
    data = args.ps.read_bytes() if args.ps else b''
    if args.ps and (not extra or not data or b'\0' in data):
        parser.error('expected a nonempty entry name and text HLSL source')
    resource.setrlimit(resource.RLIMIT_CORE, (0, resource.getrlimit(resource.RLIMIT_CORE)[1]))
    with tempfile.TemporaryDirectory(prefix='lg110-nir-', dir='/tmp') as tmp:
        env.update(CCACHE_DISABLE='1', TMPDIR=tmp, NIR_DEBUG='')
        exe = build(args, Path(tmp))
        runtime = {k: v for k, v in env.items() if not k.startswith('LG1XX_')}
        options = ['--single-mip'] if args.single_mip else []
        result = subprocess.run([exe, *options, args.dump, extra, *names], input=data, env=runtime)
        if result.returncode:
            raise SystemExit(f'Offline shader test failed ({result.returncode})')
        if args.single_mip:
            check_lowering(exe, runtime)
        print(f'NIR PASS: {len(names)} DWM shaders with LG110 rectangle translation, {2 + bool(extra)} independent pixel shaders')


if __name__ == '__main__':
    main()
