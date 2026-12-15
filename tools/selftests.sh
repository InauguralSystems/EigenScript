#!/usr/bin/env bash
# Checker calibration: the table owns commands, read dependencies and inherited pins.
# Each command is a separate process: never invoke a shell function under `||`.
set -eu
cd "$(dirname "$0")/.."
. tools/child_plan.sh
export EIGS_CHILD_PLAN_HELPER="$PWD/tools/child_plan.sh"
command -v python3 >/dev/null 2>&1 || { echo 'selftests: INSTRUMENT ERROR: python3 missing'; exit 2; }
# -I: PYTHONPATH, user site and the working directory load no code into the driver, which imports
# the standard library only (#2580).
exec python3 -I - "$@" <<'PY'
import ast, fnmatch, json, os, re, resource, shlex, shutil, subprocess, sys, tempfile, time
from pathlib import Path

def error(message):
    print('selftests: INSTRUMENT ERROR: ' + str(message), flush=True)
    raise SystemExit(2)

def git(*args):
    return subprocess.check_output(['git', '-c', 'safe.directory=*', *args]).decode().split('\0')

def resolve_ref(ref):
    result = subprocess.run(['git', '-c', 'safe.directory=*', 'rev-parse', '-q', '--verify', '--end-of-options', ref],
                            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
    return result.stdout.strip() if result.returncode == 0 else None

PRODUCT_TRIGGER_MAX_S = 60
# #1980 calls for at least 2x timeout headroom. This is an advisory report,
# not a red gate: no same-commit CI timing spread/noise floor has been measured.
TIME_BOUND_REPORT_SHARE = 0.5
# The job budget (#2580). A CI worker of `gate self-tests (changed rows)` runs its shard's selected
# rows one after another, so their sum is most of its time, and the merge queue removes a PR whose
# checks have not all reported within check_response_timeout_minutes (ruleset 17713865: 90
# minutes). Where those minutes start is not established (docs/internals/CI.md): they are counted here from
# the queue run's creation. JOB_OVERHEAD_S is the time from a queue run's creation to its self-test
# verdict, less the rows: 578 s to 715 s over the ten successful merge_group runs from 47896832020 to
# 48227535442, before the workers were split (jobs API, each run's created_at to the self-test job's
# completed_at, less its `total`; it holds the isolated http build, about 45 s, which no row's time
# includes), plus the aggregator's 5 s to 7 s after its workers, rounded up from 722 s. The rows
# leave a third of the limit spare, and that is a margin, not a guarantee: a PR's rows pass at up to
# 2,850 s, and the same rows stay inside 5,400 s of the queue run's creation only on a runner at most
# (5,400 - 722) / 2,850 = 1.64 times slower, while the plant row alone took 1,285 s to 2,310 s (1.80
# times) over nine hosted runs of the same code. docs/internals/CI.md#when-the-job-budget-fails says what to do when it trips, and why the share and
# the fail on a pull request stay. Only a worker's run is judged: `--changed`
# on Actions, which is what both ci.yml workers run (tools/ci_tier_check.sh [selftest-shards] holds
# their step to it). There a run over the share fails on a pull request or a dispatch, and in the
# merge queue only names the job, which a fail there would remove. Every other run prints the line:
# make precheck, and nightly.yml's `--all` job, scheduled or dispatched, which the queue does not
# wait on. The mode decides, not GITHUB_WORKFLOW_REF: ci_tier_check pins the workers' mode in the
# tree, while the ref's value exists only on a hosted runner, so no local case could check it.
QUEUE_LIMIT_S = 90 * 60
JOB_OVERHEAD_S = 750
JOB_BUDGET_SHARE = 2 / 3
# The shards (#2580). CI runs the selected rows in two workers at once, so the required check waits
# for the longer shard, not the sum: the plant row alone was about half of every all-rows run (1,886
# of 3,818 s in PR run 48219564281). A row's shard is SHARDS[its script], else DEFAULT_SHARD, so each
# row is in exactly one shard; main() refuses a DEFAULT_SHARD that is not in SHARD_NAMES, on every
# call, so a renamed shard cannot leave the other rows in a shard no worker runs. An entry whose
# script is not in the tree does nothing (the fixture trees of selftests_selection_selftest.sh), as
# for BODIES. Both checks read SHARD_NAMES from here:
# tools/ci_tier_check.sh [selftest-shards] checks that ci.yml runs each shard in exactly one worker
# whose success gate-selftests requires, and selftests_selection_selftest.sh checks that the shards'
# listings partition the unsharded one, here and in planted copies. docs/internals/CI.md, "When the job budget
# fails", lists the edits a new shard needs and the checks to run after them.
SHARDS = {'tools/phase2_plants.sh': 'plants'}
SHARD_NAMES = ('plants', 'rows')
SHARD_NAME_PATTERN = r'[a-z][a-z0-9_-]*'
DEFAULT_SHARD = 'rows'

def shard_of(target):
    return SHARDS.get(target, DEFAULT_SHARD)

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
    for name in SHARD_NAMES:
        if not isinstance(name, str) or not re.fullmatch(SHARD_NAME_PATTERN, name):
            error(f'invalid shard name {name!r} in SHARD_NAMES: expected {SHARD_NAME_PATTERN}')
    if DEFAULT_SHARD not in SHARD_NAMES:
        error(f'DEFAULT_SHARD {DEFAULT_SHARD!r} is not in SHARD_NAMES {SHARD_NAMES!r}: every row outside SHARDS '
              'would be in a shard no worker runs')
    # Nightly runs one --all worker per shard. Listing the matrix needs
    # only these declarations, before loading the registry or any probes.
    if args == ['--shards-json']:
        print(json.dumps(SHARD_NAMES))
        return 0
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
    allow_missing = '--allow-missing' in args
    if allow_missing:
        args.remove('--allow-missing')
        if os.environ.get('GITHUB_ACTIONS') == 'true':
            error('--allow-missing is only for local runs')
    listing = '--list' in args
    if listing:
        args.remove('--list')
        args = args or ['--all']
    if args not in (['--all'],) and not (len(args) == 2 and args[0] == '--changed'):
        error('usage: tools/selftests.sh --shards-json, or --all | --changed <base-ref> | --list [--all | --changed <base-ref>], '
              'optional --allow-missing locally, --shard ' + '|'.join(SHARD_NAMES))
    base = None
    if args[0] == '--changed':
        base = resolve_ref(args[1] + '^{commit}')
        if not base:
            error(f'--changed base {args[1]!r} does not resolve to a commit')
    pending_merge = base is not None and resolve_ref('MERGE_HEAD')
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
    # Load exactly this module under -I, without adding tools/ to sys.path.
    import runpy
    registry = runpy.run_path('tools/selftest_registry.py')
    requirements = {}
    fragments = {}
    for source, triggers, command, pins, requires in registry['read_registry']():
        argv = shlex.split(command)
        ci_job = None
        if argv[:1] == ['ci-step']:
            if len(argv) < 3:
                error(f'{source}: ci-step needs a job id and command')
            ci_job, ci_command = argv[1], ' '.join(argv[2:])
            target = triggers
            if ' ' in target or target not in implemented:
                error(f'{source}: ci-step trigger must name its self-test script')
            if ci_job not in jobs:
                error(f'{source}: ci-step CI job {ci_job!r} is missing')
            if not re.search(r'^\s{6,}run:\s*' + re.escape(ci_command) + r'\s*$', jobs[ci_job], re.M):
                error(f'{source}: ci-step command is missing from CI job {ci_job!r}: {ci_command}')
            gate = jobs.get('gate-selftests', '')
            needs = re.search(r'^\s{4}needs:\s*\[([^]]*)\]', gate, re.M)
            if not needs or ci_job not in [s.strip() for s in needs.group(1).split(',')]:
                error(f'{source}: gate-selftests does not need CI job {ci_job!r}')
            # A step's text runs to the next step, so it holds any comment between the two; a line
            # that starts with `#`, a YAML or a shell comment, runs no test and binds nothing (#2580).
            require_steps = ['\n'.join(l for l in step.split('\n') if not l.lstrip().startswith('#'))
                             for step in re.findall(r'^\s{6}- name: Require .*? success\n(.*?)(?=^\s{6}- |\Z)', gate, re.M | re.S)]
            if not any(f'needs.{ci_job}.result' in step and re.search(r'test\s+"\$[A-Z0-9_]+"\s*=\s*success', step) for step in require_steps):
                error(f'{source}: gate-selftests has no Require success check for CI job {ci_job!r}')
            argv = []
        else:
            target = None
        if ci_job is None and (len(argv) < 4 or argv[0] != 'timeout' or not argv[1].isdigit() or int(argv[1]) < 1):
            error(f'{source}: command needs timeout SECONDS')
        scripts = [s for s in argv[2:] if s.startswith(('tools/', 'tests/', 'bench/'))] if argv else [target]
        if not scripts or any(not Path(s).is_file() for s in scripts):
            error(f'{source}: command does not name an existing script')
        if ci_job is None and not any(re.fullmatch(mode, a) for a in argv):
            error(f'{source}: command lacks a self-test mode')
        hit = next((f for g in triggers.split() for f in product if f not in scripts and fnmatch.fnmatchcase(f, g)), None)
        frequent = hit is not None or '@pull_request' in triggers.split()
        if frequent and ci_job is None and int(argv[1]) > PRODUCT_TRIGGER_MAX_S:
            reason = f'matches product file {hit}' if hit else 'requests every pull request'
            error(f'{source}: trigger {reason} but the row\'s bound is {argv[1]}s '
                  f'(> {PRODUCT_TRIGGER_MAX_S}s): it would run on most PRs; key it on the checker and its helpers (#1352)')
        product_rows += bool(hit)
        target = scripts[0]
        if target in enrolled or target not in implemented:
            error(f'{source}: duplicate or non-self-test command: {target}')
        enrolled.add(target)
        requirements[target] = requires
        fragments[target] = source.rsplit(":", 1)[0]
        if not isinstance(pins, list) or any(not isinstance(p, dict) or not isinstance(p.get('pattern'), str) or not isinstance(p.get('count'), int) for p in pins):
            error(f'{source}: pins need pattern strings and integer counts')
        for pin in pins:
            re.compile(pin['pattern'])
        plan_pins = [p for p in pins if p['pattern'] == '^PLAN: [0-9]+$']
        if plan_pins and (len(plan_pins) != 1 or not all(isinstance(plan_pins[0].get(k), str) for k in ('pass', 'fail'))):
            error(f'{source}: PLAN pin needs declared pass and fail marker regexps')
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
    if base is not None:
        if pending_merge:
            # HEAD is the old side during an uncommitted merge. Compare the
            # resolved index/worktree candidate directly with the requested
            # incoming base so incoming-only staged paths do not become changes.
            changed.update(git('diff', '--no-renames', '--name-only', '-z', base))
            changed.update(git('diff', '--cached', '--no-renames', '--name-only', '-z', base))
        else:
            changed.update(git('diff', '--no-renames', '--name-only', '-z', base + '...HEAD'))
            changed.update(git('diff', '--no-renames', '--name-only', '-z'))
            changed.update(git('diff', '--cached', '--no-renames', '--name-only', '-z'))
        changed.update(git('ls-files', '--others', '--exclude-standard', '-z'))
    worker = os.environ.get('GITHUB_ACTIONS') == 'true' and args[0] == '--changed'
    event = os.environ.get('GITHUB_EVENT_NAME') if worker else None
    # PRs already exercise the full registry on a fragment edit. In the
    # queue each validated fragment identifies exactly one row to repeat,
    # even if its new triggers match nothing. A deletion has no such owner.
    registry_changes = {f for f in changed if f.startswith('tools/selftests.d/')}
    if event == 'merge_group':
        registry_changes.difference_update(fragments.values())
    all_rows = (args[0] != '--changed' or bool(registry_changes)
                or bool(changed & {'tools/selftests.sh', 'tools/selftest_registry.py', 'tools/host_probes.py', 'tools/selftests.txt'}))
    selected = [r for r in rows if all_rows or fragments[r[2]] in changed
                or (event == 'pull_request' and '@pull_request' in r[0])
                or any(fnmatch.fnmatchcase(f, p) for p in r[0] if p != '@pull_request' for f in changed)]
    sharding = ''
    if shard:
        sharding = f'shard {shard} of {len(selected)} selected rows; '
        selected = [r for r in selected if shard_of(r[2]) == shard]
    print(f'selftests: enrolment {len(enrolled)}/{len(implemented)}; product-triggered rows {product_rows} (bound <= {PRODUCT_TRIGGER_MAX_S}s each); {sharding}{len(selected)} self-tests selected', flush=True)
    if listing:
        for _, cmd, _, _, ci_job in selected:
            print(f'{cmd} (covered by CI job {ci_job})' if ci_job else cmd)
        return 0
    # Check the entire selection before executing even its first command.
    # Listing must work before the worker has prepared its dependencies.
    available = registry['probes']['available']
    missing = {}
    for _, _, target, _, _ in selected:
        absent = [name for name in requirements[target] if not available(name)]
        if absent:
            missing[target] = ', '.join(absent)
    if missing and not allow_missing:
        error('missing host requirements: ' + '; '.join(f'{t}: {names}' for t, names in missing.items()))
    for target, names in missing.items():
        print(f'selftests: SKIP: {target} missing {names}', flush=True)
    selected = [row for row in selected if row[2] not in missing]
    failed, total, instrument = 0, 0.0, False
    near_bound = []
    with tempfile.TemporaryDirectory(prefix='eigs-selftests-') as scratch:
        binaries = {}
        for _, command, target, pins, ci_job in selected:
            if ci_job:
                print(f'PASS: {target} covered by CI job {ci_job}', flush=True)
                continue
            env = dict(os.environ)
            timeout = shutil.which('timeout') or shutil.which('gtimeout') or error('timeout/gtimeout missing')
            variant = {'tests/test_http_slowloris.sh': 'http', 'tests/test_server_goldens.py': 'http'}.get(target)
            cap = (lambda: resource.setrlimit(resource.RLIMIT_AS, (1536000000, 1536000000))) if variant == 'gfx' else None
            try:
                if variant:
                    binary = env.get('SELFTEST_' + variant.upper()) or binaries.get(variant)
                    if not binary:
                        print(f'selftests: preparing isolated {variant} binary', flush=True)
                        tree = Path(tempfile.mkdtemp(prefix=variant + '-', dir=scratch))
                        for name in ('src', 'lib', 'tools'):
                            shutil.copytree(name, tree / name, ignore=shutil.ignore_patterns('eigenscript*', '*.o'))
                        for name in ('Makefile', 'VERSION'):
                            shutil.copy(name, tree / name)
                        # The C source/header share the binary prefix; copy those explicitly.
                        for path in Path('src').glob('eigenscript.*'):
                            shutil.copy(path, tree / path)
                        subprocess.run([timeout, '-k', '5', '600', 'make', '-C', str(tree), variant], check=True, stdout=subprocess.DEVNULL, preexec_fn=cap)
                        binary = str(tree / 'src/eigenscript')
                        binaries[variant] = binary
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
    # The budget is judged on the whole seconds it prints, so a printed 2850s is within (#2580).
    rows_s = round(total)
    job, budget, over_budget = rows_s + JOB_OVERHEAD_S, QUEUE_LIMIT_S * JOB_BUDGET_SHARE, False
    label = f' (shard {shard})' if shard else ''
    print(f'selftests: job budget{label}: rows {rows_s}s + overhead {JOB_OVERHEAD_S}s = {job}s, '
          f'{job / QUEUE_LIMIT_S:.0%} of the merge queue\'s {QUEUE_LIMIT_S}s limit; '
          f'budget {JOB_BUDGET_SHARE:.0%} ({budget:.0f}s): {"OVER" if job > budget else "within"}', flush=True)
    if job > budget and event == 'merge_group':
        print(f'::warning::gate self-tests (changed rows){label}: the rows took {rows_s}s, over the job budget '
              f'of {budget:.0f}s less {JOB_OVERHEAD_S}s overhead (#2580)', flush=True)
    elif job > budget and event in ('pull_request', 'workflow_dispatch'):
        over_budget = True
        print(f'FAIL: job budget{label}: the rows took {rows_s}s; with {JOB_OVERHEAD_S}s of overhead the job '
              f'passes {JOB_BUDGET_SHARE:.0%} of the merge queue\'s {QUEUE_LIMIT_S}s limit (#2580); what to do: '
              'docs/internals/CI.md#when-the-job-budget-fails', flush=True)
    skipped = f', {len(missing)} not run' if allow_missing else ''
    print(f'selftests: {len(selected)-failed} passed, {failed} failed{skipped}; total {total:.2f}s', flush=True)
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
