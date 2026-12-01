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
import argparse, contextlib, hashlib, io, math, pathlib, re, shlex, shutil, subprocess, tempfile
ROOT=pathlib.Path(__file__).resolve().parents[1]
PROFILES=("release","server","server-db","zlib")
# Top-level C files which no hosted binary profile compiles.
UNHOSTED={"embed_concurrent.c":"standalone embedding test", "embed_smoke.c":"standalone embedding test", "eigenlsp.c":"LSP executable", "eigsdap.c":"DAP executable", "jit_smoke.c":"standalone JIT test", "embed_roads.c":"standalone embedding test"}
NODE=re.compile(r"(?:^|[-|` ])([A-Za-z][A-Za-z0-9]*)\b")
KIND=re.compile(r"'([^']+)'\s+<FloatingToIntegral>")
FN=re.compile(r"FunctionDecl.*\b([A-Za-z_]\w*)\s+'")
LOC=re.compile(r"(?:(?:[^ <>,]+/)?src/([^:>,]+):)?(?:line:)?(\d+):(\d+)")
CLANG_GUARD_FLAGS=("-Wno-error","-fsyntax-only","-Xclang","-ast-dump")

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
 cmd=["clang",*flags,*CLANG_GUARD_FLAGS,src]
 p=subprocess.run(cmd,cwd=ROOT,text=True,capture_output=True)
 stack=[]; raw=0; rows=[]; active_constants=[]; current_file=src.removeprefix("src/")
 for line in p.stdout.splitlines():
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
  compound=("CompoundAssignOperator" in line and
            re.search(r"ComputeResultTy='(?:float|double|long double)'",line) and
            re.search(r"CompoundAssignOperator.*?'([^']+)'",line))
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
 if p.returncode: raise RuntimeError(f"clang failed for {profile}:{src}: {p.stderr.strip().splitlines()[-1] if p.stderr.strip() else p.returncode}")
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

# A conversion helper is an approved boundary only while its reviewed body is
# unchanged.  This makes the range proof part of the policy: deleting,
# reordering, or weakening a guard cannot retain approval merely because the
# function kept its name.  Updating a helper deliberately requires reviewing
# its complete rule and updating this fingerprint in the same change.
FUNCTION_PROOFS = {
    "num_to_i64_exact": ("src/eigenscript.h", "06e580a309f681f5d50f7023a916ddf2bf6474dae803561d0420ba32bc824f3c"),
    "eigs_cmp_int_float": ("src/eigenscript.h", "7125b4433e2071cee575f1b779d2efbaead9130c6b685be5cb590dd396cd85d2"),
    "eigs_bounded_arg": ("src/eigenscript.c", "3ca3f9fc6b497b770118dc828d715d427ae34934c8be8944870e933d12c10b7f"),
    "eigs_num_text": ("src/eigenscript.c", "da14cad018b73ec24f1c5c4cd1fd0c0fc1d00cc6fbd6b82a65e9ce107ac2c123"),
    "literal_index_u16": ("src/compiler.c", "0618d3b33f98a9ed66e2aecb19de2bf46f16e80b5211002c17e3887ba21251b3"),
    "vm_iter_index": ("src/vm.c", "879357525081473683cf6bfd36a460ea15f73710a78a02f06e91d2bb0e2b4e27"),
    "fetch_request_dict": ("src/ext_http.c", "59ac7deb0bb8eb50e7a3862b8f35a1f622fe2a19524b83b20438f81adcdf2ddf"),
    "observer_slot_from_trajectory": ("src/eigenscript.c", "c65b03d8e0c3fa475ca07dc941dc1ddb63f26f5d345d13b082d4fca880946dc5"),
    "eigs_geom_line": ("src/eigenscript.c", "80ad9e8b44c541356cecabac48f7e182f4ae2bb5b290e9ae27471378c356cd94"),
    "eigs_geom_shape": ("src/eigenscript.c", "cfbef432b177ac0bea4dc7df7f5e8e6a1a81052fd016e2f5f4c2fa769e8f7561"),
    "builtin_buf_resample_linear": ("src/builtins_buf.c", "03a98c260098fa1de95881d9c457ac15c46bcc003bb3e8ec8398a2bfd3704a9d"),
    "builtin_gfx_text": ("src/ext_gfx.c", "c635009f7ab9c613193a85fee005ec66fbc25e31e5a762d6aee1d8f7859208de"),
    "audio_mix_callback": ("src/ext_gfx.c", "2185595b571a11b7f596df7f70c6d695914d29d40664225dd96445a8be1d0a26"),
    "builtin_gfx_fb": ("src/ext_gfx.c", "925eb32563a14e8b41137ff3468969d3ce2774fc99cdf5a1b667d48229427c0e"),
    "door_linger": ("src/ext_http.c", "b2fdcb2137684fb0d4dae524e4c223fda66f18be5b5da1f080bfa555e6aea369"),
    "door_read": ("src/ext_http.c", "d004313411e3aec2a1a45986cd52205275c926e7bfa928f1b577b2b0ae73ccf7"),
}

