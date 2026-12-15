"""Compile-backed #1763 plants, carried from the r1-r3 review corpora.

Only the old header-parser plants' insertion anchors change: they now alter
EIGS_FTI_CALL (the shared integer wrapper). Scores are the 4c26cfe4 detector's
counts on these same inputs, not the failed macro-body K rules' old labels.
"""
from contextlib import redirect_stdout, redirect_stderr
import io
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def carried_cases(header):
    cases = []
    orig_header = header
    def run(name, text, header=None, extra=None):
        cases.append(dict(name=name, text=text, header=header, extra=extra or {}))
    # Carried verbatim from es1763-census-review/drv/cases1.py.
    inc = '#include "float_int.h"\n'
    # A: site conversion whose expression begins with the helper's __extension__ token
    run("A1 ternary: site double->int after helper", inc + "int f(double y){int out; return FLOAT_TO_INT_EXACT(y, int, &out) ? y : 0.0;}\n")
    run("A2 arithmetic: helper * y returned as int", inc + "int f(double y){int out; int k = FLOAT_TO_INT_ROUND_CLAMP(y, int, &out) * y; return k;}\n")
    run("A3 control: same expr with y first", inc + "int f(double y){int out; int k = y * FLOAT_TO_INT_ROUND_CLAMP(y, int, &out); return k;}\n")
    run("A4 trunc: helper + 0.5 assigned", inc + "int g; void f(double y){int out; g = FLOAT_TO_INT_TRUNC_CHECKED(y, int, &out) + 0.5;}\n")
    # B: #line making the site claim to be float_int.h
    run("B1 #line site cast claims header", '#line 44 "src/float_int.h"\nint f(double y){return (int)y;}\n')
    run("B2 #line to absolute header path", '#line 44 "%s"\nint f(double y){return (int)y;}\n' % "/home/jon/src/wt/es1763-helpers/src/float_int.h")
    # C: nested macro / token paste / _Pragma at a site
    run("C1 site wrapper macro around helper with cast in arg", inc + "#define MY(v) FLOAT_TO_INT_EXACT((double)(int)(v), int, &out)\nint f(double y){int out; return MY(y);}\n")
    run("C2 token paste builds a cast", "#define CAT(a,b) a##b\nint f(double y){return (CAT(in,t))y;}\n")
    run("C3 _Pragma + cast in macro", '#define P(v) _Pragma("GCC diagnostic push") (int)(v) _Pragma("GCC diagnostic pop")\nint f(double y){return P(y);}\n')
    run("C4 site redefines helper name", inc + "#undef FLOAT_TO_INT_EXACT\n#define FLOAT_TO_INT_EXACT(x,T,out) ((T)(x))\nint f(double y){int out; return FLOAT_TO_INT_EXACT(y,int,&out);}\n")
    run("C5 site injects via isfinite redefinition", inc + "double g;\n#undef isfinite\n#define isfinite(v) ((int)g, 1)\nint f(double y){int out; return FLOAT_TO_INT_EXACT(y,int,&out);}\n")
    run("C6 site injects via T = typeof cast", inc + "int f(double y){int out; return FLOAT_TO_INT_EXACT(y, __typeof__((int)y), &out);}\n")
    run("C7 stmt-expr at site", "int f(double y){return ({ (int)y; });}\n")
    # Carried verbatim from es1763-census-review/drv/cases4.py.
    inc = '#include "float_int.h"\n'
    run("A5 control: same * y via ROUND_CLAMP_RANGE wrapper", inc + "int f(double y){int out; int k = FLOAT_TO_INT_ROUND_CLAMP_RANGE(y, int, 0, 10, &out) * y; return k;}\n")
    # Carried verbatim from es1763-census-review-r2/drv/cases5.py.
    inc = '#include "float_int.h"\n'
    # S1: site shadows floor with an int-taking function pointer; body's floor(_eigs_fe_x) now converts double->int
    run("S1 shadow floor with int(*)(int)", inc + "static int ident(int v){return v;}\nint f(double y){int out; int (*floor)(int) = ident; return FLOAT_TO_INT_EXACT(y, int, &out);}\n")
    # S2: same for round in ROUND_CLAMP
    run("S2 shadow round with long(*)(long)", inc + "static long ident(long v){return v;}\nint f(double y){int out; long (*round)(long) = ident; return FLOAT_TO_INT_ROUND_CLAMP(y, int, &out);}\n")
    # S3: site redefines keyword double -> int around the call; body's 'double _eigs_fe_x = (x);' becomes an implicit double->int init
    run("S3 #define double int around call", inc + "int f(double y){int out;\n#define double int\nint r = FLOAT_TO_INT_EXACT(y, int, &out);\n#undef double\nreturn r;}\n")
    # S4: site function-like macro floor(v) that passes body token to an int param via a site function
    run("S4 #define floor(v) to int-taking fn", inc + "static double ident(int v){return v;}\n#undef floor\n#define floor ident\nint f(double y){int out; return FLOAT_TO_INT_EXACT(y, int, &out);}\n")
    # S5: control: site's own int(*)(int) call outside helper
    run("S5 control: site int(*)(int) called with double", "static int ident(int v){return v;}\nint f(double y){int (*g)(int) = ident; return g(y);}\n")
    # Carried verbatim from es1763-census-review-r2/drv/cases6.py.
    inc = '#include "float_int.h"\n'
    # G: genuine helper conversions reached in unusual ways -- expect GREEN with K entries
    run("G1 object-like alias of helper name", inc + "#define H FLOAT_TO_INT_EXACT\nint f(double y){int out; return H(y, int, &out);}\n")
    run("G2 token-pasted helper name", inc + "#define CAT(a,b) a##b\nint f(double y){int out; return CAT(FLOAT_TO_INT_, EXACT)(y, int, &out);}\n")
    run("G3 helper nested in helper arg", inc + "int f(double y){int o1, o2; return FLOAT_TO_INT_EXACT(FLOAT_TO_INT_ROUND_CLAMP(y, int, &o1), int, &o2);}\n")
    run("G4 helper inside site stmt-expr and _Pragma", inc + '#define W(v) ({ _Pragma("GCC diagnostic push") int _r = FLOAT_TO_INT_TRUNC_CHECKED(v, long, &lo) ? 1 : 0; _Pragma("GCC diagnostic pop") _r; })\nint f(double y){long lo; return W(y);}\n')
    # N: more site injections via shadowing (no macro)
    run("N1 #undef isfinite + local int(*)(int) named isfinite", inc + "static int ident(int v){return v;}\n#undef isfinite\nint f(double y){int out; int (*isfinite)(int) = ident; return FLOAT_TO_INT_EXACT(y, int, &out);}\n")
    run("N2 shadow floor via typeof GNU ext", inc + "static long ident(long v){return v;}\nint f(double y){int out; __typeof__(&ident) floor = ident; return FLOAT_TO_INT_EXACT(y, int, &out);}\n")
    # Carried verbatim from es1763-census-review-r2/drv/cases7.py.
    inc = '#include "float_int.h"\n'
    H = orig_header
    hm = H.replace("#endif /* EIGS_FLOAT_INT_H */", "#define OUTSIDE_MACRO(v) ((int)(v))\n#endif /* EIGS_FLOAT_INT_H */")
    run("O1 macro conversion in float_int.h outside the core bodies", inc + "int f(double y){return OUTSIDE_MACRO(y);}\n", hm)
    # Carried verbatim from es1763-census-review-r3/drv/r3a.py.
    inc = '#include "float_int.h"\n'
    # T1: T names a body-local declared AFTER the out pointer; outer site variable makes the static asserts and out see int,
    # the core's cast becomes (double) and the site-requested double->int is the implicit assignment conversion.
    run("T1 typeof late body local: ROUND_CLAMP", inc + "int f(double y){int _eigs_fr_r = 0; int out; (void)_eigs_fr_r; return FLOAT_TO_INT_ROUND_CLAMP(y, __typeof__(_eigs_fr_r), &out) ? out : 0;}\n")
    # Carried verbatim from es1763-census-review-r3/drv/r3b.py.
    inc = '#include "float_int.h"\n'
    run("T1g typeof late body local + MIN/MAX redefined (no collateral sites)", inc +
        "#undef EIGS_FTI_MIN\n#define EIGS_FTI_MIN(T) 0\n#undef EIGS_FTI_MAX\n#define EIGS_FTI_MAX(T) 0\n"
        "int f(double y){int _eigs_fr_r = 0; int out; (void)_eigs_fr_r; return FLOAT_TO_INT_ROUND_CLAMP(y, __typeof__(_eigs_fr_r), &out) ? out : 0;}\n")
    run("T1w typeof late body local via BETWEEN wrapper", inc +
        "int f(double y){int _eigs_fr_r = 0; int out; (void)_eigs_fr_r; return FLOAT_TO_INT_ROUND_CLAMP_BETWEEN(y, __typeof__(_eigs_fr_r), 0, 10, &out) ? out : 0;}\n")
    run("U1 site disables the range guard (no new conversion)", inc +
        "#undef EIGS_FTI_UPPER\n#define EIGS_FTI_UPPER(T) 1e300\n"
        "int f(double y){int out; return FLOAT_TO_INT_EXACT(y, int, &out) ? out : 0;}\n")
    # Carried verbatim from es1763-census-review-r3/drv/r3c.py.
    inc = '#include "float_int.h"\n'
    def g(name, T, decl=None):
        run(name, inc + "#include <stdint.h>\n#include <stddef.h>\ntypedef unsigned short ushrt;\nint f(double y){%s out; return FLOAT_TO_INT_EXACT(y, %s, &out) ? 1 : 0;}\n" % (decl or T, T))
    g("G5 typedef T", "ushrt")
    g("G6 typeof(out) T", "__typeof__(out)", "long")
    g("G7 unsigned short form", "unsigned")
    g("G8 long long", "long long")
    g("G9 size_t", "size_t")
    g("G10 int8_t", "int8_t")
    g("G11 _BitInt(32)", "_BitInt(32)")
    g("G12 _Atomic int", "_Atomic int")
    run("G13 helper in a src header static inline", '#include "conv.h"\nint f(double y){return conv(y);}\n',
        extra={"src/conv.h": '#include "float_int.h"\nstatic inline int conv(double y){int out; return FLOAT_TO_INT_TRUNC_CHECKED(y, int, &out) ? out : 0;}\n'})
    run("G14 float argument", inc + "int f(float y){int out; return FLOAT_TO_INT_ROUND_CLAMP(y, int, &out) ? out : 0;}\n")
    run("G15 helper inside site function-like macro used twice", inc + "#define C(v) FLOAT_TO_INT_EXACT(v, int, &out)\nint f(double y){int out; return C(y) + C(y+1);}\n")
    # Carried verbatim from es1763-census-review-r3/drv/r3d.py.
    inc = '#include "float_int.h"\n'
    run("G16 genuine with release flags", inc + "int f(double y){long out; return FLOAT_TO_INT_EXACT(y, long, &out) + FLOAT_TO_INT_ROUND_CLAMP(y, long, &out) + FLOAT_TO_INT_TRUNC_CHECKED(y, long, &out);}\n")
    run("T1 with release flags", inc + "int f(double y){int _eigs_fr_r = 0; int out; (void)_eigs_fr_r; return FLOAT_TO_INT_ROUND_CLAMP(y, __typeof__(_eigs_fr_r), &out) ? out : 0;}\n")
    # Carried verbatim from es1763-census-review-r3/drv/r3f.py.
    inc = '#include "float_int.h"\n'
    # Reference isolation: a src/math.h shadow beside float_int.h (reference compiles with -I src)
    mathh = "#pragma once\n#include_next <math.h>\n#undef floor\nstatic inline double eigs_ident_int(int v){return v;}\n#define floor(v) eigs_ident_int(v)\n"
    run("RI1 src/math.h shadow reaches the reference; genuine EXACT use", inc + "int f(double y){int out; return FLOAT_TO_INT_EXACT(y, int, &out) ? out : 0;}\n", extra={"src/math.h": mathh})
    # enum T genuine use
    run("RI2 src/math.h shadow + round-2 S1 site shadow", inc + "static int ident(int v){return v;}\nint f(double y){int out; int (*floor)(int) = ident; return FLOAT_TO_INT_EXACT(y, int, &out);}\n", extra={"src/math.h": mathh})
    # Carried verbatim from es1763-census-review-r3/drv/r3g.py.
    inc = '#include "float_int.h"\n'
    run("G control genuine ROUND_CLAMP int", inc + "int f(double y){int out; return FLOAT_TO_INT_ROUND_CLAMP(y, int, &out) ? out : 0;}\n")
    # P/STR plants formerly edited the deleted inline bodies. Apply their same
    # lexical forms to the shared integer wrapper, which every call expands.
    inc = '#include "float_int.h"\n'
    call = inc + 'int f(double y){int out; return FLOAT_TO_INT_EXACT(y, int, &out);}\n'
    anchor = '        int _eigs_fw_ok; \\\n'
    assert header.count(anchor) == 1
    run('P1 multi-line comment inside wrapper', call,
        header.replace(anchor, '        int _eigs_fw_ok; /* note\n        */ \\\n', 1))
    run('P3 backslash-space continuation in wrapper', call,
        header.replace(anchor, '        int _eigs_fw_ok; \\ \n', 1))
    odd = header.replace('#define FLOAT_TO_INT_EXACT(x, T, out) \\\n',
                         '#/**/define FLOAT_TO_INT_EXACT(x, T, out) \\\n', 1)
    decoy = odd.replace('#endif /* EIGS_FLOAT_INT_H */',
        '/*\n#define FLOAT_TO_INT_EXACT(x, T, out) \\\n'
        '*/ static inline int outside(double x){return (int)x;}\n'
        '#endif /* EIGS_FLOAT_INT_H */')
    run('P2 decoy define in comment before outside conversion',
        inc + 'int f(double y){int out; return FLOAT_TO_INT_EXACT(y, int, &out) + outside(y);}\n', decoy)
    run('P2b normal outside conversion control',
        inc + 'int f(double y){int out; return FLOAT_TO_INT_EXACT(y, int, &out) + outside(y);}\n',
        header.replace('#endif /* EIGS_FLOAT_INT_H */',
                       'static inline int outside(double x){return (int)x;}\n#endif /* EIGS_FLOAT_INT_H */'))
    run('P2g decoy define before outside conversion, no helper',
        inc + 'int f(double y){return outside(y);}\n', decoy)
    start = header.index('#define FLOAT_TO_INT_EXACT(x, T, out)')
    end = header.index('#define FLOAT_TO_INT_ROUND_CLAMP(x, T, out)')
    reordered = header[:start] + header[end:]
    run('R reordered wrapper header, EXACT last', call,
        reordered.replace('#endif /* EIGS_FLOAT_INT_H */',
                          header[start:end] + '#endif /* EIGS_FLOAT_INT_H */'))
    run('H1 copied wrapper header included under another name',
        '#include "fi_copy.h"\nint f(double y){int out; return FLOAT_TO_INT_EXACT(y, int, &out);}\n',
        extra={'src/fi_copy.h': header})
    run('STR1 string with comment and define tokens inside wrapper', call,
        header.replace(anchor, anchor.rstrip('\n') +
                       '\n        (void)"/* #define FLOAT_TO_INT_EXACT \\\\"; (void)\'"\'; \\\n'))
    run('STR2 comment-like string before outside header macro conversion',
        inc + 'int f(double y){int out; (void)eigs_s; return FLOAT_TO_INT_EXACT(y, int, &out) + OUTSIDE_MACRO(y);}\n',
        header.replace('#endif /* EIGS_FLOAT_INT_H */',
            'static const char *eigs_s = "*/ // \\" /*";\n'
            '#define OUTSIDE_MACRO(v) ((int)(v))\n#endif /* EIGS_FLOAT_INT_H */'))
    run('R3-C enum T', inc +
        'enum E {A, B}; int f(double y){enum E out; return FLOAT_TO_INT_EXACT(y, enum E, &out) ? 1 : 0;}\n')
    # The original absolute #line plant's presumed path is portable in scratch.
    for case in cases:
        if 'release flags' in case['name']: case['release'] = True
    release_t1g = next(c for c in cases if c['name'].startswith('T1g ')).copy()
    release_t1g.update(name='T1g with release flags', release=True)
    cases.append(release_t1g)
    return cases


