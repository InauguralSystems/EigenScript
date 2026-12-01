#!/usr/bin/env python3
"""Classify Clang's hosted floating-to-C-integer conversion population.

The population is every ``FloatingToIntegral`` node, plus floating-computation
``CompoundAssignOperator`` nodes, emitted by Clang for every translation unit
in the Makefile's hosted release, server, server-db, and zlib profiles.
``FloatingToBoolean``, integer-to-integer narrowing, code compiled by no hosted
profile, values stored in a union then read through an integer member, and the
vendored llhttp parser are deliberately outside this gate.  This program does
not parse C; Clang supplies both the population and its expression trees.

This check needs Clang. Its changed-file self-test deliberately exits 2,
rather than silently skipping, when Clang is absent.
"""
from __future__ import annotations
import argparse, collections, pathlib, re, shlex, shutil, subprocess, sys, tempfile
ROOT=pathlib.Path(__file__).resolve().parents[1]
PROFILES=("release","server","server-db","zlib")
# Top-level C files which no hosted binary profile compiles.
UNHOSTED={"embed_concurrent.c":"standalone embedding test", "embed_smoke.c":"standalone embedding test", "eigenlsp.c":"LSP executable", "eigsdap.c":"DAP executable", "jit_smoke.c":"standalone JIT test", "embed_roads.c":"standalone embedding test"}
NODE=re.compile(r"(?:^|[-|` ])([A-Za-z][A-Za-z0-9]*)\b")
KIND=re.compile(r"'([^']+)'\s+<FloatingToIntegral>")
FN=re.compile(r"FunctionDecl.*\b([A-Za-z_]\w*)\s+'")
LOC=re.compile(r"(?:(?:[^ <>,]+/)?src/([^:>,]+):)?(?:line:)?(\d+):(\d+)")

def makevar(name):
 p=subprocess.run(["make","--no-print-directory","print-"+name],cwd=ROOT,text=True,capture_output=True)
 if p.returncode: raise RuntimeError(p.stderr.strip() or "make failed")
 return p.stdout.strip()
def commands():
 out=[]
 for profile in PROFILES:
  srcs=makevar("SRC_V_"+profile).split(); flags=shlex.split(makevar("FLAGS_"+profile))
  flags=[('-DEIGENSCRIPT_VERSION="'+x.split("=",1)[1]+'"') if x.startswith("-DEIGENSCRIPT_VERSION=") else x for x in flags]
  for src in srcs:
   if src.startswith("src/vendor/"): continue
   out.append((profile,src,flags))
 compiled={pathlib.Path(s).name for _,s,_ in out}
 actual={p.name for p in (ROOT/"src").glob("*.c")}
 unknown=actual-compiled-set(UNHOSTED)
 stale=set(UNHOSTED)-actual
 if unknown or stale: raise RuntimeError(f"source coverage mismatch: unclassified={sorted(unknown)} stale-exclusions={sorted(stale)}")
 return out