def function_body(text, name):
 m=re.search(r"^[^\n;{}]*\b"+re.escape(name)+r"\s*\([^;{}]*\)\s*\{",text,re.M)
 if not m: raise RuntimeError(f"range-owning function {name} not found")
 brace=text.find("{",m.start()); depth=0
 for end in range(brace,len(text)):
  if text[end]=="{": depth+=1
  elif text[end]=="}":
   depth-=1
   if depth==0: return text[m.start():end+1]
 raise RuntimeError(f"unterminated range-owning function {name}")

def proof_violations(overrides=None):
 overrides=overrides or {}; failures=[]
 if set(FUNCTION_PROOFS) != CONVERSION_FUNCTIONS:
  return ["conversion-function and proof populations differ"]
 for name,(path,want) in FUNCTION_PROOFS.items():
  text=overrides.get(path,(ROOT/path).read_text())
  try: body=function_body(text,name)
  except RuntimeError as e: failures.append(str(e)); continue
  got=hashlib.sha256(body.encode()).hexdigest()
  if got != want: failures.append(f"{name}: reviewed range proof changed ({path})")
 return failures

def constant_fits(row):
 """Accept only a compiler-constant expression demonstrably in its C range."""
 expression=row["source"].strip()
 # Expand the numeric object-like macros used by source constants. Unknown
 # identifiers make the exemption fail closed.
 macros={"INT_MAX":"2147483647", "INT_MIN":"(-2147483647-1)"}
 for path in (ROOT/"src").glob("*.[ch]"):
  for name,value in re.findall(r"^\s*#\s*define\s+(\w+)\s+([0-9.eE+\-/ ()]+)\s*(?:/\*.*)?$",path.read_text(errors="replace"),re.M):
   macros.setdefault(name,value.strip())
 for _ in range(8):
  changed=False
  for name,value in macros.items():
   replaced=re.sub(r"\b"+re.escape(name)+r"\b",f"({value})",expression)
   changed |= replaced != expression; expression=replaced
  if not changed: break
 expression=re.sub(r"\((?:float|double|long double)\)","",expression)
 expression=re.sub(r"(?<=\d)[fFlLuU]+\b","",expression)
 if re.search(r"[^0-9.eE+\-*/%() \t]",expression): return False
 try: value=float(eval(expression,{"__builtins__":{}},{}))
 except (ArithmeticError,SyntaxError,ValueError): return False
 if not math.isfinite(value): return False
 dest=row["dest"]
 bounds={"char":(-128,127),"signed char":(-128,127),"unsigned char":(0,255),
         "short":(-32768,32767),"unsigned short":(0,65535),
         "int":(-2147483648,2147483647),"unsigned int":(0,4294967295)}
 if dest not in bounds: return False
 lo,hi=bounds[dest]
 return lo <= value <= hi