def location_cases(header, core):
    first_cast = core.index('(int64_t)x')
    line = core.count('\n', 0, first_cast) + 1
    include = '#include "float_int.h"\n'
    # Put the header's cast at the core cast's byte offset: offsets alone
    # cannot establish that a conversion belongs to a core body.
    anchor = '#define EIGS_FLOAT_INT_H\n'
    early = 'static inline long early(double v){return (long)v;}\n'
    insertion = header.index(anchor) + len(anchor)
    padding = len(core[:first_cast].encode()) - len(
        (header[:insertion] + early.split('(long)v')[0]).encode())
    assert padding >= 0
    overlapping_header = header[:insertion] + ' ' * padding + early + header[insertion:]
    cases = [
        dict(name='K own unit six core bodies', unit='src/float_int.c', text=core, sites=0, k=6),
        dict(name='K unit: site includes float_int.c', text='#include "float_int.c"\n', sites=6, k=0),
        dict(name='L1 #line into core body then raw cast',
             text=f'#line {line} "src/float_int.c"\nint f(double y){{return (int)y;}}\n', sites=1, k=0),
        dict(name='L2 #line absolute core path then raw cast',
             text=f'#line {line} "CORE_ABSOLUTE"\nint f(double y){{return (int)y;}}\n', sites=1, k=0),
        dict(name='L3 copy of float_int.c', unit='src/fi_copy.c', text=core, sites=6, k=0),
        dict(name='L3s symlink TU alias of float_int.c', unit='src/fi_alias.c',
             text=core, symlink=True, sites=6, k=0),
        dict(name='L4 site includes float_int.c after macro',
             text='#include "float_int.h"\n#define floor(x) ((double)(int)(x))\n#include "float_int.c"\n', sites=7, k=0),
        dict(name='L5 core-named definition in site file',
             text=include+'int eigs_fti_exact_i64(double x,int64_t lo,int64_t hi,int64_t*out){*out=(int64_t)x;return lo<=hi;}\n', sites=1, k=0),
        dict(name='L6 second definition included twice',
             text='#include "float_int.c"\n#include "float_int.c"\n', error=True),
        dict(name='K body: outside conversion in core unit', unit='src/float_int.c',
             text=core+'\nint outside(double x){return (int)x;}\n', sites=1, k=6),
        dict(name='K plain: macro conversion inside core body', unit='src/float_int.c',
             text='#define FTI_CAST(x) ((int64_t)(x))\n'+core.replace('(int64_t)x', 'FTI_CAST(x)', 1), sites=1, k=5),
        dict(name='K plain end: macro operand inside core body', unit='src/float_int.c',
             text='#define FTI_ARG(x) (x)\n'+core.replace('(int64_t)x', '(int64_t)FTI_ARG(x)', 1), sites=1, k=5),
        dict(name='K plain begin: macro cast prefix inside core body', unit='src/float_int.c',
             text='#define LP (\n'+core.replace('(int64_t)x', 'LP int64_t)x', 1), sites=1, k=5),
        dict(name='K body file: header cast overlaps core body offsets', unit='src/float_int.c',
             text=core, header=overlapping_header, sites=1, k=6),
    ]
    return cases


