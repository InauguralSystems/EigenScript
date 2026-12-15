#!/usr/bin/env python3
"""#1763: compile the candidate's site lines and compare with measured BASE rows.

The fixture is read-only here. Functions and statement blocks are extracted by
name and anchors, exactly once, on every run. Stubs supply finite numeric
operands and capture poll's timeout; geometry/clipping preparation is real code.
This tests conversions, not the VM's readers, SDL, or the monotonic clock.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
FIXTURE = ROOT / 'tests/fixtures/float_int_round_base.json'


def one(matches, label):
    if len(matches) != 1:
        raise ValueError(f'EXTRACT {label}: expected 1, found {len(matches)}')
    return matches[0]


def function(source, name):
    start = one(list(re.finditer(r'^[A-Za-z_][\w \t*]*\b' + re.escape(name) +
                                r'\([^;{}]*\)\s*\{', source, re.M)), name)
    depth = 1
    # Ignore braces in C comments and literals. Everything returned is original
    # source text; no conversions or helper expressions are synthesized here.
    tokens = re.finditer(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"|'
                         r"'(?:\\.|[^'\\])*'|[{}]", source[start.end():], re.S)
    for token in tokens:
        if token.group() == '{':
            depth += 1
        elif token.group() == '}':
            depth -= 1
            if not depth:
                return source[start.start():start.end() + token.end()]
    raise ValueError(f'EXTRACT {name}: unclosed body')


def between(source, start, end, label):
    a = one(list(re.finditer(re.escape(start), source)), label + ' start')
    b = one(list(re.finditer(re.escape(end), source)), label + ' end')
    if a.end() > b.start():
        raise ValueError(f'EXTRACT {label}: reversed anchors')
    return source[a.end():b.start()]


def compile_flags(tree):
    raw = subprocess.check_output(['make', '--no-print-directory', '-Bn',
                                   'build/release/float_int.o'], cwd=tree, text=True)
    recipe = one([line for line in raw.splitlines()
                  if ' -c src/float_int.c ' in line], 'Makefile compile recipe')
    argv = shlex.split(recipe)
    return [arg for arg in argv[1:argv.index('-c')] if arg not in ('-MMD', '-MP')]


PRELUDE = r'''
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include <poll.h>
#include "float_int.h"
/* Only immediate finite numbers enter these site tests. */
typedef double EigsSlot;
typedef struct { int type; union { double f64;
    struct { EigsSlot *items; int count, capacity; } list; } data; } Value;
enum { VAL_LIST, EK_VALUE };
typedef enum { EIGS_POINT, EIGS_RECT, EIGS_LINE, EIGS_CIRCLE, EIGS_RRECT } EigsShapeKind;
typedef struct { int x, y, w, h; } EigsRect;
typedef struct { EigsShapeKind kind; int empty,x,y,w,h,x2,y2; double raw[5]; } EigsShape;
static int g_has_error;
static char error_text[256];
static const char *num_who(const char *who) { return who; }
static void rt_error(int kind,int line,const char *fmt,...) {
    (void)kind; (void)line; va_list ap; va_start(ap,fmt);
    vsnprintf(error_text,sizeof error_text,fmt,ap); va_end(ap); g_has_error=1;
}
static double eigs_float_arg(const Value *v,const char *who) {
    (void)who; return v->data.f64;
}
static double eigs_list_float(const Value *v,int i,const char *who) {
    (void)who; return v->data.list.items[i];
}
static EigsSlot slot_from_f64(double x) { return x; }
typedef struct { int x,y,w,h; } SDL_Rect;
typedef struct { int16_t *samples; int pos; double volume; } AudioChannel;
double eigs_fmod(double,double);
static int capture_poll(struct pollfd *p,int n,int timeout) {
    (void)p; (void)n; return timeout;
}
#define poll capture_poll
'''


def driver(tree):
    sources = {path: (tree / path).read_text() for path in
               ('src/eigenscript.c', 'src/ext_gfx.c', 'src/ext_http.c',
                'src/freestanding/mini_libm.c')}
    core, gfx, http, libm = sources.values()
    names = ('eigs_geom_products', 'eigs_geom_scale', 'eigs_geom_intersection',
             'eigs_geom_min', 'eigs_geom_max', 'eigs_geom_line', 'eigs_geom_shape',
             'eigs_bounded_arg')
    code = [PRELUDE, one(re.findall(r'^#define EIGS_GEOM_WORDS .*$', core, re.M),
                                    'EIGS_GEOM_WORDS')]
    code.extend(function(core, name) for name in names)
    edges = function(gfx, 'gfx_edges_ld')
    if 'GfxSpan' in edges:  # Older trees assembled the origin and length inline.
        code.append(one(re.findall(r'^typedef struct \{[^{}]*\} GfxSpan;', gfx, re.M),
                        'GfxSpan declaration'))
        code.append(function(gfx, 'gfx_span'))
    code.extend([edges, function(gfx, 'gfx_rect_ld')])
    text = function(gfx, 'builtin_gfx_text')
    # The base calls SDL directly. Explicit fonts also check its return code.
    # Stop before the entire statement in both trees.
    copy_line = one([line.strip() for line in text.splitlines()
                     if 'p_SDL_RenderCopy(g_renderer, tex, &src, &dst)' in line],
                    '1195/1196 texture copy')
    text_site = between(text, 'SDL_Rect dst = {shape.x, shape.y, shape.w, shape.h};',
                        copy_line, '1195/1196')
    origin = ''
    if re.search(r'\bt[xy]\b', text_site):
        origin = one(re.findall(r'^\s*long double tx\s*=[^;]+;', text, re.M),
                     'rounded texture origin')
    code.append('static SDL_Rect text_site(double x,double y,int tw,int th,EigsShape shape) {'
                '(void)tw; (void)th;'
                + origin + text_site + '\nreturn src; }')
    fb = function(gfx, 'builtin_gfx_fb')
    fb_site = between(fb, 'p_SDL_UpdateTexture(g_fb_texture, NULL, pixels, w*EIGS_NARROW(int, sizeof *pixels));',
                      'p_SDL_RenderCopy(g_renderer, g_fb_texture, NULL, &dst);', '2639')
    code.append('static SDL_Rect fb_site(long double rx,long double ry,long double rw,'
                'long double rh,EigsRect area) { (void)area;' + fb_site + '\nreturn dst; }')
    audio = function(gfx, 'audio_mix_callback')
    volume = between(audio, 'if (!ch->active || !ch->samples || ch->count <= 0) continue;',
                     'for (int i = 0; i < n; i++) {', '1360 volume')
    # The base has no per-channel conversion; the empty interval is intentional.
    mixing = between(audio, 'int32_t v = (int32_t)out[i]',
                     'out[i] = EIGS_NARROW(int16_t, v);', '1360 mixing')
    code.append('static int audio_site(int initial,int sample,int volume) {'
                'int16_t samples[1]={(int16_t)sample}; AudioChannel channel={samples,0,volume};'
                'AudioChannel *ch=&channel; int16_t out[1]={(int16_t)initial}; int i=0;'
                + volume + '\nint32_t v = (int32_t)out[i]' + mixing +
                'out[i] = EIGS_NARROW(int16_t, v); return out[i]; }')
    for name, operand in (('door_linger', 'left'), ('door_read', 'wait')):
        body = function(http, name)
        site = between(body, 'struct pollfd pfd = { .fd = fd, .events = POLLIN };',
                       'if (r < 0 && errno == EINTR) continue;', name)
        code.append(f'static int {name}_site(double {operand}) {{'
                    'struct pollfd pfd={0};' + site + '\nreturn r; }')
    reduction = function(libm, 'trig_reduce')
    quadrant = between(reduction, '*c_out = w;', '\n}', '374')
    code.append('static int quadrant_site(double n) {' + quadrant + '\n}')
    code.append(MAIN)
    return '\n'.join(code), sources


MAIN = r'''
static void row(const char *site,const char *input,int answer) {
    printf("%s\t%s\t%d\n",site,input,answer);
}
int main(void) {
    double values[]={-8,-2,0,2,8,2.5,1.5,-2.5,-1.5,-0.5,-0.0,-10,9.5,10-1e-9};
    char input[200]; EigsRect area={-10,-10,20,20};
    for (unsigned k=0;k<sizeof values/sizeof *values;k++) {
        double x=values[k]; EigsShape s={0};
        double coords[4]={x,x,x,x};
        snprintf(input,sizeof input,"v=%a;area=-10,-10,20,20",x);
        (void)eigs_geom_line(&area,coords,&s);
        row("2615.x",input,s.x); row("2615.y",input,s.y);
        Value args={.type=VAL_LIST,.data.list={coords,4,4}};
        (void)eigs_geom_shape(&args,0,EIGS_POINT,&area,&s,"test");
        row("2679.x",input,s.x); row("2679.y",input,s.y);
        for (int side=0;side<2;side++) {
            coords[0]=coords[1]=side?x-1:x; coords[2]=coords[3]=side?x:x+1;
            snprintf(input,sizeof input,"v=%a;side=%d;area=-10,-10,20,20",x,side);
            (void)eigs_geom_line(&area,coords,&s);
            row("2651.x",input,s.x); row("2652.y",input,s.y);
            row("2653.x2",input,s.x2); row("2654.y2",input,s.y2);
            coords[2]=coords[3]=1;
            (void)eigs_geom_shape(&args,0,EIGS_RECT,&area,&s,"test");
            row("2696.x",input,s.x); row("2696.y",input,s.y);
            row("2697.w",input,s.w); row("2698.h",input,s.h);
        }
    }
    double bounded[][3]={{-20,0,10},{20,0,10},{3,0,10},{2.5,-10,10},
        {-2.5,-10,10},{-0.5,-10,10},{3e9,3e9,3e9}};
    for(unsigned i=0;i<sizeof bounded/sizeof *bounded;i++) {
        int answer=-999; g_has_error=0; error_text[0]=0;
        Value v={.data.f64=bounded[i][0]};
        int ok=eigs_bounded_arg(&v,bounded[i][1],bounded[i][2],&answer,"test");
        snprintf(input,sizeof input,"x=%a;lo=%a;hi=%a",bounded[i][0],bounded[i][1],bounded[i][2]);
        if(ok) row("2718",input,answer);
        else printf("2718\t%s\tREFUSE:%s\n",input,error_text);
    }
    g_has_error=0;
    double origins[]={-13,-12,-10.5,-10,-9.5,-3.5,3.5,5.5,8.5,9.5,10,10.5};
    for(unsigned a=0;a<sizeof origins/sizeof *origins;a++)
    for(unsigned b=0;b<sizeof origins/sizeof *origins;b++) {
        double x=origins[a],y=origins[b]; EigsShape shape;
        if(!gfx_rect_ld(x,y,4,4,&area,&shape,"test") || g_has_error) {
            fprintf(stderr,"clipping preparation failed: %s\n",error_text); return 1;
        }
        if(shape.empty) continue;
        snprintf(input,sizeof input,"x=%a;y=%a;tw=4;th=4;area=-10,-10,20,20",x,y);
        SDL_Rect src=text_site(x,y,4,4,shape);
        row("1195.x",input,src.x); row("1196.y",input,src.y);
        long double rx=roundl(x),ry=roundl(y),rw=roundl((long double)x+4)-rx;
        long double rh=roundl((long double)y+4)-ry;
        if(rx>=area.x && ry>=area.y && rx+rw<=area.x+area.w && ry+rh<=area.y+area.h) {
            SDL_Rect dst=fb_site(rx,ry,rw,rh,area);
            row("2639.x",input,dst.x); row("2639.y",input,dst.y);
            row("2639.w",input,dst.w); row("2639.h",input,dst.h);
        }
    }
    int initial[]={-32768,0,32767},sample[]={32767,-32767,-32768,10000};
    for(int a=0;a<3;a++) for(int b=0;b<4;b++) for(int v=0;v<=4;v++) {
        snprintf(input,sizeof input,"out=%d;sample=%d;volume=%d",initial[a],sample[b],v);
        row("1360",input,audio_site(initial[a],sample[b],v));
    }
    double seconds[]={5.0,2.0,0.0004,0.0005,0.0015,1e-9};
    for(int i=0;i<6;i++) {
        snprintf(input,sizeof input,"seconds=%.10g",seconds[i]);
        if(i) row("2801",input,door_linger_site(seconds[i]));
        row("2881",input,door_read_site(seconds[i]));
    }
    for(int n=-8;n<=8;n++) {
        snprintf(input,sizeof input,"n=%d",n); row("374",input,quadrant_site(n));
    }
    /* #1763 follow-up: exercise both upper clamp bounds and a y tie
     * independently of x, with a positive-height rounded rectangle. */
    SDL_Rect full=fb_site(area.x,area.y,area.w,area.h,area);
    row("2639.w","full window;area=-10,-10,20,20",full.w);
    row("2639.h","full window;area=-10,-10,20,20",full.h);
    double rect[]={1,-2.5,1,3};
    Value args={.type=VAL_LIST,.data.list={rect,4,4}};
    EigsShape shape;
    if(!eigs_geom_shape(&args,0,EIGS_RECT,&area,&shape,"test") || shape.empty) return 1;
    row("2696.y","x=1;y=-2.5;w=1;h=3;area=-10,-10,20,20",shape.y);
    return 0;
}
'''


def measure(tree, work):
    source, sources = driver(tree)
    path = work / 'round_sites.c'
    path.write_text(source)
    binary = work / 'round_sites'
    cmd = [*shlex.split(os.environ.get('CC', 'cc')), *compile_flags(tree),
           '-I' + str(tree / 'src'), str(path), str(tree / 'src/float_int.c'),
           str(tree / 'src/freestanding/mini_libm.c'), '-lm', '-o', str(binary)]
    subprocess.run(cmd, check=True, timeout=120)
    raw = subprocess.check_output([str(binary)], timeout=30, text=True)
    rows = []
    for line in raw.splitlines():
        site, operand, answer = line.split('\t')
        rows.append({'site': site, 'input': operand, 'base': answer})
    keys = [(r['site'], r['input']) for r in rows]
    if len(keys) != len(set(keys)) or len({r['site'] for r in rows}) != 23:
        raise ValueError('expected unique inputs covering all 23 sites')
    print(f'EXTRACT: 23 sites; functions/anchors each found exactly once; rows={len(rows)}')
    return rows, {'binary_sha256': hashlib.sha256(binary.read_bytes()).hexdigest(),
                  'driver_sha256': hashlib.sha256(source.encode()).hexdigest(),
                  'source_sha256': {k: hashlib.sha256(v.encode()).hexdigest()
                                    for k, v in sources.items()},
                  'compile_flags': compile_flags(tree)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, default=ROOT)
    parser.add_argument('--base-control', action='store_true')
    parser.add_argument('--dump', type=Path)
    args = parser.parse_args()
    fixture = json.loads(FIXTURE.read_text())
    with tempfile.TemporaryDirectory(prefix='eigs-round-') as tmp:
        actual, producer = measure(args.tree.resolve(), Path(tmp))
    if args.dump:
        args.dump.write_text(json.dumps({'rows': actual, 'producer': producer}, indent=2) + '\n')
    expected = fixture['rows']
    # A faulty rounding decision can also change which clipped rectangles
    # are visible. Still report value differences on every common input.
    by_input = {(r['site'], r['input']): r for r in actual}
    failures = 0
    for base in expected:
        head = by_input.get((base['site'], base['input']))
        if head is None:
            continue
        want = base['base']
        if not args.base_control and base['site'] in ('2801', '2881') and base['input'] in (
                'seconds=0.0005', 'seconds=0.0015'):
            want = str(int(want) + 1)
        if not args.base_control and base['head'] != want:
            raise ValueError(f"stored head column violates base policy: {base}")
        if head['base'] != want:
            failures += 1
            print(f"ROW {base['site']} {base['input']}: base={base['base']} "
                  f"head={head['base']} expected={want}")
    if list(by_input) != [(r['site'], r['input']) for r in expected]:
        raise ValueError('fixture input population differs from the generated table')
    print(f'float-int-round: {len(actual)} rows, {failures} differing rows')
    print('float-int-round: ' + ('FAIL' if failures else 'PASS'))
    return bool(failures)


if __name__ == '__main__':
    sys.exit(main())