def run(proof_overrides=None, commands_override=None):
 if not shutil.which("clang"):
  print("num-cast: clang is required (not found)"); return 2
 proofs=proof_violations(proof_overrides)
 if proofs:
  for failure in proofs: print("  VIOLATION:",failure)
  print(f"num-cast: FAIL: range-proofs={len(proofs)}")
  return 1
 try: cmds=commands() if commands_override is None else commands_override
 except RuntimeError as e: print("num-cast: FAIL:",e); return 1
 allrows=[]; raw=0
 try:
  for profile,src,flags in cmds:
   rs,n=ast(profile,src,flags); allrows += rs; raw += n
 except RuntimeError as e: print("num-cast: FAIL:",e); return 1
 violations=[]; constants=0
 for r in allrows:
  if r["constant"] and constant_fits(r): constants += 1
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
 p=subprocess.run(["clang",*CLANG_GUARD_FLAGS,str(path)],
                  text=True,capture_output=True)
 if p.returncode: raise RuntimeError(p.stderr)
 rows=[]; fn="<global>"
 for line in p.stdout.splitlines():
  m=FN.search(line)
  if m: fn=m.group(1)
  if "<FloatingToIntegral>" in line: rows.append(fn)
  if "CompoundAssignOperator" in line and re.search(r"ComputeResultTy='(?:float|double|long double)'",line):
   rows.append(fn)
 return rows

def selftest():
 if not shutil.which("clang"):
  print("num-cast: clang is required (not found)"); return 2
 plants=[
  ("explicit", "double f(void); void planted(void){int c=(int)f();(void)c;}", 1),
  ("implicit-argument", "#include <stdlib.h>\ndouble f(void); void planted(void){exit(f());}", 1),
  ("compound-float", "float f(void); void planted(void){int c=0;c+=f();}", 1),
  ("compound-double", "double f(void); void planted(void){int c=0;c+=f();}", 1),
  ("compound-long-double", "long double f(void); void planted(void){int c=0;c+=f();}", 1),
  ("implicit-return", "double f(void); int planted(void){return f();}", 1),
  ("two-casts", "double f(void); void planted(void){int c=(int)f()+(int)f();(void)c;}", 2),
 ]
 with tempfile.TemporaryDirectory(prefix="num_cast_ast.") as td:
  path=pathlib.Path(td)/"plant.c"; clean=0; caught=0
  if not constant_fits({"source":"3.0", "dest":"int"}):
   print("SELFTEST FAILED: representable constant clean control"); return 1
  if constant_fits({"source":"1e100", "dest":"int"}):
   print("SELFTEST FAILED: unrepresentable constant plant stayed green"); return 1
  for name,body,want in plants:
   path.write_text("int clean(void){return 0;}\n")
   if census(path): print(f"SELFTEST FAILED: {name} clean control"); return 1
   clean += 1
   path.write_text(body+"\n")
   got=[f for f in census(path) if f not in CONVERSION_FUNCTIONS]
   if len(got)!=want: print(f"SELFTEST FAILED: {name} wanted={want} got={len(got)}"); return 1
   caught += len(got)
  # Exercise run(), not a parallel toy policy: every approved helper gets a
  # clean control followed by a one-byte body mutation.  This includes the
  # num_to_i64_exact range-check deletion/weakening class from the review.
  proof_plants=0
  for name,(source,_) in FUNCTION_PROOFS.items():
   original=(ROOT/source).read_text()
   with contextlib.redirect_stdout(io.StringIO()):
    if run(commands_override=[]): return 1
   body=function_body(original,name)
   mutated=body.replace("<","<=",1) if "<" in body else body.replace("return"," return",1)
   override=original.replace(body,mutated,1)
   captured=io.StringIO()
   with contextlib.redirect_stdout(captured): rc=run({source:override},[])
   if rc != 1 or name not in captured.getvalue():
    print(f"SELFTEST FAILED: {name} range-proof plant stayed green"); return 1
   proof_plants += 1
 print(f"SELFTEST OK: {clean} clean controls; {caught} planted conversions red; {proof_plants} range-proof plants red")
 return 0

def main():
 ap=argparse.ArgumentParser(); ap.add_argument("--selftest",action="store_true"); a=ap.parse_args()
 return selftest() if a.selftest else run()
if __name__=="__main__": raise SystemExit(main())