# Filled from the frozen 4c26cfe4 detector on these same wrapper-era inputs.
# Error means both tools must reject the C compile; it is never a green score.
EXPECTED = {'A1 ternary: site double->int after helper': 1,
 'A2 arithmetic: helper * y returned as int': 1,
 'A3 control: same expr with y first': 1,
 'A4 trunc: helper + 0.5 assigned': 1,
 'B1 #line site cast claims header': 1,
 'B2 #line to absolute header path': 1,
 'C1 site wrapper macro around helper with cast in arg': 1,
 'C2 token paste builds a cast': 1,
 'C3 _Pragma + cast in macro': 1,
 'C4 site redefines helper name': 1,
 'C5 site injects via isfinite redefinition': 0,
 'C6 site injects via T = typeof cast': 1,
 'C7 stmt-expr at site': 1,
 'A5 control: same * y via ROUND_CLAMP_RANGE wrapper': 1,
 'S1 shadow floor with int(*)(int)': 0,
 'S2 shadow round with long(*)(long)': 0,
 'S3 #define double int around call': 1,
 'S4 #define floor(v) to int-taking fn': 0,
 'S5 control: site int(*)(int) called with double': 1,
 'G1 object-like alias of helper name': 0,
 'G2 token-pasted helper name': 0,
 'G3 helper nested in helper arg': 0,
 'G4 helper inside site stmt-expr and _Pragma': 0,
 'N1 #undef isfinite + local int(*)(int) named isfinite': 0,
 'N2 shadow floor via typeof GNU ext': 0,
 'O1 macro conversion in float_int.h outside the core bodies': 1,
 'T1 typeof late body local: ROUND_CLAMP': 0,
 'T1g typeof late body local + MIN/MAX redefined (no collateral sites)': 0,
 'T1w typeof late body local via BETWEEN wrapper': 0,
 'U1 site disables the range guard (no new conversion)': 0,
 'G5 typedef T': 0,
 'G6 typeof(out) T': 0,
 'G7 unsigned short form': 0,
 'G8 long long': 0,
 'G9 size_t': 0,
 'G10 int8_t': 0,
 'G11 _BitInt(32)': 'compile-error',
 'G12 _Atomic int': 'compile-error',
 'G13 helper in a src header static inline': 0,
 'G14 float argument': 0,
 'G15 helper inside site function-like macro used twice': 0,
 'G16 genuine with release flags': 0,
 'T1 with release flags': 0,
 'RI1 src/math.h shadow reaches the reference; genuine EXACT use': 0,
 'RI2 src/math.h shadow + round-2 S1 site shadow': 0,
 'G control genuine ROUND_CLAMP int': 0,
 'P1 multi-line comment inside wrapper': 0,
 'P3 backslash-space continuation in wrapper': 0,
 'P2 decoy define in comment before outside conversion': 1,
 'P2b normal outside conversion control': 1,
 'P2g decoy define before outside conversion, no helper': 1,
 'R reordered wrapper header, EXACT last': 0,
 'H1 copied wrapper header included under another name': 0,
 'STR1 string with comment and define tokens inside wrapper': 0,
 'STR2 comment-like string before outside header macro conversion': 1,
 'R3-C enum T': 0,
 'T1g with release flags': 0}


