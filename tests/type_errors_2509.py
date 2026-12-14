#!/usr/bin/env python3
import json,os,re,subprocess,sys,tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
ROOT=Path(__file__).resolve().parents[1]
# Stateful whole-population calls deliberately have no fixture: they can raise for
# missing state rather than type. This gate only classifies calls which answer.
WRONG={'string':'"zz_census_2509"','number':'0','dict':'{"a": 1}','list':'[]'}; MODES=(None,'0','1'); MARK='CENSUS_DONE'
def kind_of(s):
 s=s.strip(); return 'string' if s.startswith('"') else 'dict' if s.startswith('{') else 'list' if s.startswith('[') else 'number' if re.fullmatch(r'-?\d+(\.\d+)?([eE][-+]?\d+)?',s) else 'other'
def program(setup,expr): return setup+'\ntry:\n    answer is '+expr+'\n    print of ("ANSWER:" + (str of answer))\ncatch e:\n    if ((type of e) == "dict") and (has_key of [e, "kind"]):\n        print of ("ERR:" + e.kind)\n        print of ("MSG:" + e.message)\n    else:\n        print of "THROWN"\nprint of "'+MARK+'"\n'
def run(binary,src,mode):
 with tempfile.TemporaryDirectory() as d:
  # Placeholders of tests/strict_shape_cases.json: @TMP@ is the probe's folder, @WAV@ a
  # tiny WAV written there, @DESCRIPTOR@ a source string (sandbox_run's documented
  # [source, ...] form; each limit position is tested the same either way). A placeholder
  # left over means the probe never reached its builtin: UNEXPANDED, never a pass.
  if '@WAV@' in src:
   import wave
   with wave.open(str(Path(d)/'sample.wav'),'wb') as w:
    w.setnchannels(1);w.setsampwidth(2);w.setframerate(44100);w.writeframes(b'\0\0'*32)
  src=src.replace('@TMP@',d).replace('@WAV@',str(Path(d)/'sample.wav')).replace('@DESCRIPTOR@','"return 42"')
  if re.search(r'@[A-Z_]+@',src):return 'UNEXPANDED'
  p=Path(d)/'p.eigs';p.write_text(src);env={k:v for k,v in os.environ.items() if not k.startswith('EIGS_')};env.update(SDL_VIDEODRIVER='dummy',SDL_AUDIODRIVER='dummy',DISPLAY='')
  if mode is not None:env['EIGS_STRICT']=mode
  try:r=subprocess.run([binary,str(p)],cwd=d,env=env,input='',capture_output=True,text=True,timeout=5)
  except subprocess.TimeoutExpired:return 'TIMEOUT'
  combined=r.stdout+'\n'+r.stderr
  hard=re.search(r'AddressSanitizer: (?!.*byte\(s\) leaked)|UndefinedBehaviorSanitizer|runtime error:|ThreadSanitizer|MemorySanitizer',combined)
  match=re.search(r'(ANSWER:|ERR:|THROWN)([^\n]*)',r.stdout)
  x=match.group(0) if match else 'NONE'
  lines=r.stdout.splitlines()
  if hard or ((MARK not in lines or r.returncode != 0) and x.startswith('ANSWER:')):return 'BROKEN'
  if MARK not in lines:return 'UNREACHED'
  if r.returncode != 0:return 'BROKEN'
  # A build without an extension registers stubs that raise one capability message.
  if x.startswith('ERR:') and re.search(r'^MSG:.*(capability unavailable|unavailable in this build)',r.stdout,re.M):return 'STUB'
  return 'ANSWER' if x.startswith('ANSWER:') else x
