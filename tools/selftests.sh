#!/usr/bin/env bash
# Checker calibration: the table owns commands, read dependencies and inherited pins.
# Each command is a separate process: never invoke a shell function under `||`.
set -eu
cd "$(dirname "$0")/.."
. tools/child_plan.sh
export EIGS_CHILD_PLAN_HELPER="$PWD/tools/child_plan.sh"
command -v python3 >/dev/null 2>&1 || { echo 'selftests: INSTRUMENT ERROR: python3 missing'; exit 2; }
exec python3 - "$@" <<'PY'
import ast, fnmatch, json, os, re, resource, shlex, shutil, subprocess, sys, tempfile, time
from pathlib import Path

def error(message):
    print('selftests: INSTRUMENT ERROR: ' + str(message), flush=True)
    raise SystemExit(2)

def git(*args):
    return subprocess.check_output(['git', '-c', 'safe.directory=*', *args]).decode().split('\0')

def git_ref_exists(ref):
    return subprocess.run(['git', '-c', 'safe.directory=*', 'rev-parse', '-q', '--verify', ref],
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0

PRODUCT_TRIGGER_MAX_S = 60
# #1980 calls for at least 2x timeout headroom. This is an advisory report,
# not a red gate: no same-commit CI timing spread/noise floor has been measured.
TIME_BOUND_REPORT_SHARE = 0.5
# The job budget (#2580). A CI worker of `gate self-tests (changed rows)` runs its shard's selected
# rows one after another, so their sum is most of its time, and the merge queue removes a PR whose
# checks have not all reported within check_response_timeout_minutes (ruleset 17713865: 90
# minutes). JOB_OVERHEAD_S is a job's time outside the rows, from #2559's queue run (45847499574):
# 5 min 49 s from queueing to the job's start and 2 min 17 s of its other steps, rounded up. The
# rows must leave a third of the limit spare: one queue runner measured 18% slower than the PR run
# of the same rows, and one PR runner 43% slower than a dispatch of the same head (48219564281 vs
# 48219568314). On a pull request or a dispatch a run over the share fails; in the merge queue it
# only names the job, which a fail there would remove. Any other run (make precheck, the nightly
# all-rows job, which the queue does not wait on) prints the line.
QUEUE_LIMIT_S = 90 * 60
JOB_OVERHEAD_S = 600
JOB_BUDGET_SHARE = 2 / 3
# The shards (#2580). CI runs the selected rows in two workers at once, so the required check waits
# for the longer shard, not the sum: the plant row alone was about half of every all-rows run (1,886
# of 3,818 s in PR run 48219564281). A row's shard is SHARDS[its script], else 'rows', so each row
# is in exactly one shard. An entry whose script is not in the tree does nothing (the fixture trees
# of selftests_selection_selftest.sh), as for BODIES. main() checks that ci.yml runs each shard in
# exactly one worker whose success gate-selftests requires; selftests_selection_selftest.sh checks
# that the shards' listings partition the unsharded one, here and in planted copies.
SHARDS = {'tools/phase2_plants.sh': 'plants'}
SHARD_NAMES = ('plants', 'rows')
# The one step of a shard's worker that runs its rows: exactly this, with nothing appended or
# prefixed and no other key, so that the rows and the job budget decide the worker's result.
SHARD_RUN_STEP = ("      - if: steps.select.outputs.n != '0'\n"
                  "        name: Self-tests for changed gates\n"
                  "        run: bash tools/selftests.sh --changed '${{{{ steps.select.outputs.base }}}}' --shard {shard}\n")

def shard_of(target):
    return SHARDS.get(target, 'rows')

def shard_workers(jobs, workflow):
    """The ci.yml worker of each shard; an instrument error names what could leave a row unrun."""
    workers = {}
    for shard in SHARD_NAMES:
        step = SHARD_RUN_STEP.format(shard=shard)
        found = [jid for jid, text in jobs.items() if re.search('^' + re.escape(step) + '(?!        )', text, re.M)]
        if len(found) != 1:
            error(f'ci.yml: shard {shard} is run by {len(found)} jobs {found}, not 1; its step must read exactly:\n{step}')
        workers[shard] = found[0]
    if len(set(workers.values())) != len(workers):
        error(f'ci.yml: the shards share a worker {workers}: they run one after the other, not at once')
    # Any other line that calls the driver is its worker's own selection: `--list --shard` of the same
    # shard, so that a worker builds and runs exactly when its shard has a row.
    for jid, text in jobs.items():
        mine = [s for s, w in workers.items() if w == jid]
        for line in text.splitlines():
            if 'tools/selftests.sh' not in line or line.lstrip().startswith('#'):
                continue
            if not mine or not (line == SHARD_RUN_STEP.format(shard=mine[0]).splitlines()[2] or
                                re.search(r'\s--list --shard ' + mine[0] + r'(\s|$)', line) and line.count('--shard') == 1):
                error(f'ci.yml job {jid}: `{line.strip()}` runs or selects rows outside its one shard')
    gate = jobs.get('gate-selftests', '')
    needs = re.search(r'^ {4}needs:\s*\[([^]]*)\]', gate, re.M)
    if re.search(r'^defaults:', workflow, re.M) or re.search(r'^ {4}defaults:', gate, re.M):
        error('ci.yml: a defaults: block could change the shell that gate-selftests tests its workers in')
    # A Require step that reads a worker's result holds only name, env and run, and its script is
    # `test "$VAR" = success` lines, each VAR bound to needs.<job>.result. The runner's shell stops at
    # the first that fails, so a worker that was skipped, cancelled or failed fails the check.
    tested = set()
    for step in re.findall(r'^ {6}- name: Require .*? success\n(.*?)(?=^ {6}- |\Z)', gate, re.M | re.S):
        bound = dict(re.findall(r'^ {10}([A-Z0-9_]+): \$\{\{ needs\.([A-Za-z0-9_-]+)\.result \}\}$', step, re.M))
        if not set(bound.values()) & set(workers.values()):
            continue
        keys = re.findall(r'^ {8}([A-Za-z_-]+):', step, re.M)
        body = step.splitlines()
        at = next((i for i, l in enumerate(body) if l.startswith('        run:')), len(body))
        first = body[at][len('        run:'):].strip() if at < len(body) else ''
        script = ([] if first == '|' else [first]) + [l.strip() for l in body[at + 1:] if l.startswith(' ' * 10)]
        tests = [re.fullmatch(r'test "\$([A-Z0-9_]+)" = success', l) for l in script if l]
        if sorted(keys) != ['env', 'run'] or not tests or not all(m and m.group(1) in bound for m in tests):
            error('ci.yml: gate-selftests reads a self-test worker\'s result in a step that is not only '
                  '`test "$VAR" = success` lines (no other key, command or condition): it could pass a '
                  'worker that did not succeed')
        tested |= {bound[m.group(1)] for m in tests}
    for shard, worker in workers.items():
        if not needs or worker not in [s.strip() for s in needs.group(1).split(',')]:
            error(f'ci.yml: gate-selftests does not need shard {shard}\'s worker {worker!r}')
        if worker not in tested:
            error(f'ci.yml: gate-selftests has no Require success check for shard {shard}\'s worker {worker!r}')
    return workers

# A self-test whose body is a Python module of its own (#2330): body -> the script that dispatches
# to it. The dispatch pattern matches the body's own calls of the mode, but the body has no command;
# its row is its dispatcher's. An entry is an exemption, accepted by whoever reviews the change that
# adds it. main() checks what an honest entry gets wrong, for each entry whose body is in the tree:
# both files are Python and stand in one directory; the body still matches the pattern (or the entry
# is stale); the dispatcher has a row; the body is one of that row's triggers, so that a change to
# the body runs the row; the dispatcher has an import statement for the body's module name; and no
# `if`, `while` or conditional expression in the body tests `__name__`. The last check catches the
# ordinary entry-point guard. It does not prove that the body cannot run as a self-test of its own:
# a module-level statement that reads `sys.argv` passes it.
# An entry whose body is not in the tree does nothing: the fixture trees of
# selftests_selection_selftest.sh hold this script and none of the files it names.
BODIES = {'tools/observer_oracle/reveal_selftest.py': 'tools/observer_oracle/reveal.py'}

def child_plan_verdict(output, rc, pass_re, fail_re):
    return subprocess.run(
        ['bash', '-c', '. "$1"; child_plan_ok "$(cat "$2")" "$3" "$4" "$5"',
         'child-plan', os.environ['EIGS_CHILD_PLAN_HELPER'], '/dev/stdin',
         str(rc), pass_re, fail_re], input=output, text=True).returncode

def main():
    args = sys.argv[1:]
    if args == ['--calibrate-plan']:
        plants = [('short', 'PLAN: 3\n  PASS: one\n  PASS: two\n'),
                  ('plan-only', 'PLAN: 49\n')]
        for name, output in plants:
            if child_plan_verdict(output, 0, '^  PASS:', '^  FAIL:') == 0:
                print(f'  FAIL: {name} plant passed selftests child-plan verdict')
                return 1
            print(f'  PASS: {name} plant failed selftests child-plan verdict')
        print('PLAN: 2')
        return 0
    shard = None
    if '--shard' in args:
        at = args.index('--shard')
        if at + 1 >= len(args) or args[at + 1] not in SHARD_NAMES:
            error('--shard takes one of: ' + ' '.join(SHARD_NAMES))
        shard = args.pop(at + 1)
        args.pop(at)
    listing = '--list' in args
    if listing:
        args.remove('--list')
        args = args or ['--all']
    if args not in (['--all'],) and not (len(args) == 2 and args[0] == '--changed'):
        error('usage: tools/selftests.sh --all | --changed <base-ref> | --list [--shard ' + '|'.join(SHARD_NAMES) + ']')
    pending_merge = args[0] == '--changed' and git_ref_exists('MERGE_HEAD')
    if pending_merge:
        unresolved = set(git('diff', '--diff-filter=U', '--no-renames', '--name-only', '-z')) - {''}
        if unresolved:
            error('unresolved merge; resolve candidate paths before changed selection: ' +
                  ' '.join(sorted(unresolved)))
    # Recognise shell/Python dispatch idioms; new language idioms need extending here.
    # Calls/prose are not implementations. mutants tests the product.
    mode = r'(?:--self-?test(?:-paths)?|selftest)'
    dispatch = re.compile(r'(?:==?|\bin\b|add_argument).*?[\'\"]' + mode + r'[\'\"]|(?:^|;;)\s*' + mode + r'\)|[\'\"]' + mode + r'[\'\"]\s+in\b|^\s*if .*?=\s*--selftest\b', re.M)
    implemented = set()
    for directory in ('tools', 'tests', 'bench'):
        for path in Path(directory).rglob('*'):
            if not path.is_file() or path.as_posix() in ('tools/selftests.sh', 'tools/mutants.sh'):
                continue
            try:
                source = path.read_text()
            except UnicodeError:
                continue
            code = '\n'.join(s for s in source.splitlines() if not s.lstrip().startswith('#'))
            if dispatch.search(code):
                implemented.add(path.as_posix())
    bodies = {body: owner for body, owner in BODIES.items() if Path(body).is_file()}
    for body, owner in bodies.items():
        if not (body.endswith('.py') and owner.endswith('.py')) or Path(body).parent != Path(owner).parent:
            error(f'self-test body {body}: a BODIES entry names two Python files in one directory')
        if body not in implemented:
            error(f'self-test body {body} does not match the dispatch pattern: its BODIES entry is stale')
    implemented -= set(bodies)
    # Product files change on most PRs, so a row triggered by one runs on most
    # PRs (#1352). Allowed only when its own timeout bound keeps that cheap:
    # the section_plan row keyed on the runner (bound 1860s) made precheck take
    # 8 minutes for every contribution that added a test (#1347 run 3).
    # The runner and top-level tests/test_* count too: a contribution that
    # adds a test adds tests/test_x.eigs and a runner section. Helpers
    # (suite_plan.sh, lsan_classify.sh) and fixture dirs are checker inputs.
    # A row's own command scripts are exempt for that row.
    product = [f for f in git('ls-files', '-z') if f in ('tests/run_all_tests.sh', 'CHANGELOG.md', 'README.md')
               or f.startswith('tests/sections/')
               or f.startswith(('src/', 'lib/', 'docs/', 'examples/'))
               or (f.startswith('tests/test_') and f.count('/') == 1)]
    if len(product) < 100:
        error(f'product population examined={len(product)} is below 100 (git ls-files failed?)')
    rows, enrolled, product_rows = [], set(), 0
    workflow = Path('.github/workflows/ci.yml').read_text()
    jobs = {m.group(1): m.group(2) for m in re.finditer(r'^  ([A-Za-z0-9_-]+):\n(.*?)(?=^  [A-Za-z0-9_-]+:|\Z)', workflow, re.M | re.S)}
    shard_workers(jobs, workflow)
    for n, line in enumerate(Path('tools/selftests.txt').read_text().splitlines(), 1):
        if not line.strip() or line.startswith('#'):
            continue
        fields = [s.strip() for s in line.split(' | ')]
        if len(fields) not in (2, 3):
            error(f'selftests.txt:{n}: expected triggers | command | optional JSON pin')
        triggers, command = fields[:2]
        argv = shlex.split(command)
        ci_job = None
        if argv[:1] == ['ci-step']:
            if len(argv) < 3:
                error(f'selftests.txt:{n}: ci-step needs a job id and command')
            ci_job, ci_command = argv[1], ' '.join(argv[2:])
            target = triggers
            if ' ' in target or target not in implemented:
                error(f'selftests.txt:{n}: ci-step trigger must name its self-test script')
            if ci_job not in jobs:
                error(f'selftests.txt:{n}: ci-step CI job {ci_job!r} is missing')
            if not re.search(r'^\s{6,}run:\s*' + re.escape(ci_command) + r'\s*$', jobs[ci_job], re.M):
                error(f'selftests.txt:{n}: ci-step command is missing from CI job {ci_job!r}: {ci_command}')
            gate = jobs.get('gate-selftests', '')
            needs = re.search(r'^\s{4}needs:\s*\[([^]]*)\]', gate, re.M)
            if not needs or ci_job not in [s.strip() for s in needs.group(1).split(',')]:
                error(f'selftests.txt:{n}: gate-selftests does not need CI job {ci_job!r}')
            require_steps = re.findall(r'^\s{6}- name: Require .*? success\n(.*?)(?=^\s{6}- |\Z)', gate, re.M | re.S)
            if not any(f'needs.{ci_job}.result' in step and re.search(r'test\s+"\$[A-Z0-9_]+"\s*=\s*success', step) for step in require_steps):
                error(f'selftests.txt:{n}: gate-selftests has no Require success check for CI job {ci_job!r}')
            argv = []
        else:
            target = None
        if ci_job is None and (len(argv) < 4 or argv[0] != 'timeout' or not argv[1].isdigit() or int(argv[1]) < 1):
            error(f'selftests.txt:{n}: command needs timeout SECONDS')
        scripts = [s for s in argv[2:] if s.startswith(('tools/', 'tests/', 'bench/'))] if argv else [target]
        if not scripts or any(not Path(s).is_file() for s in scripts):
            error(f'selftests.txt:{n}: command does not name an existing script')
        if ci_job is None and not any(re.fullmatch(mode, a) for a in argv):
            error(f'selftests.txt:{n}: command lacks a self-test mode')
        hit = next((f for g in triggers.split() for f in product if f not in scripts and fnmatch.fnmatchcase(f, g)), None)
        if hit and ci_job is None and int(argv[1]) > PRODUCT_TRIGGER_MAX_S:
            error(f'selftests.txt:{n}: trigger matches product file {hit} but the row\'s bound is {argv[1]}s '
                  f'(> {PRODUCT_TRIGGER_MAX_S}s): it would run on most PRs; key it on the checker and its helpers (#1352)')
        product_rows += bool(hit)
        target = scripts[0]
        if target in enrolled or target not in implemented:
            error(f'selftests.txt:{n}: duplicate or non-self-test command: {target}')
        enrolled.add(target)
        pins = json.loads(fields[2]) if len(fields) == 3 and fields[2] not in ('', '-') else []
        if not isinstance(pins, list) or any(not isinstance(p, dict) or not isinstance(p.get('pattern'), str) or not isinstance(p.get('count'), int) for p in pins):
            error(f'selftests.txt:{n}: pins need pattern strings and integer counts')
        for pin in pins:
            re.compile(pin['pattern'])
        plan_pins = [p for p in pins if p['pattern'] == '^PLAN: [0-9]+$']
        if plan_pins and (len(plan_pins) != 1 or not all(isinstance(plan_pins[0].get(k), str) for k in ('pass', 'fail'))):
            error(f'selftests.txt:{n}: PLAN pin needs declared pass and fail marker regexps')
        rows.append((triggers.split(), command, target, pins, ci_job))
    for body, owner in bodies.items():
        row = next((r for r in rows if r[2] == owner), None)
        if row is None:
            error(f'self-test body {body}: its dispatcher {owner} has no row')
        if not any(fnmatch.fnmatchcase(body, g) for g in row[0]):
            error(f'self-test body {body} is not a trigger of the row of {owner}')
        if any(isinstance(n, (ast.If, ast.While, ast.IfExp))
               and any(isinstance(x, ast.Name) and x.id == '__name__' for x in ast.walk(n.test))
               for n in ast.walk(ast.parse(Path(body).read_text()))):
            error(f'self-test body {body} tests __name__: a module with an entry point of its own needs its own row')
        stem = Path(body).stem
        if not any(isinstance(n, ast.Import) and any(a.name == stem for a in n.names) or isinstance(n, ast.ImportFrom) and n.module == stem
                   for n in ast.walk(ast.parse(Path(owner).read_text()))):
            error(f'self-test body {body} is not imported by {owner}')
    if not rows or enrolled != implemented:
        error('enrolment mismatch: missing=' + repr(sorted(implemented - enrolled)) + ' stale=' + repr(sorted(enrolled - implemented)))
    for script, name in SHARDS.items():
        if name not in SHARD_NAMES or Path(script).is_file() and script not in enrolled:
            error(f'SHARDS entry {script}: {name!r} is not a shard, or no row runs the script')
    changed = set()
    if args[0] == '--changed':
        if pending_merge:
            # HEAD is the old side during an uncommitted merge. Compare the
            # resolved index/worktree candidate directly with the requested
            # incoming base so incoming-only staged paths do not become changes.
            changed.update(git('diff', '--no-renames', '--name-only', '-z', args[1]))
            changed.update(git('diff', '--cached', '--no-renames', '--name-only', '-z', args[1]))
        else:
            changed.update(git('diff', '--no-renames', '--name-only', '-z', args[1] + '...HEAD'))
            changed.update(git('diff', '--no-renames', '--name-only', '-z'))
            changed.update(git('diff', '--cached', '--no-renames', '--name-only', '-z'))
        changed.update(git('ls-files', '--others', '--exclude-standard', '-z'))
    all_rows = args[0] != '--changed' or bool(changed & {'tools/selftests.sh', 'tools/selftests.txt'})
    selected = [r for r in rows if all_rows or any(fnmatch.fnmatchcase(f, p) for f in changed for p in r[0])]
    sharding = ''
    if shard:
        sharding = f'shard {shard} of {len(selected)} selected rows; '
        selected = [r for r in selected if shard_of(r[2]) == shard]
    print(f'selftests: enrolment {len(enrolled)}/{len(implemented)}; product-triggered rows {product_rows} (bound <= {PRODUCT_TRIGGER_MAX_S}s each); {sharding}{len(selected)} self-tests selected', flush=True)
    if listing:
        for _, cmd, _, _, ci_job in selected:
            print(f'{cmd} (covered by CI job {ci_job})' if ci_job else cmd)
        return 0
    failed, total, instrument = 0, 0.0, False
    near_bound = []
    with tempfile.TemporaryDirectory(prefix='eigs-selftests-') as scratch:
        for _, command, target, pins, ci_job in selected:
            if ci_job:
                print(f'PASS: {target} covered by CI job {ci_job}', flush=True)
                continue
            env = dict(os.environ)
            timeout = shutil.which('timeout') or shutil.which('gtimeout') or error('timeout/gtimeout missing')
            variant = {'tests/test_http_slowloris.sh': 'http'}.get(target)
            cap = (lambda: resource.setrlimit(resource.RLIMIT_AS, (1536000000, 1536000000))) if variant == 'gfx' else None
            try:
                if variant:
                    binary = env.get('SELFTEST_' + variant.upper())
                    if not binary:
                        print(f'selftests: preparing isolated {variant} binary', flush=True)
                        tree = Path(scratch) / variant
                        tree.mkdir()
                        for name in ('src', 'lib', 'tools'):
                            shutil.copytree(name, tree / name, ignore=shutil.ignore_patterns('eigenscript*', '*.o'))
                        for name in ('Makefile', 'VERSION'):
                            shutil.copy(name, tree / name)
                        # The C source/header share the binary prefix; copy those explicitly.
                        for path in Path('src').glob('eigenscript.*'):
                            shutil.copy(path, tree / path)
                        subprocess.run([timeout, '-k', '5', '600', 'make', '-C', str(tree), variant], check=True, stdout=subprocess.DEVNULL, preexec_fn=cap)
                        binary = str(tree / 'src/eigenscript')
                    env['EIGS' if variant == 'http' else 'EIGS_SWEEP_BIN'] = str(Path(binary).resolve())
            except (OSError, subprocess.SubprocessError) as exc:  # this row's setup failed: its FAIL, not the run's
                failed += 1
                print(f'FAIL: {target} setup: {exc}', flush=True)
                continue
            # HTTP readiness's public wrapper uses src/ as cwd; call its implementation there.
            cwd = 'src' if target == 'tests/http_readiness.py' else '.'
            argv = shlex.split(command)
            bound = int(argv[1])
            argv[0] = timeout
            argv[1:1] = ['-k', '5']
            if cwd == 'src':
                argv[argv.index(target)] = '../' + target
            start = time.monotonic()
            result = subprocess.run(argv, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, preexec_fn=cap)
            instrument |= result.returncode in (2, 126, 127)
            reasons = [] if result.returncode == 0 else [f'exit {result.returncode}' + (' (timeout)' if result.returncode == 124 else '')]
            plan_pin = next((p for p in pins if p['pattern'] == '^PLAN: [0-9]+$'), None)
            if plan_pin:
                if child_plan_verdict(result.stdout, result.returncode, plan_pin['pass'], plan_pin['fail']) != 0:
                    reasons.append('child plan contract failed')
            for pin in pins:
                pattern, wanted = pin['pattern'], pin['count']
                matches = re.findall(pattern, result.stdout, re.M)
                found = (int(matches[0]) if len(matches) == 1 else -1) if pin.get('value') else len(matches)
                if (found < wanted if pin.get('floor') else found != wanted):
                    reasons.append(f'pin {pattern!r}: found {found}, wanted {wanted}')
            seconds = time.monotonic() - start
            total += seconds
            failed += bool(reasons)
            if not reasons and seconds > bound * TIME_BOUND_REPORT_SHARE:
                near_bound.append((target, seconds, bound))
            print(f'{"FAIL" if reasons else "PASS"}: {target} {seconds:.2f}s' + (': ' + '; '.join(reasons) if reasons else ''), flush=True)
            if reasons or 'SKIP' in result.stdout:
                print(result.stdout, end='', flush=True)
    job, budget, over_budget = total + JOB_OVERHEAD_S, QUEUE_LIMIT_S * JOB_BUDGET_SHARE, False
    label = f' (shard {shard})' if shard else ''
    print(f'selftests: job budget{label}: rows {total:.0f}s + overhead {JOB_OVERHEAD_S}s = {job:.0f}s, '
          f'{job / QUEUE_LIMIT_S:.0%} of the merge queue\'s {QUEUE_LIMIT_S}s limit; '
          f'budget {JOB_BUDGET_SHARE:.0%} ({budget:.0f}s): {"OVER" if job > budget else "within"}', flush=True)
    event = os.environ.get('GITHUB_EVENT_NAME') if os.environ.get('GITHUB_ACTIONS') == 'true' else None
    if job > budget and event == 'merge_group':
        print(f'::warning::gate self-tests (changed rows){label}: the rows took {total:.0f}s, over the job budget '
              f'of {budget:.0f}s less {JOB_OVERHEAD_S}s overhead (#2580)', flush=True)
    elif job > budget and event in ('pull_request', 'workflow_dispatch'):
        over_budget = True
        print(f'FAIL: job budget{label}: the rows took {total:.0f}s; with {JOB_OVERHEAD_S}s of overhead the job '
              f'passes {JOB_BUDGET_SHARE:.0%} of the merge queue\'s {QUEUE_LIMIT_S}s limit (#2580)', flush=True)
    print(f'selftests: {len(selected)-failed} passed, {failed} failed; total {total:.2f}s', flush=True)
    print(f'selftests: time-bound report (>{TIME_BOUND_REPORT_SHARE:.0%} of bound; advisory only): '
          f'{len(near_bound)} passing rows', flush=True)
    for target, seconds, bound in near_bound:
        print(f'  HEADROOM: {target} {seconds:.2f}s / {bound}s ({seconds / bound:.1%})', flush=True)
    return 2 if instrument else int(bool(failed) or over_budget)

try:
    sys.exit(main())
except Exception as exc:
    error(exc)
PY