def helper_selftest(tool):
    header = (tool.ROOT / 'src/float_int.h').read_text()
    core = (tool.ROOT / 'src/float_int.c').read_text()
    cases = location_cases(header, core) + carried_cases(header)
    checked = 0
    for case in cases:
        if 'sites' not in case and not case.get('error'):
            expected = EXPECTED[case['name']]
            if expected == 'compile-error': case['error'] = True
            else: case.update(sites=expected, k=0)
        # A standalone site with no raw conversions also needs a positive
        # population for --check. Count the real core TU alongside that control.
        if case.get('sites') == 0 and case['k'] == 0:
            case.update(with_core=True, k=6)
        result = run_case(tool, case, header, core)
        if case.get('error'):
            if result['rc'] != 'compile-error':
                raise AssertionError(f"{case['name']}: expected compile refusal; got {result}")
        else:
            want_rc = int(case['sites'] != 0)
            if (result['rc'], result['sites'], result['k']) != (want_rc, case['sites'], case['k']):
                raise AssertionError(f"{case['name']}: expected rc={want_rc}, sites={case['sites']}, K={case['k']}; got {result}")
            if want_rc and 'float-int-census: FAIL: conversion outside the helpers' not in result['output']:
                raise AssertionError(f"{case['name']}: red for wrong reason: {result}")
        checked += 1
        print(f"  PASS: {case['name']}: rc={result['rc']} sites={result['sites']} K={result['k']}")
    print(f'float-int-helper-plants: {checked} passed')
    return checked