def main():
 import argparse
 ap=argparse.ArgumentParser()
 ap.add_argument('--check',action='store_true'); ap.add_argument('binary'); ap.add_argument('--out')
 ns=ap.parse_args(); b=str(Path(ns.binary).resolve());api=json.loads(subprocess.run([b,'--api','--json'],capture_output=True,text=True,check=True).stdout);jobs=[]
 for n in sorted(set(api['builtins'])):
  if n!='exit':
   for k,w in WRONG.items():jobs.append((n,'whole','-',k,'',n+' of '+w))
 # A case runs only when its builtin is in this binary (gfx, http and the
 # other extensions are optional builds); allowed rows of absent builtins are not expected.
 present=set(api['builtins'])|{x for v in api.get('extensions',{}).values() for x in v}
 for c in json.loads((ROOT/'tests/strict_shape_cases.json').read_text()):
  if c['name'] not in present: continue
  for i,a in enumerate(c['args']):
   for k,w in WRONG.items():
    if k!=kind_of(a):
     q=list(c['args']);q[i]=w;jobs.append((c['name'],'pos',str(i),k,c.get('setup',''),c['name']+' of '+(q[0] if len(q)==1 else '['+', '.join(q)+']')))
 def one(j):return j,[run(b,program(j[4],j[5]),m) for m in MODES]
 # Every probe owns a fresh cwd. Keep its strict modes in order and
 # collect independent rows in input order for deterministic diagnostics.
 with ThreadPoolExecutor(4) as ex: rr=list(ex.map(one,jobs))
 # A probe that never reached its builtin (UNREACHED: setup failed; UNEXPANDED: a
 # placeholder the census cannot fill) is SKIPPED only for a builtin named, with its
 # reason, in tests/type_errors_2509_fixture_skip.tsv. Anywhere else it fails the gate.
 fixture_skip={l.split('\t')[0] for l in (ROOT/'tests/type_errors_2509_fixture_skip.tsv').read_text().splitlines()[1:] if l}
 never={tuple(j[:4])+(j[5],) for j,v in rr if all(x in ('UNREACHED','UNEXPANDED') for x in v)}
 skipped={k for k in never if k[0] in fixture_skip}
 # A case that declares a device requirement (tests/strict_shape_cases.json) is
 # skipped here only when its own setup, run alone, also fails: the device is not
 # available on this runner (the macOS lanes cannot open SDL's dummy drivers). A
 # setup that works while the probe does not reach its builtin still fails. On
 # Linux every lane opens the dummy devices, so a device skip there is a failure:
 # the census may not measure less on the platform that carries its coverage.
 DEVICE={'sdl_dummy_audio','sdl_dummy_video','sdl_mixer'}
 device_cases={c['name']:c for c in json.loads((ROOT/'tests/strict_shape_cases.json').read_text())
               if c['name'] in present and DEVICE & set(c.get('requirements',[]))}
 never_pos={k[0] for k in never if k[1]=='pos'}
 device_down={n:sorted(DEVICE & set(c['requirements'])) for n,c in device_cases.items()
              if n in never_pos and run(b,program(c.get('setup',''),'null'),None)!='ANSWER'}
 device_skipped={k for k in never if k[1]=='pos' and k[0] in device_down}
 device_bad=sorted(device_skipped) if sys.platform.startswith('linux') else []
 skipped|=device_skipped
 unreached_bad=sorted(never-skipped)
 required=[]
 for line in (ROOT/'tests/type_errors_2509_required.tsv').read_text().splitlines()[1:]:
  name,setup,expr=line.split('\t'); setup=setup.replace('\\n','\n')
  required.append(((name,'required','-','-',expr),[run(b,program(setup,expr),m) for m in MODES]))
 out=Path(ns.out) if ns.out else None
 rows=[]
 for j,v in rr:
  if any(x=='ANSWER' for x in v): rows.append((*j[:4],j[5],*v))
 assert len(rr)==len(jobs)>0
 if out:
  f=out.open('w')
 else:
  f=open(os.devnull,'w')
 with f:
  f.write('builtin\tpop\tpos\twrong\texpr\tunset\ts0\ts1\n')
  for j,v in rr:f.write('\t'.join([j[0],j[1],j[2],j[3],j[5],*v])+'\n')
 allowed=ROOT/'tests/type_errors_2509_allowed.tsv'
 expected={}; docs=(ROOT/'docs/reference/BUILTINS.md').read_text()
 doc_rows={m.group(1):m.group(0) for m in re.finditer(r'^\| `([^`]+)` \|.*$',docs,re.M)}
 # Full generated cases live on their own page; keep citations within this builtin.
 details={m.group(1):m.group(2) for m in re.finditer(
  r'^## `([^`]+)`\n(.*?)(?=^## |\Z)', (ROOT/'docs/reference/builtin-errors.md').read_text(), re.M|re.S)}
 # A reason quotes a recognised part of the builtin's own row: its whole signature cell,
 # one backticked form of that cell, or one whole sentence of its description. A
 # fragment such as '| `usleep` |' or a few words out of a sentence is not a reason.
 def doc_fragments(row):
  cells=[c.strip() for c in row.strip().strip('|').split(' | ')]
  if len(cells)<3: return set()
  sig=cells[1]; desc=' | '.join(cells[2:])
  out={sig}|set(re.findall(r'`[^`]+`',sig))
  out|={x.strip() for x in re.split(r'(?<=[.;])\s+',desc) if x.strip()}
  return out
 reason_ok=True
 for line in allowed.read_text().splitlines()[1:]:
  c=line.split('\t'); key=tuple(c[:5]); reason=c[5] if len(c)>5 else ''
  if reason.startswith(('ANY: ', 'KIND: ')):
   quote=reason.split(': ',1)[1]
   valid=quote in doc_fragments(doc_rows.get(c[0],''))
  else: valid=False
  if not valid:
   print('FAIL: invalid allowed-row classification:', *key, reason)
   reason_ok=False
  if c[0] in present: expected[key]=reason
 other={}
 other_path=ROOT/'tests/type_errors_2509_other_kind.tsv'
 for line in other_path.read_text().splitlines()[1:]:
  c=line.split('\t'); key=tuple(c[:5]); kind=c[5]; quote=c[6]
  if not quote or not any(quote in text for text in (doc_rows.get(c[0],''),details.get(c[0],''))):
   print('FAIL: invalid other-kind classification:',*key,kind,quote); reason_ok=False
  other[key]=kind
 broken={tuple(j[:4])+(j[5],) for j,v in rr if any(x=='BROKEN' for x in v)}
 for key in sorted(broken)[:20]: print('FAIL: broken probe:', *key)
 actual={tuple(r[:5]) for r in rows}
 # A builtin that is a stub on every probe is not in this build: its rows are not expected.
 ext_names={x for v in api.get('extensions',{}).values() for x in v}
 stub_names={n for n in {j[0] for j,v in rr} & ext_names if all(x=='STUB' for j,v in rr if j[0]==n for x in v)}
 expected={k:v for k,v in expected.items() if k[0] not in stub_names}
 missing=set(expected)-actual-skipped; extra=actual-set(expected)
 # Every probe gives the same result in all three EIGS_STRICT states (unset, 0, 1).
 # The one exception is the IEEE trap: these pinned rows answer, and raise value
 # under EIGS_STRICT=1 only, and must give exactly that pattern. Any other
 # difference between states, of any result (answer, kind, stub, crash), is red.
 TRAP={('log','whole','-','number','log of 0'):('ANSWER','ANSWER','ERR:value'),
       ('log2','whole','-','number','log2 of 0'):('ANSWER','ANSWER','ERR:value'),
       ('log10','whole','-','number','log10 of 0'):('ANSWER','ANSWER','ERR:value'),
       ('divide','pos','1','number','divide of [[1, 2], 0]'):('ANSWER','ANSWER','ERR:value')}
 mixed=[]
 for j,v in rr:
  key=tuple(j[:4])+(j[5],)
  if key in TRAP:
   if tuple(v)!=TRAP[key]: mixed.append((key,v))
  elif len(set(v))>1: mixed.append((key,v))
 trap_absent=[k for k in TRAP if k[0] in present and k not in {tuple(j[:4])+(j[5],) for j,v in rr}]
 unreached={tuple(j[:4])+(j[5],) for j,v in rr if any(x=='UNREACHED' for x in v)}
 reached_pin={tuple(line.split('\t')) for line in
              (ROOT/'tests/type_errors_2509_reached.tsv').read_text().splitlines()[1:]}
 newly_unreached=(reached_pin & unreached)-skipped
 # A probe that reaches its builtin in some EIGS_STRICT states and not in another
 # (a crash under one state) is never a pass, pinned or not.
 partial=sorted(unreached-never)
 wrong_kind=[]
 for j,v in rr:
  key=tuple(j[:4])+(j[5],)
  if key in actual or key in unreached or key in never or j[0] in stub_names: continue
  allowed_kind=other.get(key,'type_mismatch')
  wanted='THROWN' if allowed_kind == 'THROWN' else 'ERR:'+allowed_kind
  # type_mismatch is always right for a wrong-typed argument; an other-kind row adds one more
  # accepted kind (a capability stub raises value on a build without the extension).
  # The kind is one kind in all three EIGS_STRICT states: a type error that depends
  # on the state is red even where either kind alone is accepted.
  if any(x not in (wanted,'ERR:type_mismatch') for x in v) or len(set(v))>1: wrong_kind.append((key,v,allowed_kind))
 required_bad=[(j,v) for j,v in required if any(x!='ERR:type_mismatch' for x in v)]
 for key in sorted(extra)[:20]: print('FAIL: unclassified silent answer:', *key)
 for key in sorted(missing)[:20]: print('FAIL: allowed row now raises:', *key)
 for key in sorted((set(expected)&unreached)-skipped)[:20]: print('FAIL: previously reached allowed row is now UNREACHED:',*key)
 for key in sorted(newly_unreached)[:20]: print('FAIL: committed REACHED row is now UNREACHED:',*key)
 for key in partial[:20]: print('FAIL: probe reaches its builtin in some EIGS_STRICT states and not in another:',*key)
 for key,v,kind in wrong_kind[:20]: print('FAIL: wrong error kind:',*key,'expected='+kind,'actual='+','.join(v))
 for key,v in mixed: print('FAIL: result depends on EIGS_STRICT:',*key,'results='+','.join(v))
 for key in trap_absent: print('FAIL: pinned IEEE trap row is not in the population:',*key)
 for key in sorted(skipped-device_skipped): print('SKIP: fixture unavailable here:',*key)
 for n,reqs in sorted(device_down.items()): print('SKIP: device unavailable here ('+','.join(reqs)+'): its setup fails alone, so every probe of',n,'is skipped')
 for key in device_bad[:20]: print('FAIL: device skip on Linux, where the census must reach it:',*key)
 for key,v in required_bad: print('FAIL: required type mismatch:',*key,'actual='+','.join(v))
 for key in unreached_bad[:20]: print('FAIL: probe never reached its builtin (not in the fixture list):',*key)
 ok=not unreached_bad and not device_bad and not partial and not mixed and not trap_absent and not missing and not extra and not broken and not newly_unreached and not wrong_kind and not required_bad and reason_ok
 print(f"{'PASS' if ok else 'FAIL'}: type_errors_2509 examined={len(rr)} population={len(jobs)} answering={len(rows)} allowed={len(expected)} unreached={len(unreached)} skipped={len(skipped)} stub_builtins={len(stub_names)}")
 return int(ns.check and not ok)
raise SystemExit(main())