def depth(line):
 m=NODE.search(line)
 i=m.start(1) if m else 0
 return max(0,i//2)
def location(line,parent,src,current_file=None):
 # Prefer an explicit src path; otherwise line:/col: coordinates inherit file/line.
 m=re.search(r"(?:^|[ <,])(?:[^ <>,]+/)?src/([^:>,]+):(\d+):(\d+)",line)
 if m:return (m.group(1),int(m.group(2)),int(m.group(3)))
 ml=re.search(r"\bline:(\d+):(\d+)",line)
 if ml:return (parent[0] if parent else current_file or src.removeprefix("src/"),int(ml.group(1)),int(ml.group(2)))
 mc=re.search(r"\bcol:(\d+)",line)
 return ((parent[0],parent[1],int(mc.group(1))) if parent and mc else parent or (src.removeprefix("src/"),1,1))
def ast(profile,src,flags):
 cmd=["clang",*flags,"-Wno-error","-fsyntax-only","-Xclang","-ast-dump",src]
 p=subprocess.Popen(cmd,cwd=ROOT,text=True,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
 stack=[]; raw=0; rows=[]; active_constants=[]; current_file=src.removeprefix("src/")
 assert p.stdout
 for line in p.stdout:
  nm=NODE.search(line)
  if not nm: continue
  d=depth(line)
  active_constants[:]=[x for x in active_constants if d>x[0]]
  for _,candidate in active_constants:
   kind=nm.group(1)
   if kind.endswith("Literal") or kind in ("ParenExpr","UnaryOperator","BinaryOperator","ImplicitCastExpr","CStyleCastExpr","ConstantExpr"):pass
   elif kind=="DeclRefExpr" and "EnumConstant" in line:pass
   else:candidate["constant"]=False
  explicit=re.search(r"(?:^|[ <,])(?:[^ <>,]+/)?src/([^:>,]+):\d+:\d+",line)
  if explicit and d<=1:current_file=explicit.group(1)
  while stack and stack[-1][0]>=d:stack.pop()
  parent=stack[-1][2] if stack else None; loc=location(line,parent,src,current_file)
  fm=FN.search(line); fn=fm.group(1) if fm else next((x[3] for x in reversed(stack) if x[3]),"<global>")
  constant=any(x[1]=="ConstantExpr" for x in stack)
  km=KIND.search(line)
  compound=("CompoundAssignOperator" in line and "ComputeResultTy='double'" in line and re.search(r"CompoundAssignOperator.*?'([^']+)'",line))
  if compound and compound.group(1) in ("double","float","long double"): compound=None
  if km or compound:
   raw+=1; dest=km.group(1) if km else compound.group(1)
   rows.append({"profile":profile,"file":loc[0],"line":loc[1],"col":loc[2],"function":fn,"dest":dest,"source":"floating","constant":constant,"depth":d})
   if not constant:
    rows[-1]["constant"]=True
    active_constants.append((d,rows[-1]))
  # The conversion's first child is the converted expression. Preserve its
  # exact AST source range so ledger prose cannot silently name another value.
  if rows and rows[-1].get("depth") == d-1 and rows[-1]["source"] == "floating":
   em=re.search(r",\s*(?:(?:line:)?(\d+):)?col:(\d+)>",line)
   eline=int(em.group(1)) if em and em.group(1) else loc[1]; ecol=int(em.group(2)) if em else loc[2]
   source=(ROOT/"src"/loc[0]).read_text(errors="replace").splitlines()
   if loc[1]==eline and 0 < loc[1] <= len(source):
    s=source[loc[1]-1]; start=loc[2]-1
    if em:
     tail=re.match(r"[A-Za-z_]\w*",s[ecol-1:])
     end=ecol+(len(tail.group(0))-1 if tail else 0)
     value=s[start:end]
     if not s[rows[-1]["col"]-1:].startswith("("):
      # Clang elides a line on a second expression on the same source line.
      # Recover that line from the AST columns, still using the node's exact
      # begin/end range rather than parsing C.
      candidates=[(candidate_line,candidate) for candidate_line,candidate in enumerate(source,1)
                  if len(candidate)>=end and candidate[rows[-1]["col"]-1:].startswith("(int)") and candidate[start:end].strip()]
      previous=rows[-2]["line"] if len(rows)>1 and rows[-2]["function"]==rows[-1]["function"] else -1
      if candidates:
       candidate_line,candidate=next(((number,text) for number,text in candidates if number==previous),candidates[0])
       value=candidate[start:end];rows[-1]["line"]=candidate_line
     rows[-1]["source"]=value
    else:
     token=re.match(r"[A-Za-z_]\w*|\S",s[start:])
     rows[-1]["source"]=token.group(0) if token else ""
  stack.append((d,nm.group(1),loc,fn if nm.group(1)=="FunctionDecl" else None))
 err=p.stderr.read(); rc=p.wait()
 if rc: raise RuntimeError(f"clang failed for {profile}:{src}: {err.strip().splitlines()[-1] if err.strip() else rc}")
 return rows,raw

# The only functions permitted to perform a floating-to-integral conversion.
# Each owns its range proof; callers pass bounded values through these named
# boundaries rather than casting builtin arguments themselves.
CONVERSION_FUNCTIONS = {
    "num_to_i64_exact", "eigs_cmp_int_float", "eigs_bounded_arg",
    "eigs_num_text", "literal_index_u16", "vm_iter_index",
    "fetch_request_dict", "observer_slot_from_trajectory",
    "eigs_geom_line", "eigs_geom_shape", "builtin_buf_resample_linear",
    "builtin_gfx_text", "audio_mix_callback", "builtin_gfx_fb",
    "door_linger", "door_read",
}

def run():
 if not shutil.which("clang"):
  print("num-cast: clang is required (not found)"); return 2
 try: cmds=commands()
 except RuntimeError as e: print("num-cast: FAIL:",e); return 1
 allrows=[]; raw=0
 try:
  for profile,src,flags in cmds:
   rs,n=ast(profile,src,flags); allrows += rs; raw += n
 except RuntimeError as e: print("num-cast: FAIL:",e); return 1
 violations=[]; constants=0
 for r in allrows:
  if r["constant"]: constants += 1
  elif r["function"] not in CONVERSION_FUNCTIONS: violations.append(r)
 for r in violations:
  print(f"  VIOLATION: src/{r['file']}:{r['line']}:{r['col']}: "
        f"floating-to-{r['dest']} conversion in {r['function']}")
 if raw != len(allrows):
  print(f"  FAIL: independent raw count={raw} parsed={len(allrows)}")
  violations.append({})
 print(f"num-cast: translation-units={len(cmds)} examined={len(allrows)} "
       f"approved={len(allrows)-constants-len(violations)} constants={constants} "
       f"violations={len(violations)}")
 print("num-cast: PASS" if not violations else "num-cast: FAIL")
 return 0 if not violations else 1

def census(path):
 p=subprocess.run(["clang","-fsyntax-only","-Xclang","-ast-dump",str(path)],
                  text=True,capture_output=True)
 if p.returncode: raise RuntimeError(p.stderr)
 rows=[]; fn="<global>"
 for line in p.stdout.splitlines():
  m=FN.search(line)
  if m: fn=m.group(1)
  if "<FloatingToIntegral>" in line: rows.append(fn)
  if "CompoundAssignOperator" in line and "ComputeResultTy='double'" in line:
   rows.append(fn)
 return rows

def selftest():
 if not shutil.which("clang"):
  print("num-cast: clang is required (not found)"); return 2
 plants=[
  ("explicit", "double f(void); void planted(void){int c=(int)f();(void)c;}", 1),
  ("implicit-argument", "#include <stdlib.h>\ndouble f(void); void planted(void){exit(f());}", 1),
  ("compound", "double f(void); void planted(void){int c=0;c+=f();}", 1),
  ("implicit-return", "double f(void); int planted(void){return f();}", 1),
  ("two-casts", "double f(void); void planted(void){int c=(int)f()+(int)f();(void)c;}", 2),
 ]
 with tempfile.TemporaryDirectory(prefix="num_cast_ast.") as td:
  path=pathlib.Path(td)/"plant.c"; clean=0; caught=0
  for name,body,want in plants:
   path.write_text("int clean(void){return 0;}\n")
   if census(path): print(f"SELFTEST FAILED: {name} clean control"); return 1
   clean += 1
   path.write_text(body+"\n")
   got=[f for f in census(path) if f not in CONVERSION_FUNCTIONS]
   if len(got)!=want: print(f"SELFTEST FAILED: {name} wanted={want} got={len(got)}"); return 1
   caught += len(got)
  # Mutating the policy itself must also be observed.
  path.write_text("double f(void); int num_to_i64_exact(void){return (int)f();}\n")
  if census(path) != ["num_to_i64_exact"]: return 1
  if [f for f in census(path) if f not in (CONVERSION_FUNCTIONS-{"num_to_i64_exact"})] != ["num_to_i64_exact"]: return 1
 print(f"SELFTEST OK: {clean} clean controls; {caught} planted conversions red; policy mutation red")
 return 0

def main():
 ap=argparse.ArgumentParser(); ap.add_argument("--selftest",action="store_true"); a=ap.parse_args()
 return selftest() if a.selftest else run()
if __name__=="__main__": raise SystemExit(main())