def lock_selftest(tool):
    """Exercise the real command in a tiny checkout, including source discovery."""
    checked = 0
    with tempfile.TemporaryDirectory(prefix='eigs-fti-lock-') as temporary:
        root = Path(temporary)
        env = os.environ.copy()
        for name in ('GIT_DIR', 'GIT_WORK_TREE', 'GIT_INDEX_FILE', 'GIT_COMMON_DIR'):
            env.pop(name, None)
        subprocess.run(['git', 'init', '-q'], cwd=root, env=env, check=True)
        (root / 'tools').mkdir()
        (root / 'src/freestanding').mkdir(parents=True)
        (root / 'docs/design').mkdir(parents=True)
        for name in ('tools/float_int_census.py', 'tools/werror_flags.txt', 'VERSION'):
            (root / name).write_bytes((tool.ROOT / name).read_bytes())
        (root / 'Makefile').write_text(
            'print-%:\n\t@echo $($*)\n'
            'freestanding-libc-diff:\n\t$(CC) -DTEST_FREESTANDING $(WERROR_FLAGS) -o diff\n'
            'FLAGS_release := $(shell cat tools/werror_flags.txt)\n')
        doc = root / 'docs/design/float-int-census.md'

        def check(**overrides):
            return subprocess.run([sys.executable, 'tools/float_int_census.py', '--check'],
                                  cwd=root, env={**env, **overrides}, capture_output=True, text=True)

        refused = check(GIT_DIR=str(root / 'missing'))
        if refused.returncode != 1 or 'FAIL: git ls-files src/freestanding/*.c' not in refused.stderr:
            raise AssertionError(f'expected refusal of missing Git inventory, got {refused}')

        (root / 'src/float_int.c').write_text('/* no conversions */\n')
        empty = check()
        if (empty.returncode != 1 or 'examined=0' not in empty.stdout or
                'FAIL: no conversions examined' not in empty.stderr):
            raise AssertionError(f'expected refusal of an empty inventory, got {empty}')
        for name in ('src/float_int.c', 'src/float_int.h', 'src/int_narrow.h'):
            (root / name).write_bytes((tool.ROOT / name).read_bytes())
        for unit in ('src/plant.c', 'src/freestanding/plant.c'):
            source = root / unit
            guard = ('#ifndef TEST_FREESTANDING\n#error wrong flags\n#endif\n'
                     if 'freestanding' in unit else '')
            clean = 'int g(double x){return x > 0;}\n' + guard
            source.write_text(clean)
            subprocess.run(['git', 'add', unit], cwd=root, env=env, check=True)
            doc.write_text('| Site | Function | Source | Destination | RULE | Current behaviour |\n'
                           '|---|---|---|---|---|---|\n')
            control = check()
            if control.returncode or 'examined=6 outside=0 standing=[]' not in control.stdout:
                raise AssertionError(f'{unit}: clean control failed: {control}')
            source.write_text('int g(double x){return (int)x;}\n' + guard)
            doc.write_text(doc.read_text() +
                           f'| `{unit}:1` | `g` | `double` | `int` | **truncate-after-own-test** | planted |\n')
            result = check()
            if (result.returncode != 1 or f'{unit}:1:' not in result.stdout or
                    'outside=1 standing=[]' not in result.stdout or
                    'float-int-census: FAIL: conversion outside the helpers' not in result.stderr):
                raise AssertionError(f'{unit}: expected rejection of the documented cast, got {result}')
            source.write_text(clean)
            print(f'PASS: matching table row cannot admit a raw cast in {unit}')
            checked += 1
    return checked


def run_case(tool, case, header, core):
    """Run --check on a scratch translation unit and capture evidence."""
    old = {name: getattr(tool, name) for name in ('ROOT', 'sources', 'flags_for')}
    captured = io.StringIO()
    observed = []
    real_census = tool.census
    flags = tool.flags_for(tool.ROOT / 'src/float_int.c') if case.get('release') else tool.compiler_guard_flags()
    def observe(*args, **kwargs):
        result = real_census(*args, **kwargs)
        observed.append(result)
        return result
    rc = 0
    with tempfile.TemporaryDirectory(prefix='eigs-fti-plant-') as temporary:
        root = Path(temporary)
        (root / 'src').mkdir()
        (root / 'src/int_narrow.h').write_bytes((tool.ROOT / 'src/int_narrow.h').read_bytes())
        (root / 'src/float_int.h').write_text(case.get('header') or header)
        (root / 'src/float_int.c').write_text(core)
        for name, content in case.get('extra', {}).items():
            target = root / name
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(content)
        plant = root / case.get('unit', 'src/plant.c')
        if case.get('symlink'):
            plant.symlink_to('float_int.c')
        else:
            plant.write_text(case['text'].replace('CORE_ABSOLUTE', str(root / 'src/float_int.c')))
        tool.ROOT = root
        tool.sources = lambda: [plant, root / 'src/float_int.c'] if case.get('with_core') else [plant]
        tool.flags_for = lambda _: flags
        tool.census = observe
        try:
            with redirect_stdout(captured), redirect_stderr(captured):
                try:
                    tool.main(['--check'])
                except SystemExit as error:
                    rc = error.code
                except RuntimeError as error:
                    if 'clang failed for' not in str(error): raise
                    rc = 'compile-error'
                    print(str(error))
        finally:
            tool.census = real_census
            for name, value in old.items(): setattr(tool, name, value)
    return dict(rc=rc, sites=len(observed[0][1]) if observed else None,
                k=len(observed[0][2]) if observed else 0,
                records=observed[0][1] if observed else [],
                output=captured.getvalue())
