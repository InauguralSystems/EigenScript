# CI: what runs on your PR, what runs on main, what runs nightly

Continuous integration here has three lanes. This page says which gate lives
where, why, and what a contributor should expect to wait for.

The [instrument register](INSTRUMENTS.md) records each deciding device’s baseline, validation, resolution, population, blind spots, and next improvement.

## Action pins and release authority

Pin external actions to full commit SHAs, including actions called from
composites. GitHub exposes enforcement in Settings → Actions → General
under Actions permissions. Read `sha_pinning_required` from the repository
Actions permissions API to verify the effective setting (#2343). A clean
workflow scan alone cannot establish that GitHub enforces it.

The release job checks out the tag under `source/` and copies only LICENSE
to the workspace root alongside downloaded binaries. Its checksums,
attestations and upload patterns therefore exclude checkout files.

The ancestry and review checks from #2217 apply to workflows that invoke
them. Older selectable workflows may omit them. Until #2294 is resolved,
keep release cuts on hold. A trusted publisher must control tag creation,
release writes and registry writes independently of the selected revision.
Protecting a new job with an environment alone leaves old jobs that request
write access with their own workflow token outside that environment.

## The measurement that forced the split

PR #1158 (head `8cc1f2d`, 26 checks, all green):

| Check | Minutes |
|---|---|
| macos / macos-15-intel | 35 |
| asan + ubsan / HTTP and model full suite | 26 |
| asan + ubsan / core and LSP | 22 |
| extensions / http+model and ancillary checks | 20 |
| macos / macos-latest | 15 |
| linux / gcc | 13 |
| extensions / zlib, net, gfx full suite | 13 each |
| db extension (postgres service) | 12 |
| linux / clang | 10 |
| replay differential, freestanding, CodeQL C | 2 each |
| valgrind, jit differential, install, bench, tsan, scope | ≤ 1 each |

35 minutes of wall clock, about 200 machine-minutes. Two findings:

1. **The same full suite ran in TEN jobs** — gcc, clang, zlib, net,
   gfx, http, db, asan-core, asan-http, two macOS — differing only in the
   extension surface of the binary they built. A zlib build has exactly one
   section the gcc build does not; it paid for all of them.
2. **Section [99i] ran a large compile-line audit inside every suite job.**
   The old gate dry-ran Makefile targets and scanned scripts, adding minutes
   per run for a property that now follows from one shared flags file.

## PR lane (`pull_request`)

- `scope` skips code-only steps for a docs-only PR. The doc gates still run.
  The independent `spec Lean` scope covers README.md, Markdown under docs/,
  docs/llms.txt and tracked EigenScript programs in tests/ and examples/
  so parity inventory changes are checked before the queue.
  `tools/ci_scope.sh` fails closed. A PR is docs-only only when every
  changed path is plainly docs:
  - it is a `.md` file that git prints unquoted;
  - wherever it exists on either side of the diff, it is a regular file,
    not a symlink or a submodule;
  - it is outside `tests/` and `changes/`, and it is not `CHANGELOG.md`.

  Anything else is code (#1777). The merge queue runs the tier 1 suites whatever
  the PR's scope, so a PR-stage skip is never the last check on a merge
  through the queue. The Protection ruleset lets an administrator bypass the
  queue; then only the PR-stage checks have run, and there a lane skips only
  a PR that is plainly docs.
- Linux gcc and clang, server (HTTP+net), gfx, zlib, net, and the PostgreSQL full
  build each run the complete suite against their own binary.
- The HTTP+net ASan binary runs the complete suite across weight-balanced
  shards. The required aggregator verifies coverage and the leak tally.
- The required `macos / macos-latest` check reports on Ubuntu. Both native
  macOS suites run nightly.
- Differential, compiler, doc, and gate self-tests continue on their existing
  jobs. The separate playground workflow builds real wasm32 on every PR.
- `observer oracle (floor)` is required. Like the differentials, it runs on
  every code change, and a docs-only PR skips it (**Observer oracle**, below).

## The playground: the real wasm32 build, on the PR

The browser playground is `web/build.sh` compiled by emcc (wasm32). Until #1255
the only place that ran was `.github/workflows/pages.yml` on **push to
`main`** — after the merge. It was red on `main` for five commits in a row
(517cf08 back to 0ac8a9b) before anyone looked, because nothing on a pull
request compiled for the real target.

The local gate did not catch it either, and could not. The suite's ILP32
gate compiled every translation unit the recipe hands the compiler with host
`clang -m32` — the **i386** ABI. i386 aligns `double` to 4 inside a struct;
wasm32 aligns it to 8. The Value union was 36 bytes under `-m32` and 40 under
emcc, so a layout `_Static_assert` held under the gate and failed the real
build. That approximation was deleted in #1274: the real build below runs on
every change it could have guarded, and an approximation of a required target
is a second, weaker answer to the same question.

What is true now:

- **pages.yml builds the playground on every pull request and every push to
  `main`, and nothing decides whether to.** There is no path filter and no
  "was the playground touched?" step. Round 1 of #1255 path-filtered the
  trigger (so the check could not be required); round 2 replaced that with a
  `scope` job reading `git diff --name-only`, which under git's default rename
  detection lists only a renamed file's NEW path — moving `src/trace.h` to
  `attic/trace.h` read as "untouched", skipped the build, and passed a recipe
  that no longer compiles. Two rounds, one class, and the build costs ~72 s
  against a ~45-minute CI run, so the decision is gone rather than patched:
  - `playground / build (real emcc, web/build.sh) + docs site` is the worker.
    It runs the **same** `bash web/build.sh` — one recipe, no second copy of
    the emcc flags — unconditionally, and it leaves a receipt (`built=true`)
    only after the build exited 0 and produced the wasm module and its loader.
    Linking is not running, so before the receipt it also executes the module:
    `tools/playground_smoke.cjs` runs programs for exact output (#2299), and
    `tests/test_playground_wasm_2301.sh` requires no `missing function:` abort
    stub in `eigs.js`, an `import` that errors instead of aborting, and a plain
    run that still works after an error or `exit of N` in the same module (#2301).
    `tests/test_playground_wasm_2310.cjs` checks that the source provider serves
    the embedded `lib/` ahead of local files, including nested imports.
    `web/build.sh` takes its C sources from the Makefile (`print-EMBED_SOURCES`)
    and links with `-sERROR_ON_UNDEFINED_SYMBOLS=1`; a hand-written list there
    had lost `src/eigs_embed.c`, and the `=0` flag let that link green.
    The [wasm32 conversion check](../design/float-int-targets.md) replays
    the recorded emcc inputs. Every input must produce a JSON AST, and
    every detected float-to-integer conversion in the runtime must belong
    to a checked helper. A small emcc build tests the check on each run.
    After staging the playground, `tools/docs_version.py` stamps every built
    HTML page with the source commit and latest published release's tagged
    documentation, then checks every page before the success receipt. It also
    generates the README's `release-docs.html` destination. Checkout includes
    tags and history; GitHub's latest-release API supplies `DOCS_RELEASE_TAG`.
    Successful completion of the `Release` workflow rebuilds `main` so the
    release link updates without a source edit. This uses `workflow_run` because
    releases created with `GITHUB_TOKEN` do not trigger a `release` workflow.
    Standalone `web/build.sh` uses the nearest stable release tag
    from `git describe` unless `DOCS_RELEASE_TAG` is supplied; fetch tags first.
  - **`playground (real emcc wasm32 build)`** is the aggregator (`if:
    (!cancelled())`, the shape of ci.yml's aggregators, see **The PR-lane job set,
    and which are aggregators** below). It succeeds only when the worker
    succeeded AND left the receipt. With no scope left to combine it still
    earns its place: a skipped job reads as passing to a required-check rule
    and a cancelled one leaves nothing, and the aggregator makes both a
    failure; it also keeps the requirable NAME independent of the worker's.
    It reports on **every** PR, so it can be required.

  Configure Pages, the artifact upload and the `deploy` job are gated to
  non-PR events, so deploy still happens only from `main`. A PR gets its own
  concurrency group, so a PR push can never cancel a `main` deploy. Measured
  on `main`, the build job is about 72 s with the emsdk cache warm, and every
  PR pays it.

**The required check is `playground (real emcc wasm32 build)`** — the
aggregator, never the worker alone (a skipped worker reads as passing). It is
listed in `.github/required-checks.txt`, so a red wasm build blocks the merge.

## The doc gates — where they run, and why they are cheap

These live checks run on the Linux legs of the PR lane. Changes to their
inputs also select their separate checker calibrations.

| Section | Tool | What it refuses |
|---|---|---|
| **[89]** | `tests/test_doc_examples.py` | an eigenscript fence that is not executed. Opt-OUT: paired with an `output` block (byte-compared), tagged `eigenscript fragment k=v ...` (free names declared in the tag, resolved STATICALLY through `--lint` E003 so a name hiding in a dead branch still counts, then run and required to finish clean), or tagged `eigenscript nocheck <reason>`. Anything else is red. It also refuses a **value stated in a comment** inside an executed example — that is a claim wearing a checked example's clothes. Per-file populations are pinned and cross-checked against an independent line scan. |
| **[99za]** | `tools/docs_claims_check.sh` | dangling repo paths and Markdown links, unknown `eigenscript --flag` references, missing `make` targets, unresolved backticked calls written with `of`, missing stdlib guide headings, and executable fences without enrolment. Paths come from `git ls-files` or Makefile products; flags from the real `--help`; names from `--api` and compiler vocabulary. Each reference class has a nonempty population and per-document floors in `tools/docs_claims_populations.txt`; fence enrolment has declared rows. Derived counts belong in commands, not prose. |
| **[99zb]** | `tools/portability_parse_check.sh` | a tracked `*.sh` that the OLDEST bash on the machine cannot parse — **or a shell gate it cannot RUN**. macOS ships **bash 3.2 (2007)**, and three CI rounds were spent guessing at what it rejects — twice wrongly. **Test with bash 3.2 where available; the macOS CI lane runs it regardless.** Set `PORTABILITY_BASH` to an available bash 3.2 interpreter and run `bash tools/portability_parse_check.sh` for both parsing and gate execution. Parsing was never enough: bash 3.2 scans `<( … )` for its closing paren **without honouring comments**, so an apostrophe in a comment inside one opens a quote that never closes — at RUNTIME, which `bash -n` calls clean. That kept the macOS lane red for four rounds. The audit also executes the live gates listed in its `RUN_TARGETS` table under the old bash and requires rc 0, with the run count pinned. The live audit stays in the suite; its caller classification has a separate `[99zb0]` self-test. When no old bash is present the check **announces the skip and prints both counts** AND names every candidate it looked at, so it can never read as a completed audit — and `[99zb]` tallies it as a **section SKIP** (the RESULTS line's `N skipped`), never a pass (#1326), and `make precheck` records that row as SKIP too. **The suite and precheck are equal authorities here:** both source `tools/portability_verdict.sh`, which refuses missing or conflicting verdicts, a completed receipt without a valid old-shell identity, and a Darwin skip (#1355). Other precheck rows cannot be turned into whole-gate skips by a sub-check's `name: SKIPPED` line; only a row with an explicit classifier owns that convention. The Linux CI lanes carry no `bash32`, so they are expected to read SKIP there; on macOS, whose `/bin/bash` is 3.2, a skip is a FAIL, because that lane is always provisioned. The file count, the gate count and the oracle are printed by the check itself (`portability: OK: files=… checked=… parse-failures=0; gates-run=…/… run-failures=0 (oracle …)`) rather than typed here, because a number typed into a page about a count that moves is a number that rots. **The system shell is a candidate when it IS old** (round-5 blind critic, Fable): until then the candidate list was `$PORTABILITY_BASH` and the two `bash32` oracle paths and nothing else, so on the one platform this audit exists for — the macOS runner, whose default `/bin/bash` IS GNU bash 3.2.57 — it found no old bash and skipped with "NO OLD BASH ON THIS MACHINE". That reason was false; the list simply never tried `/bin/bash`. `/bin/bash` and `/usr/bin/bash` are now candidates **when their own `BASH_VERSINFO[0]` is ≤ 3**, so the macOS lane runs the real audit and a Linux runner's bash 5 is never mistaken for an oracle. **Round 6: EVERY candidate is asked its own version, including the declared ones** — `$PORTABILITY_BASH` and the two `bash32` paths were trusted BY NAME, and a file called `bash32` is not bash 3.2 (a symlink to the system shell, or a rebuild that picked up a modern source), so the gate could print a truthful `oracle=… version 5.x` receipt for an audit that models nothing; a name is a hint, `BASH_VERSINFO[0]` is the fact. The skip line names every candidate it looked at AND every one it rejected by version, and those lines now reach the CI log. **The CALLER pins the identity too, and it keys on the FACT rather than the banner**: the gate prints `portability-parse: oracle-major=N` from the SELECTED candidate's own `BASH_VERSINFO[0]`, and the shared classifier parses THAT line while holding its own `≤ 3` literal. Round 6 read the major version out of the GNU version banner instead, so a real bash 3.2 behind a wrapper whose banner says `Custom Bash 3.2.0` yielded no number at all and was failed BY NAME (round-6 blind critic, Fable) — a banner is prose, a version is a fact. A gutted selection is still red by name (`portability gate measured under bash 5, not bash <= 3`) rather than passing on rc 0 and a verdict prefix. |

The reference checker reads source paths from `git ls-files`, build products
from `make -p`, CLI flags from `eigenscript --help`, and call names from
`eigenscript --api`. Its calibration plants one fault per class and checks
an honest control. The live check stays in the suite; calibration runs when
its inputs change or in nightly checks.

**The doc set [99za] walks** is named in `tools/docs_claims_check.sh`:
README.md, docs/llms.txt, CLAUDE.md, docs/internals/ARCHITECTURE.md,
docs/reference/BUILTINS.md, docs/reference/CONCURRENCY.md, ROADMAP.md, docs/internals/INSTRUMENTS.md and this
page. This page and docs/internals/INSTRUMENTS.md document flags for other tools, so
the checker exempts both from FLAGS. PATHS also checks docs/reference/SPEC.md and
docs/guide/COMPARISON.md. The checker flags unprotected Liquid syntax in docs pages
because Jekyll expands it even inside Markdown code spans.
The gate uses `tests/test_doc_examples.py --count` to find executable fences
and checks that each document with one has a POPULATION row.
Direct example-runner calls require file arguments; the suite supplies its
declared POPULATION list.

The doc parser gate retains its calibration, and the reference checker has
a planted-fault calibration in the self-test table. Their live checks stay in
the suite; calibrations run when inputs change or in nightly checks.

To add a document to [89]: add it to `DOC_FILES_ARG` in the runner AND a row to
`POPULATION` in `tests/test_doc_examples.py`, and bump `DOC_POPULATIONS`. The
checker refuses a document that carries fences and has no pinned row, and the
suite refuses a run that covered fewer rows than are pinned — a file quietly
dropped from either list is a failure at both ends.

## Issue labels

**Every open issue carries an `area:` label and a kind.** The scheme is
`area:<subsystem>` (runtime-vm, jit, concurrency, observer, memory,
trace-tape, packages, http, gfx, embed, docs, ci, gates, lint-tooling,
consumer, aot, stdlib) plus a KIND (`kind:silent-wrong`, `kind:gate-defect`,
`kind:docs-drift`, `kind:flake`, `kind:tracking`, `kind:decision`, or the stock
`bug`/`enhancement`); `found-by:*` and `blocks-release` are optional.

`.github/workflows/issue-triage.yml` keeps it that way, reading GitHub's own
issue list with `gh` and `jq`:
- **`triage`**, on an issue opened or reopened, adds `needs-triage` when it
  has no `area:` label, and comments with the scheme.
- **`audit`** runs daily and on `workflow_dispatch`. It prints
  `examined=N missing=M` and fails when any open issue lacks either label, or
  when it listed no issues at all.

This is housekeeping, so it never runs in the test suite or on a pull request.
While it was a suite section, one unrelated unlabelled issue turned every PR
red and ejected queued merges (#1279, #1168).

**ROADMAP.md does not mirror the milestones.** The milestone set, with each
milestone's bar, lives on GitHub; ROADMAP.md links it and holds only
uncommitted ideas, vetoes and shipped history. Nothing is copied, so there is
nothing to check for drift (#1275).

`tools/workflow_yaml_check.sh` loads every file under `.github/workflows/`
with PyYAML and requires a top-level `jobs:` mapping. An unloadable file is
red by name. A missing PyYAML, or zero files, is red — a skip is not a pass.
A load does not prove GitHub's workflow schema accepts the file. Linux legs
get `python3-yaml` from `.devcontainer/Dockerfile`; each macOS suite installs
PyYAML and fails the job if the import fails, so the load runs there too.
The suite runs the live `tools/workflow_yaml_check.sh` as `[99zd]`.

## Main lane (the merge queue) — the full matrix

Every Linux variant runs its complete suite, including `linux / clang`.
The required release check exercises the nightly failure paths on Ubuntu.
Native capacity is shared across queue entries, so the queue allocates no
macOS runners. [99i] is now cheap enough
to run in each suite, as well as in its required CI job.

This is the real exit gate, and it runs **in the merge queue** (`merge_group`)
on the commit that will land, before it lands — see **Platform tiers** below.
#1138 and #1158 both carried lanes only CI could run. Contributors never wait
on it and never rebase to satisfy it; the queue does both.

### Landing a PR: adding it to the merge queue

A PR enters the queue through GitHub's asynchronous merge API (REST), with
`sha` pinned to the head that was reviewed, so a push after review cannot ride
in unreviewed:

```sh
gh api -X PUT repos/InauguralSystems/EigenScript/pulls/<n>/merge-async \
  -H "X-GitHub-Api-Version: 2026-03-10" \
  -f sha=<reviewed head sha> -f merge_action=merge_queue -F bypass_rules=false
gh api repos/InauguralSystems/EigenScript/pulls/<n>/merge-async/<uuid from the reply> \
  -H "X-GitHub-Api-Version: 2026-03-10"        # repeat until status is "enqueued"
```

From a cloud session the two usual ways fail: `gh pr merge` needs GitHub's
GraphQL API, which cloud sessions cannot reach, and the auto-merge route
answers `422 Auto merge is not allowed for this repository` (#2581).

**Never send `merge_action=direct_merge` or `bypass_rules=true`.** Either one
puts the PR on `main` without the main lane, and the push run's "verify queue
run and promote ci-main" job reports the bypass only after `main` has moved.
The main ruleset grants `bypass_mode: always` to organization admins and to the
admin repository role, and the account the agents act as holds it
(`gh api repos/InauguralSystems/EigenScript/rulesets/17713865 --jq
.current_user_can_bypass` prints `always`). Whether that grant stays is the
repository owner's decision (#2581). While it stands, only the owner uses it,
by hand, when the queue itself cannot run (a required check broken for every
PR), and says so on the PR; an agent never does.

### The main lane on demand (`workflow_dispatch`)

A long-lived branch, such as an integration branch that lives through many
review rounds, can run the full main lane before it enters the queue (#1787):

    gh workflow run ci.yml --ref <branch>
    gh run list --workflow ci.yml --event workflow_dispatch --branch <branch>
    gh run list --workflow ci.yml --commit <sha>

For a RED/GREEN proof that needs only one expensive lane, select it explicitly:

    gh workflow run ci.yml --ref <branch> -f lanes=asan

The choices are `asan`, `tsan`, `fuzz`, `linux`, and `all`. `all` is the
default and preserves the full run above. A focused dispatch runs its selected
workers plus their scope, image, and required aggregator dependencies; all
macOS jobs are reserved for `all`. Unknown choices are rejected by the
dispatch API and the workflow validates the value again before doing work.

- **What runs.** A dispatch with the default `lanes=all` runs every heavy worker, including
  the ASan shards, both TSan variants, the native arm64 macOS suite, valgrind, the
  bench gate, the extension suites and the db lane. A focused lane runs only
  the population declared for that choice; `fuzz` uses the server/extensions
  worker containing the curated ASan fuzz smoke.
  - The fuzz smoke runs every target once over its seeds, each built with the
    gcc stdin driver: the program target pooled (`make fuzz`) and pool-off
    (`make fuzz-pool-off`), and the pool-off json, tape, embed and http
    targets (`make fuzz-targets`, seeds in `fuzz/corpus_<name>/`). Each
    target's leak and UBSan plants must fail. `fuzz/run_fuzz.sh --target`
    names the target; the libFuzzer builds for long runs are
    `make fuzz-libfuzzer-pool-off` and `make fuzz-libfuzzer-targets`.
  - The [bench gate](#benchmark-references) uses the branch's merge-base
    with `main` for the candidate-base comparison on undeclared rows.
  - The changed-gate self-tests select what the branch changes against `main`.
- **When.** Dispatch on an integration branch before it is queued, and again
  after a rebase that pulls in a lot. The queue still runs all tier 1 checks on the
  candidate commit, so a dispatch is never a substitute for it.
- **Which `ci.yml` runs.** The dispatched ref's own copy, with its own
  `tools/ci_tier_check.sh`. What follows holds for `main`'s text. A branch that
  edits `ci.yml` can change it, exactly as its pull-request run already could,
  since a pull request also runs the branch's own workflow file.
- **What it writes.** A dispatch reads the committed dev image by digest and
  keeps test artifacts in the run. The only job in `ci.yml` with package
  write permission runs on a push to `main`. It verifies that the queue
  passed on the exact SHA and promotes the digest recorded by that run to
  `ci-main`, provided the SHA is still the tip of `main`.

  A dispatch on `main` also adds runs to `main`'s commit, but the README badge
  reads only push runs (`badge.svg?branch=main&event=push`).
- **Concurrency.** There is one run per concurrency group.
  - A dispatch's group is `ci-dispatch-<ref>`, separate from push,
    pull-request and merge-queue runs, `main`'s included. GitHub compares group
    names case-insensitively, so refs that differ only in case share one.
  - The group never cancels a running dispatch. A newer dispatch on the same
    ref waits, and a third replaces the waiting one before it starts any job.
  - A later push to the branch does not stop a dispatch either. To drop an
    outdated one, run `gh run cancel <run-id>` and dispatch again. The cancel
    stops every job. The `[always]` rule checks job and step conditions in
    `ci.yml` and the local composite actions its jobs reach (#2713, #2772).
    Each condition that names a status function has `!cancelled()` or
    `success()` as a top-level `&&` operand. GitHub supplies an implicit
    `success() &&` for conditions that name none.
- **Where the results show.** In the dispatch run itself: `gh run view
  <run-id>`, or `gh run list --commit <sha>`. GitHub's status rollup for a
  commit, which pull requests and the queue read, leaves out `workflow_dispatch`
  suites. (Measured: a commit that carries only a dispatch's 49 check runs has
  no rollup at all.) So a dispatch neither appears among a pull request's
  checks nor gates it.

GitHub reads the trigger from the dispatched ref's own copy of `ci.yml`. A
branch whose copy predates the trigger is refused with HTTP 422, "Workflow
does not have 'workflow_dispatch' trigger" (measured on a stale branch). So
rebase or merge `main` into a long-lived branch before its first dispatch.

### Benchmark references

To measure a change before opening a PR, push a scratch branch to the
repository and run `gh workflow run ci.yml --ref <branch> -f lanes=linux`.
In the `bench` job, **Build this commit** prints the compiler selected by
`build.sh` (`CC` defaults to `gcc`), glibc and Valgrind versions before the
build. All three builds use the [pinned dev image](#the-shared-dev-image).
The Ubuntu runner hosts the container. Its system compiler has no part in
the build.

Local instruction counts can miss a regression. In [#2719](https://github.com/InauguralSystems/EigenScript/issues/2719),
the former hosted GCC 15 build changed register allocation in `vm_run_ex`
after an edit outside that function. Local GCC 13 and 14 builds missed the
effect. Use the hosted job to check the candidate under the pinned toolchain.

`bench/check_regression.sh --vs` compares every row with the named
pre-number-model runtime. Its commit must be the first parent of the
earliest addition of `tests/phase2/cost_expect.txt` on the first-parent
history of `origin/main`. Declared rows use their `max_ci` bounds.
Undeclared rows must also pass against the candidate base, which is the
merge-base on dispatch and `merge_group.base_sha` in the queue.

## The shared dev image

CI container jobs and Codespaces use the GHCR image in
`.devcontainer/image.yml`. The reference includes its SHA-256 registry
digest. On pull requests (including forks), merge groups and dispatches that
need the image, the required `build dev/ci image` job reads the pin and pulls
the image. It compares the installed packages reported by `dpkg-query -W`
with `tools/dev_image_packages.txt`. A difference fails the job before its
consumers start. The check verifies the source hashes in
`tools/dev_image_inputs.json` for the devcontainer tree (excluding the pin)
and both installer scripts copied by the Dockerfile.

The queue image job maps `deb.debian.org` to dedicated IPv4 and IPv6 addresses,
installs unreachable routes for both, and checks that HTTP and HTTPS connections
fail before it pulls the image from GHCR. Its log
records the blocked mirror, the digest used and the package comparison. The
job requires registry access and does no package installation.

`.github/workflows/refresh-dev-image.yml` refreshes the image weekly and can
also be dispatched manually. The refresh resolves the Debian base digest,
builds and publishes the candidate image, and proposes the base change, new
image pin, package manifest and input hashes together in a pull request.
That PR runs the observer floor in the proposed image. Its queue candidate
also runs the instruction-count gate.

To refresh the lock for an edit to `tools/install_release_test_dependencies.sh`,
dispatch the refresh on `main` with `installer_commit` set to the full SHA
of the reviewed PR head. The workflow requires an open same-repository PR
targeting `main`, copies that install script into the trusted build recipe,
and publishes the image. Download the `installer-lock-<sha>` artifact into
the PR checkout, commit its files, and run
`python3 tools/dev_image_lock.py check --base origin/main`.

## Nightly (`.github/workflows/nightly.yml`)

- `macos-latest` builds with Apple Clang and runs the full suite, compiler
  guard, shell portability controls, LSP build and gfx sanitizer controls.
  A full CI dispatch also runs the native suite.
- Both macOS release dry runs and the Linux release dry run use the release
  action. Release inputs also select the Linux dry run on PRs and in the queue.
  A full dispatch exercises all three platforms. The required release check
  runs `tools/nightly_macos_check.py` on Ubuntu to test failure reporting.
- `macos-15-intel`, the full suite — the 35-minute job that used to set the PR
  wall clock. The job also runs sections `[42a]` and `[131]` through the section
  planner under macOS Bash 3.2 and checks the unchecked-status controls on
  both the sourced and planned paths.
- **valgrind over the whole runnable corpus**, not the fixed smoke spread
  (`tests/valgrind_smoke.sh --full`). This is the ONLY lane that runs the full
  corpus: both the PR lane and `main` run the smoke spread. The spread's size
  is not written down anywhere — `valgrind_smoke.sh` prints `programs=<n>` from
  `${#PROGS[@]}`, because the last three documents that hard-coded it said 28
  when the list held 27. A failed run uploads the full output of every failing
  or timed-out program in the `valgrind-full-logs` artifact. For local runs,
  the harness prints the log directory. Set `EIGS_VALGRIND_LOG_DIR` to choose it.
- All gate self-tests, including unchanged rows. The `nightly / read dev image`
  job reads the pinned image and the shard list from `tools/selftests.sh --shards-json`.
  Every worker runs `--all --shard NAME` in that image. For #2747 measure wall
  time from the image job's start through the last worker's finish. Keep each
  worker's summary and require all workers to succeed.
- On the default branch, a failure opens or reopens one tracking issue, and
  later runs post their verdicts there. A dispatch on another branch or a tag
  prints its lane results in the run log and leaves the tracking issue alone.

## Observer oracle (#1764, #1778)

- `observer oracle (floor)` is a required `ci.yml` check, gated like the
  differentials on `scope`'s `code` output. It runs on every pull request
  that changes code and on every merge-queue candidate. It is not redundantly
  rerun by the short push attestation. A docs-only pull request skips it, and the skip counts as a pass
  once `scope` and the dev image finish.
- The job runs `tools/observer_oracle/ci_lane.sh`. The lane builds the
  v0.46.0 anchor with `make observer-anchor`, which runs
  `tools/observer_oracle/build_anchor.sh` under `env -i`. Nothing in the job's
  environment, the compiler guard included, reaches the tag's build, and a
  failed anchor build prints the tail of its log.
- The lane then builds the candidate under the guard and calls `score.py`
  with the committed floor directly. Exit 1 is a lost or split verdict (the
  gate working); exit 2 is a harness error. Every floor verdict must have been
  compared.
- The anchor and candidate use the compiler and libc in the committed dev
  image. The image refresh PR exercises the new toolchain against the
  committed floor. See [The shared dev image](#the-shared-dev-image).
- The seal workflow (`observer-seal.yml`, #2404) draws round 6648927 with
  the next instrument. Its four jobs use the system Python on Ubuntu 24.04
  x86-64, the same with FMA/AVX2/AVX512F disabled in glibc, 24.04 arm64 and
  22.04 x86-64. The comparison job requires all four SHA-256 digests of
  `corpus.json` to agree. Run a leg locally with
  `python3 -I tools/observer_oracle/verify_seal.py "$(mktemp -d)"`.
  It uses the stored [public beacon](https://api.drand.sh/public/6648927)
  and the same signature-hash check as a live draw.
- The reveal workflow (`observer-reveal.yml`, #2330) does not run in the image.
  It runs directly on the `ubuntu-24.04` runner. Every arm
  and the anchor are built in that one job by their recipes, with the runner's
  compiler, and `raw.json` records each binary's toolchain. Rule 6 re-measures
  the floor on the anchor built there: a toolchain that moves a floor verdict
  ends the run `REFUSED` before the beacon is read. On a pull request that
  touches `tools/observer_oracle/` the same job runs the driver's selftest and
  then calibration and H-cal dry, at the registered 10,000 resamples, and
  accepts only the two diagnostic gaps of RULING R30R-4.
- The proof that the floor can still fail is a gate self-test, not part of
  the check (`docs/explanation/PRINCIPLES.md` §5). The `tools/selftests.d/` row
  `tools/observer_oracle/plants.py --selftest` runs when
  `tools/observer_oracle/` changes, and nightly with every other row. It
  reverses one floor reading per predicate, class and label direction
  through the wrapper observer, and requires the floor check to report
  exactly those readings' verdicts as lost.

## Section planner and skip accounting

`tools/section_plan.sh` splits the runner into complete top-level chunks and
verifies that the preamble, chunks, and epilogue reconstruct it byte for byte.
It assigns every chunk to one sanitizer shard by measured weights from
`tests/section_weights.txt`. The coverage check requires a nonvacuous chunk
floor, a complete union, disjoint assignments, and a nonempty set
of chunks for every shard. The shard count is checked against the CI matrix
and every `/N` literal.

The same tool audits the runner's `SKIP` emitters and `section_skip` calls.
Their scans have nonvacuous floors; each emitter has a reviewed reason
or is routed through the helper that counts it in `RESULTS`.

For child scripts, `bash tools/child_exit_check.sh` lists the call sites that
refer to `SKIP:` and checks them against `tests/child_skips.txt`. Each entry
names a child, its policy and the reason. A `route` entry permits a skip-only
run. The calling section must use `section_skip` and its skipped count must
advance before the section closes. A `partial` entry permits a sub-check skip
only alongside a real check. Entries marked `reject` document required checks
or fixture text and grant no permission to skip. The scan covers literal
Bash child paths and marker text, including the Python producer behind the HTTP
readiness wrapper. The runner also checks actual output from `test_*.sh` on
successful exit, including markers assembled dynamically.

### Capturing the binary's output

The capture check in `tools/child_exit_check.sh` applies to
`tests/run_all_tests.sh`, `tests/sections/*.sh` and `tests/golden_lib.sh`
(#2322, #2790). Save the status immediately, then filter the text.

```bash
output=$(timeout 30 ./eigenscript "$program" 2>&1)
rc=$?
```

Check both the status and the output. Call `rc_ok` or `rc_expect` in the
section's shell so a tolerated leak reaches the suite tally. The lint follows
the command operand of known launchers, including nested wrappers and
literal `bash -c` programs (#2789). See the list in the checker before
introducing a new launcher. A binary path passed as data to another program
doesn't count as an invocation.

Standalone harnesses under `tests/` decide their own expected exits. For
example, a harness can branch directly on a command's status with `if`.
The immediate assignment rule would reject that valid check. The suite
still verifies the harness's exit and reported checks. It cannot recover
a status the harness discarded internally.

### Inspecting the section plan

```bash
bash tools/section_plan.sh --chunks
bash tools/section_plan.sh --shards 3 --check
bash tools/section_plan.sh --shards 6 --check
bash tools/section_plan.sh --shard-owner 6 --section '[88]'
bash tools/section_plan.sh --skip-audit
bash tools/section_plan.sh --selftest
EIGS_SUITE_SHARD=2/3 bash tests/run_all_tests.sh
```

A shard forces section timing on. The planner marks selected chunks with a
complete, top-level section-header echo (`bearing=N`) and rejects wrapped or
conditional-only headers. Its wrapper prints a boundary sentinel before every
chunk; the outer runner requires each sentinel exactly once in order and at
least one stdout header within every header-bearing chunk. Sentinels are visible
in shard logs.
A zero-assertion suite also fails.

### Consumer acceptance wave

`CA_ECO=... bash tools/consumer_acceptance.sh plan` scans pinned sibling
checkouts. It reads the Dockerfile's `ARG EIGS_REF` first. The fallback reads
a literal `--branch` or `-b` from a `git clone` of the EigenScript GitHub HTTPS
URL in a workflow run step. It uses the first matching command in `ci.yml`,
`tests.yml`, `test.yml`, then the other YAML workflows in filename order.
A declared checkout without a readable pin is reported as `pin-not-read`.
`plan --cmd <consumer>` prints that consumer's complete acceptance
command, taken from its CI workflow `runCmd` or the explicitly declared commands.
The scanned inventory must cover the recorded inventory floor, and every
consumer needs a command. The commands returned by `plan` are compared
byte for byte with the pre-change oracle when this gate changes.

Every inventory member needs a checkout at `$CA_ECO/<name>` before a release
wave (for example, `gh repo clone InauguralSystems/EigenLua
"$CA_ECO/EigenLua"`), and its selected commit in `CA_SOURCE_REFS` as described
below. EigenLua is public (#2602). DeslanStudio is private: a clone needs
credentials that can read it, and fails without them, so no checkout is made.
Nothing is skipped: a missing checkout of any
inventory member is an inventory gap (`declared consumer absent`) and makes
both `plan` and `run` fail. As for any consumer, a `runCmd` extracted from its
CI workflow is its command. EigenLua has no declared command: its CI yields
one, and a checkout whose CI yields none is `UNRUNNABLE`.

Before `plan` or `run`, real consumer checkouts require an explicit local
source-selection manifest. Set `CA_SOURCE_REFS` to a file containing one
`consumer=commit-ish` line per consumer (for example,
`DMG=refs/remotes/origin/main` or `DMG=topic-name`). The helper resolves each
selection to a full commit, requires the checkout's `HEAD` to match, and records
that commit plus the checkout dirty state next to its runtime pin. It only reads
already-present refs: it never fetches, checks out, resets, or otherwise changes
a consumer tree. Consequently a local remote-tracking ref is an explicitly
selected local snapshot, not a claim about the current remote default branch.

The helper's `run` command accepts a release binary and optional server profiles:

```bash
bash tools/consumer_acceptance.sh run ./src/eigenscript \
  --server ./src/eigenscript-server --server-db ./src/eigenscript-server-db
```

The hosted release includes graphics. The acceptance harness can still route
older graphics calls through release after probing its binding, or use an
explicit `--gfx binary`. Supply server and server-db independently. Records
identify each supplied profile and its hash.

A completed `CA_RECORD` is also a named inventory-floor witness: consumers in
an older, larger inventory remain required on later runs, and a refusal carries
their names forward. If inventory is deliberately retired, the operator must
make that exceptional action explicit with `--reset-floor 'reason'`. This
ignores only the target record's previous floor (not other completed records)
and writes the reason as `floor_reset_reason=` in the replacement record.

Each acceptance command runs in its consumer checkout.
A tree argument selects `src/eigenscript`; a binary symlink is
resolved before walking to its candidate tree. When a source tree is found,
its `src/eigenscript` or `build/release/eigenscript` must match the resolved
binary by inode or SHA256. A standalone binary gets a minimal overlay;
`CA_TREE=<dir>` explicitly overrides the tree check and is recorded.
The base and supplied variant binaries are hashed before the rows start. A
shim directory is first on the inherited
`PATH`; its `eigenscript`, `eigenscript-gfx`,
`eigenscript-server` and `eigenscript-server-db` entries
execute the original resolved binary paths and log calls, preserving
executable-relative standard-library loading. Each supplied binary is hashed
again after every row; a changed hash makes that row `FAIL` with
`candidate-mutated:<name>`. An unsupported runtime variant is
`UNRUNNABLE` by name. `EIGS_DIR` and `EIGENSCRIPT_DIR` point to a private
copy of the candidate tree's `src/`, `lib/` and top-level regular files;
`build/` is not linked in. Its extensionless runtime executable slots use
the same counting shims, while `.c` and `.h` source files remain intact.
Consumer writes and builds there do not alter the candidate tree. Named
external tools and the gfx capability are probed before affected rows;
missing prerequisites yield `UNRUNNABLE|prereq=<name>`. The harness no longer
builds a PATH farm or changes `HOME`.

Every row records its verdict, exit code, elapsed seconds and candidate call
counts. A command that exits zero without a candidate call fails. A timeout
is `HANG` with rc 124 or 137. A leading `skip` status counts in
`consumer_skips`. An unresolved skip fails the row. Replay the retained
log with `bash tools/consumer_acceptance.sh --check-skips <consumer> <log>`.
The output gives the raw count and a failure reason separated by `|`.

DMG's CI omits the aggregate CPU instruction ROM while running eleven
individual ROMs and four timing ROMs. If that is the only skip and the
unchanged CI command passes all 15, the harness follows the
[DMG instructions](https://github.com/InauguralSystems/DMG/blob/980ac621634a3a56a5c9cc5c37477f8a187cbdb8/tests/blargg_ci_skip.txt)
and runs the CPU instruction suite in aggregate mode in the same checkout. The extra run shares the row's
`CA_TIMEOUT` budget and has its own 3,600-second cap. On slow hosts allow
time for both commands. The harness checks one successful candidate call
with the aggregate ROM and 260,000,000-cycle budget, plus the suite's
status, cycle count and memory bound. A passing row retains
`consumer_skips=1` and adds `covered_skip=cpu:cpu_instrs`. Both commands'
output and the harness's `CA-DMG` lines must stay together for replay.
A standalone aggregate log cannot cover a skip from another run.

The floor is read from completed records,
including the target record, before that target is marked `INCOMPLETE`.
Traps are then installed before the first candidate hash, tree inspection,
git metadata, scratch and shim setup;
a signal leaves `VERDICT: INCOMPLETE` as the final line. A complete record
is published by atomic replacement and passes only
when `examined == inventory > 0`, all required consumers are present, and
every row passes. Without `CA_RECORD`, the record survives under
`reports/consumer_acceptance/<UTC date>-candidate.record`; the candidate
tree's short git SHA is recorded in `candidate_git_sha=` when available.
The existing
2026-09-20 wave record remains readable with the same `row|` columns and
header/footer format. `--self-test` plants faults once when the harness
changes; it is not a permanent check of every internal branch.

## Golden section transcripts (#1298)

A converted section keeps the expected output of the commands it tests as
data in `tests/golden/<key>.stdout` and `tests/golden/<key>.stderr`, not as
`grep`/`check` assertions over that output. The key is the section label
(`[1/15]` is `1_15`). The section still asserts each command's exit status;
its golden rows are one counted row per stream, and a mismatch prints
`diff -u golden actual` with both paths and keeps the actual files. The
helpers and their rules are in `tests/golden_lib.sh`:

```bash
echo "[1/15] Title"
golden_begin
./eigenscript ../tests/x.eigs > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; X_RC=$?
golden_add "x.eigs"
check "x.eigs exit status" "$(rc_ok "$X_RC" "$GOLDEN_STEP_TEXT" && echo ok)" "ok"
golden_end
```

Normalization has two rules and nothing else is rewritten: `SECTION_TIME`
lines and plan chunk sentinels are omitted, and a temporary directory the
section registered with `golden_temp_root` is written as `<tmp>`. PASS, FAIL
and SKIP text in a command's own output is kept. A section whose output
differs between the hosted variants uses `golden_begin --by-variant`, which
keys its files `<key>.release` or `<key>.server`.
Graphics transcripts use `.gfx10` when a renderer opens and `.gfx11` when
an audio device opens as well. A libSDL2 load failure reported on stderr
uses `.gfx-nosdl`. If libSDL2 loads but the renderer fails (bits `00` or
`01`), the diagnostic can vary by host. The section reports the reason and
`--bless` refuses the transcript. Section `[133]` shares its graphics
goldens across both builds. For an HTTP child's optional tools, `--bless`
accepts `.avail-<token>` only after `.release` or `.server`.
These select separate expectations; they do not
normalize away PASS/SKIP lines. `golden_skip` records unavailable evidence
without counting matching transcript streams as passing test coverage.
Evidence records no assertion, so `--bless` refuses it: when an evidence
file changes on purpose, the failure prints the `cp` of the kept actual file
that updates it.

A failed check is never expected output. A transcript line that starts with
`FAIL:` (after indentation), the suite's failed-check marker, is a counted
FAIL in either mode, so `--bless` writes no candidate for it and a golden file
that records one still fails. A converted child script must also exit nonzero
when any of its checks fails, because the section's row for that command is
its exit status. A command that declares its population with a `PLAN: N`
line is held to it by `child_plan_ok` (`tools/child_plan.sh`), as an
unconverted section's plan row is: a planned check that never ran is a
counted FAIL, and `--bless` writes no candidate for it.

The server HTTP group requires curl and python3. In the merge queue,
the server lanes compare the `44_47.server` pair and the ordinary Linux
pairs for [45], [45a] and [45b] (`curl1-timeout1-symlink1`, `cc1-linux1`
and `python1`). On every pull request, `gate-selftests-rows` runs
`tests/test_server_goldens.py` on Linux for the three remaining combinations
of timeout and symlink availability in [45], and for [45a] without cc.
It checks both streams and accounts for every `45*_47.server.avail-*`
file. A non-Linux server build has no [45a] expectation until a real host
supplies one.

The HTTP children send
variable timing and port measurements to `EIGS_HTTP_TELEMETRY_FILE`
when requested; the runner prints that evidence outside the transcript.
Their live threshold checks and stable PASS/FAIL/SKIP messages remain active.
The per-request RSS/heap gate [45c/47] keeps its live predicates and measured
output; it is gate machinery, excluded from transcript conversion.

A transcript must not compare less than the section ran, so each of these is
a counted FAIL in its section: a transcript `golden_begin` opened that
`golden_end` never closed (the section close checks it, and the epilogue
closes the last section); output left in the step files after the last
`golden_add`; an empty transcript with no steps; and a normalizer that exits
nonzero, even when what it wrote matches. `make test-changed` maps a changed `tests/golden/<key>.*` file to the
section whose label has that key.

When a change to a converted section's output is intended, rewrite its
golden files and review them as an ordinary diff:

```bash
bash tests/run_all_tests.sh --bless 1/15
git diff -- tests/golden/
```

`--bless` takes exactly one label, checked against
`tools/section_plan.sh --chunks` (an unknown, ambiguous or malformed label is
refused), and runs that section through the planner. It replaces only that
section's two files, by rename, and only when the run exited 0, the section
executed at least one assertion of its own, its transcript records no failed
check and no unmet plan, `src/eigenscript` is the binary the run started with,
and the run itself changed no file in `tests/golden/`.
Otherwise it refuses and writes nothing; if the second rename fails, the file
the first one replaced is put back. Runner entry clears inherited candidate
and variant variables; the bless driver passes its candidate request as
private arguments through the planner. Two `tools/selftests.d/` rows run the
real runner over planted sections to check these rules:
`tests/test_golden_transcript.sh --selftest` (normal mode and the runner's
argument; fast, so a runner change runs it) and
`tests/test_golden_bless.sh --selftest` (`--bless`).

## Parallel full suites

The GCC, server and live PostgreSQL workers each split the full
suite three ways. Each job builds its own variant in isolation. The server
parts also divide the ancillary work. Part 1 owns JIT and embedding, part 2
owns the amalgamation and display checks, and part 3 owns portability,
LSP, DAP and fuzzing. PostgreSQL part 2 runs the float-to-integer census
and integer narrowing check once for the shared checkout revision. The
two checks use the same compiler inputs on every part. The sanitizer matrix runs six parts because its
instrumented suite takes longer. All four matrices disable fail-fast and
feed their existing required aggregators.

The `[suite-shards]` check in `tools/ci_tier_check.sh` requires all three
parts, the same release weights for every part of both extension matrices
and one owner for each census command. The runner checks
that its planned chunks actually ran. The sanitizer aggregator additionally
checks receipts and the combined leak tally. Run the partition check for
both sizes when changing the planner or weights.

**`[137]` now runs once per CI run, in `linux / gcc` (#2320).** It never ran
the lane's own binary. `tests/test_asan_gfx.sh` compiles its own gcc ASan+UBSan
gfx binary, so the shards, the server, zlib and db suites and the clang leg
each compiled and judged the same thing linux / gcc does. Those lanes set
`EIGS_GFX137_DEFER` to an id on the reviewed allowlist
`tests/gfx137_defer_allowlist.txt`, and the runner prints a counted skip that
names the owner. An id not on the list is a FAIL. Each GCC part checks its plan line.
`tools/gfx137_once.sh receipt` derives the owner from the section planner
and requires the `GFX137: ran` receipt only in that part. The other parts
must have neither a run nor a deferral. The required `linux / gcc` check
requires success of the whole release matrix, including the independently
required `linux / clang` worker.
On a pull request the owner runs `[137]` only when the diff touches one of its
inputs (`tools/gfx137_once.sh scope`, the `scope` job's `gfx137` output),
which include the dev image's `.devcontainer/Dockerfile` and the compiler
guard `tools/cc-guard-bin/`. A change to any other hosted source is first
judged by `[137]` in the merge queue, where the owner runs it unscoped. A
missing verdict runs it. `[137b]` (`tests/test_gfx137_once_2320.sh`) reads this
workflow and fails on zero or two queue runners, a native lane that defers, or
a stale or unlisted id. macOS and the release dry-runs keep their own copies:
they use other toolchains.

**Real-renderer coverage has owners (#1609).** The dev image installs SDL2
(`tools/install_release_test_dependencies.sh linux`), but a section that
cannot open a window skips or prints a NOTE, so an image that lost SDL2 would
leave every lane green. The suite steps of `linux / gcc` (and its clang leg,
which runs the suite in the merge queue) and of the `asan + ubsan` shards set
`EIGS_REQUIRE_GFX_RENDERER=1`. There `[132]` must run its declared population
of real-pixel checks and `[133]`'s pixel proof must run in all three passes.
`[137]` runs once per CI run (above), so the switch reaches it only where it
runs: the gcc leg in every queue run and on a pull request that touches a
`[137]` input, and the shards only in an `asan`-only dispatch. There it must
report `SDL2 real renderer opened under ASan`; elsewhere it defers as before.
Each section FAILs instead, quoting gfx_open's own reason, when SDL cannot be
loaded or initialised. `[133]` is a golden transcript, so there the FAIL is one
row added beside the transcript's own rows: a matching `.gfx-nosdl`
transcript does not satisfy the switch. The release lane runs `[132]` and `[133]` under
`tests/gfx_headless.sh`: the SDL dummy video driver, no display, and the
address-space cap. The shards run them under ASan+LSan, and their summed leak
tally of zero covers those renders. Other lanes allow SDL to be absent.
Section `[133]` still fails if SDL loads and renderer initialization fails.
Each section prints its renderer evidence on its own line, apart
from its argument and fallback checks.
`tests/test_gfx_renderer_required_1609.sh --selftest` (a `tools/selftests.d/`
row) hides libSDL2 behind empty files on `LD_LIBRARY_PATH` and requires each
section to go red with the switch, green with SDL restored, and unchanged
without the switch. It also runs `[133]` with SDL loaded and its audio device
refused (`SDL_AUDIO_DEVICE_NAME` names a device the dummy driver lacks), which
no lane does, and fails unless its runs together compared every
`tests/golden/133.*` file. With an unavailable video driver, it checks that
the failure includes SDL's diagnostic and offers no bless command. That row
needs a Linux host whose SDL2 opens a dummy window. The PR and nightly
self-test workers use the same pinned dev image for SDL2. A missing
requirement stops CI before any row runs. Local `make precheck` reports the
unavailable row and names each missing requirement.

**A shard is a subset of the chunk list**, so "the shards cover the suite" is a
set identity rather than a belief:

```bash
tools/section_plan.sh --shards 6 --check     # union == full, pairwise disjoint
tools/section_plan.sh --shards 6 --shard 2   # that shard's plan line
EIGS_SUITE_SHARD=2/6 bash tests/run_all_tests.sh
```

The aggregator `asan + ubsan (full suite)` — a ruleset-required check (see
**Platform tiers**), and still that name — checks everything no shard can do for itself: it
requires every matrix leg green, re-runs `--shards 6 --check`, requires one
**receipt** per shard carrying that shard's `PLAN: shard=k/6 …` line, **sums the LeakSanitizer tallies and requires 0**,
and requires exactly one claimant for each job-level ASan extra. Splitting the job must not
split the gate.

The two sanitizer object jobs compile the HTTP+net and pool-off runtimes
once each. Each shard downloads its own run’s matching objects and
dependency files. Pool-off shards also restore the server objects because
the SIGPIPE contract links a separate HTTP host on whichever shard owns it.
The producer and shards use the same pinned image and checkout revision.
The producer schedules the VM first and disables GCC assignment tracking
for debug info. Source lines remain available for sanitizer reports, while
optimized locals can be harder to inspect in a debugger. Extraction time gives the
objects timestamps after checkout. Each shard compiles main, links its own
binary and creates the interpreter hard link through Make. The required
aggregator checks both the object builds and the shard results.

### The pool-off ASan jobs (#1678)

The two recycling pools (the NUM/INT freelist and call-env recycling) hand a
released object back out live, so a stale read after reuse is invisible to the
`asan-server` shards. Two more jobs feed the same aggregator:

- `asan-pool-off / shard k/6` builds `asan-pool-off` (both pools off) and runs
  the whole suite in six shards with `detect_leaks=1`. Each shard uploads an
  `asan-pool-off-shard-k` receipt; the aggregator requires six, each with its
  `PLAN: shard=k/6` line, and a summed leak tally of 0.
- `asan-pool-off-num` and `asan-pool-off-callenv` (one job each) build that
  arm and run the sections `[0fg] [0fgb] [87] [101]`:
  park poisoning of the pool still on, the stale read after reuse
  (`tests/sections/0fgb-pool-reuse-reads.sh` holds which build must report
  which read), and the two cycle-collection leak sections. The step fails if a
  section did not run, if `[0fg]` or `[0fgb]` skipped, or if either `[0fgb]`
  verdict is missing. An arm that loses its `EIGS_POOL_OFF_NUM` or `EIGS_POOL_OFF_CALLENV` define fails
  only its own job.

### The two ASan checks that are not suite sections

Each HTTP+net shard links `asan-server`. Two checks run outside the suite
and use that build. Their steps print the owning shard.

- `tools/gc_traversal_check.py --variant asan-server` runs on the lightest
  shard by predicted weight (`tools/section_plan.sh --shard-owner 6`).
- The LSP behaviour test runs on the shard that owns [88]
  (`tools/section_plan.sh --shard-owner 6 --section '[88]'`). Section [88]
  builds and tests the release `src/eigenlsp`. The separate sanitizer step
  sets `LSP_ASAN_VARIANT=asan-server` so `tests/test_lsp_asan.sh` can link
  the LSP and its arming test against the shard's existing runtime objects.
  `tests/test_lsp_asan_reuse_2277.sh` checks that the variants match.

Each shard's receipt records which extras it claimed, and the aggregator
requires **exactly one** claimant for each. A derived owner that nobody turns
out to be is the one failure hard-wiring could not have, so it is gated.

### The weights table

Balancing by section **count** would be useless: section costs span three
orders of magnitude. The runner prints a timing line for each section.

```
SECTION_TIME: [99u] 41.20
```

The default table `tests/section_weights.txt` uses sanitizer timings.
The server and PostgreSQL suite steps instead load
`tests/server_section_weights.txt`. Both use release builds that run
the HTTP memory gate in [45c/47]. Sanitizer builds skip that gate because
the allocator changes the memory readings.

**Measure section weights on the CI runner.** The first estimates came
from a 2-core Celeron N3350 (4 GB, ASUS X540NA). On CI, `[0a]` took about
35× as long (0.75 s locally, 26.12 s on CI). Sections `[126]` and `[88]`
also slowed down (0.97 → 28.61 s and 1.56 → 30.24 s). Other sections ran
faster, including `[124]` (94.87 → 13.30 s) and `[99o]` (21.79 → 2.41 s).
Three shards predicted to take 590 s each took 411, 249 and 196 s.
Use local timings for an initial split and CI timings for the weights table.

Refresh the default table from the sanitizer shard logs of a green run.

```bash
run=RUN_ID                           # a current HTTP+net shard run
head=HEAD_SHA
gh api repos/InauguralSystems/EigenScript/actions/runs/$run/jobs \
  --jq '.jobs[] | select(.name | startswith("asan + ubsan / shard ")) | .id' \
  | while read -r id; do
      gh api repos/InauguralSystems/EigenScript/actions/jobs/$id/logs
    done > /tmp/asan-shards.log
tools/section_plan.sh --print-weights /tmp/asan-shards.log \
    --run "$run" --head "$head" > tests/section_weights.txt
```

`--run` and `--head` put provenance into the file. Review the resulting table
and commit it with the new measurement; historical tables retain their
original run IDs.
Without provenance flags the header says "PROVENANCE NOT STATED".

`--print-weights` accepts the raw job log — it tolerates the ISO timestamp
prefix GitHub puts on every line, so there is no hand-stripping step to get
wrong — and sums duplicate labels, so concatenating all six HTTP+net shard logs is
the right input.

For the release table, use the three PostgreSQL jobs from one green run.
They cover both the HTTP memory gate and live database tests. Record the
run and head in the first comment and replace the timing rows together.

```bash
gh api "repos/InauguralSystems/EigenScript/actions/runs/$run/jobs?per_page=100" \
  --jq '.jobs[] | select(.name | startswith("db extension suite (postgres service) / ")) | .id' \
  | while read -r id; do
      gh api repos/InauguralSystems/EigenScript/actions/jobs/$id/logs
    done > /tmp/server-shards.log
tools/section_plan.sh --print-weights /tmp/server-shards.log | grep '^\[' > /tmp/server-weights.txt
```

After updating the table, check for a full disjoint union and zero unmeasured sections.

```bash
WEIGHTS_FILE=tests/server_section_weights.txt bash tools/section_plan.sh --shards 3 --check
```

The split is longest-processing-time greedy over (weight desc, chunk start asc)
— **deterministic**, so CI never depends on runner timing. A section missing
from the table takes a default weight and is **reported** (`unmeasured-sections=N`,
with the roster printed), so a new section cannot silently unbalance a shard.

## [99i]: one flags home and a compiler guard

`tools/werror_flags.txt` holds the warning-error flags and the GNU C17 pin (`-std=gnu17`). The Makefile
reads it into `WERROR_FLAGS` and puts it in `CFLAGS` and every variant flag
bundle, including those consumed by Python build checks. Recipes using a
bundle do not repeat it; direct recipes add it once. Shell scripts source
`tools/read_werror_flags.sh`, which refuses a missing, unreadable or empty
home before compiling. The suite runner resolves the home from `TESTS_DIR`,
including when a section plan executes a copy under `/tmp`.

`tools/werror_switch_check.sh` checks only static properties: the exact home,
no literal copies in tracked build files, and no absolute compiler path that
bypasses the guard. It uses Git's explicit safe-directory setting in CI.
The required `werror audit` job and suite section [99i] run this small check
directly; there is no cache.

CI prepends `tools/cc-guard-bin` to `PATH` for guarded builds. The linked
`gcc`, `cc`, `clang` and `emcc` wrappers inspect the actual argv of every C
compile, reject a missing warning flag or a final standard other than GNU C17, and then execute the first real compiler
later on `PATH`. Each job requires a nonzero `CC_GUARD_LOG` count. This
compiler boundary covers commands assembled by Make, shell, Python and suite
children without guessing their source syntax. `make lsp` generates both LSP
index headers and compiles `eigenlsp.c` with the shared flags.
Zig invokes its own compiler, so its recipes pass the flags explicitly.
Historical builds run outside the guard, including the formatter incumbent
and the phase 2 self-test tag. The bench job also supplies the shared
standard through `CC` for the queue base and named reference.
In `phase2.yml`, CI builds the v0.46.0 anchor and tag
profiles before installing the guard. It then guards all builds from the
current checkout, including the observation shim compiled by the builtin probes.

## Platform tiers — what blocks a merge, and what decides main's colour (#1264)

Main CI did not finish green from 2026-09-16 to 2026-09-22 although every
required check passed on every merge: one lane that no pull request had to pass
(`macos / macos-15-intel`, main lane only) hit its timeout on nearly every
push. The README badge is the status of the whole `ci.yml` workflow's latest
push run on `main` (`badge.svg?branch=main&event=push`), so **any** `ci.yml`
job that can fail there colours it, required or not.

The fix copies Rust (tiers plus a merge queue), CPython and Go:

- **Tier 1** — the checks listed in `.github/required-checks.txt`. They block
  a merge, and they are evaluated **in the merge queue**. On `pull_request`,
  the cheap tier runs the build, gcc release suite, gate self-tests and
  contributor precheck, warning/LSP compile checks, and documentation gates.
  Required heavy checks print their deferral on PRs. The macOS sentinel
  points to nightly and the other deferred checks point to the merge queue.
- **The merge queue.** A PR that passed the fast PR lane joins GitHub's merge
  queue. The queue builds a candidate commit (current `main` + the PRs queued
  ahead of it + this PR) and runs the **full main lane** on it (the
  `merge_group` event). Nothing lands unless every required check is green
  there, so `main` is green by construction, and **contributors never rebase
  just to update a PR** — the queue tests the combination for them. Every
  workflow that produces a required check (`ci.yml`, `codeql.yml`,
  `pages.yml`) triggers on `merge_group`.
- **Heavy required lanes** — ASan/UBSan shards, both TSan variants, every
  extension suite (HTTP server, gfx, zlib, net, and database), valgrind,
  and the instruction-count benchmark run in the merge queue, not on pushes
  to `main` and not on PRs. Aggregated workers are skipped before runner allocation;
  the always-running required aggregator prints the PR deferral and requires
  every worker to succeed in the queue.
- **macOS** keeps its required name on an Ubuntu sentinel for PRs and queue
  candidates. The native CI worker runs only on an all-lanes dispatch.
- **The post-merge push run** is now one short attestation/publication job.
  The README badge reads this run. It is green only when the exact main SHA has
  a successful completed `merge_group` run of `ci.yml`; a direct push without
  that proof is honestly red and names the SHA. On success it retags the
  image digest recorded by that queue run as `ci-main`, only while the SHA remains
  main's tip. Its per-SHA concurrency group means a later merge cannot cancel
  it. `pages.yml` separately deploys the site only on a push to `main`, a
  `workflow_dispatch`, or a successful Release run (`workflow_run`), never from
  a queue candidate that may still be rejected.
- **Tier 2** — slow and port lanes, in `.github/workflows/nightly.yml`
  (both native macOS suites and the full valgrind corpus). They never colour
  `main`; a nightly failure on the default branch opens or appends to one tracking issue.

### The source of truth: `.github/required-checks.txt`

One exact check-run name per line; a line starting with `#` is a comment giving
the reason for a non-obvious entry. The ruleset **"Protection"**
(`~DEFAULT_BRANCH`) is synced *from* this file, never edited by hand. To change
tier 1: edit the file in a PR, merge, and the orchestrator syncs the ruleset;
`bash tools/ci_tier_check.sh --live` (read-only) then prints OK. Between merge
and sync it names the drift — expected, which is why CI does not run `--live`.

### What `tools/ci_tier_check.sh` enforces

The default check runs in `tools/precheck.sh` and in the `Platform tiers`
step of the `gate self-tests worker (other rows)` job when code changes.
The `tools/ci_tier_check.sh --selftest` row checks the unmodified workflows
and exercises the rules against planted faults. It runs on changes to the
inputs listed in `tools/selftests.d/`, including the checker and
`.github/required-checks.txt`, and nightly with `--all`. Missing PyYAML
exits 2.

- `[unproduced]` / `[ambiguous]` — a required name is produced by no job, or by
  more than one.
- `[not-on-pr]` / `[not-in-queue]` — the producing workflow does not trigger on
  `pull_request` to `main` (or is path-filtered), or does not trigger on
  `merge_group`. Either way the check never *reports* there, and a required
  check that never reports blocks every merge until someone overrides it.
- `[event-condition]` — on a required path (a required job, the jobs it
  transitively needs, and the `ci.yml` workers), a condition could run work in
  one testing event that another skips. For each job and step on these paths
  and throughout `ci.yml`, write the `if:` as a bare expression or one
  complete <!-- {% raw %} -->`${{ }}`<!-- {% endraw %} --> template (#2777).
  Text beside a template, including the newline kept by YAML's `|`, makes
  GitHub interpolate a string. Even a false expression can then select the
  job or step. Use `|-` to remove the final newline.
  For both job and step conditions this rule ignores comparisons of
  `github.event_name` with `'workflow_dispatch'` using `==` or `!=`, and does
  not inspect `inputs.*`. The dispatch selector can therefore choose lanes
  on a manual run. A dispatch-only condition on a required job still fails
  `[required-run]` below. The checker strips the top-level
  `(github.event_name != 'push') && (...)` wrapper on `ci.yml` jobs and
  allows the listed heavy workers to defer on PRs. The macOS worker has
  a separate dispatch-only check. Step conditions may also
  compare `github.event_name` with `'pull_request'` using `==` or `!=`, or read
  `github.event.pull_request.*` (empty on push and in the queue alike).
  Outside these exceptions a condition may read only the `github`
  fields whose value does not depend on the event that started the run:
  `repository`, `repository_owner`, `repository_id`,
  `repository_owner_id`, `server_url`, `api_url`, `graphql_url`, `workspace`,
  `workflow`, `job`, `action`, `token` and `retention_days`. Any other field
  (such as `ref_protected`, `workflow_ref`, `sha` or `actor`), or a bare
  `github`, is red: that is an allowlist (#1787), not a list of known event
  fields. Dot and bracket syntax are both read. The same rule covers
  indirection: an `env`, job `outputs`, workflow `env` or matrix value on a
  required path may not read the event (except those two PR forms), and an
  `if:` that reads `env.*`, `needs.*.outputs` or `steps.*.outputs` is traced
  to where the value is set — unresolvable is red, `vars.*` is always red.
  Reviewed step outputs are waived by a hash of their step, among them
  `scope`/`detect` for docs-only classification; a waiver that matches nothing
  is red. The `select` step of every self-test worker, the changed-gate
  selection, is pinned once, by a hash of the step with its shard's name taken
  out, so a new shard's worker needs no pin of its own.
- `[dispatch-macos]`, `[macos-sentinel]` and `[macos-nightly]` check the manual
  worker selector, required Ubuntu notice, both nightly suites and their
  report dependencies. The self-test restores queue allocation and removes
  arm64 from the report failure condition. Both changes must fail.
- `[heavy-deferral]` / `[heavy-on-pr]` / `[heavy-no-merge-work]` — every
  enumerated heavy required job has exactly one PR step printing `deferred to
  merge queue`, every other step excludes PRs, and real work remains for the
  merge queue. The `--selftest` row plants a push-only heavy suite
  that also defers in the queue and requires the checker to reject it.
- `[continue-on-error]` — a job or step on a required path sets it, so its
  failure would not fail the check.
- `[uncovered]` — a `ci.yml` job is neither required nor the worker of exactly
  one required job. A failing non-required job can turn the badge red
  without blocking the queue.
- `[required-run]` — GitHub counts a skipped required check as passing
  (#2766). In every workflow the checker must be able to show that a required
  job runs on both `pull_request` and `merge_group` when the run is not
  cancelled and its dependencies succeed. An aggregator has at least one
  dependency whose check is not required. It must run for **every** result
  of its dependencies, including failure and skip. Use `!cancelled()` on
  aggregators. Omitting the condition or writing `true` leaves GitHub's
  implicit `success()` in place, which would skip the aggregator.
  The checker proves both sides of `&&` and needs just one true side of
  `||`. It recognizes `true`, the push and dispatch exclusions,
  `!cancelled()`, `always()` (also subject to `[always]` below) and, for
  ordinary jobs, `success()`. Other expressions cannot establish that the
  job runs. The one reviewed exception lets `jit-differential`,
  `replay-differential` and `observer-oracle` skip docs-only changes via
  `needs.scope.outputs.code == 'true'` from the pinned `scope`/`detect` step.
  The self-test changes one condition at a time and requires just this
  rule to fail at the affected workflow and job.
- `[selftest-shards]` — the wiring of `gate self-tests (changed rows)` (#2580).
  The shards are read from `SHARD_NAMES` in `tools/selftests.sh`. Each runs
  in exactly one job. That job must contain exactly one step with `if:
  steps.select.outputs.n != '0'`, `name: Self-tests for changed gates` and <!-- {% raw %} -->
  `run: bash tools/selftests.sh --changed '${{ steps.select.outputs.base }}'
  --shard S`<!-- {% endraw %} -->, after that job's one `select` step, which is the
  reviewed selection of shard S: above it, `steps.select.outputs.n` is null, so
  the run step is skipped and the job succeeds without its rows.
  A step that names the driver or precheck, in any job, is one of the reviewed
  steps: a worker's pinned `select` or run step, or the rows worker's
  `Contributor precheck` step, pinned by a hash of the whole step
  (`PRECHECK_PIN`). That step runs precheck with `PRECHECK_SELFTESTS=0`, so
  precheck runs no self-test row; any edit to it is red until reviewed and
  re-pinned, as the pull proof's script is (`[image-pull]`), and the
  refusal prints the edited step's pin.
  - A step's text is every key and value but its `name:`. It names the driver
    if it holds `selftests.sh`, and precheck if it holds `precheck.sh`, or
    `make`, `gmake`, `$MAKE`, `${MAKE}` or `$(MAKE)` and then `precheck` on one line, once
    backslash-newlines are joined and every quote, `$` before a quote and
    backslash is deleted.
  - The shell is not read. Deleting only brings characters together, so a name
    split by a continuation (`bash tools/self\<newline>tests.sh`), quotes
    (`self$''t"es"ts.sh`) or an escape still counts, as does a doubled slash, a
    name in a quoted string or a comment, and a name after `cd tools`. Where
    the join goes further than bash (a comment, or an escaped backslash, at the
    end of a line: bash continues neither), the next line's name is in the
    joined line, so the step is refused either way.
  - A worker must run the driver and its rows in the reviewed environment
    (#2770). Bash reads `BASH_ENV` before the driver can check the job budget.
    The driver uses git to select rows, and its `python3 -I` protects only the
    driver. The rows inherit the job's environment.
    The workflow, worker job and worker container `env:` maps may not set
    `BASH_ENV`, `ENV`, `PATH`, `SHELLOPTS`, `BASHOPTS`, `BASH_FUNC_*`, `GIT_*`,
    `LD_*` or `PYTHON*`, in any letter case. The worker's container `options:`
    must be literal so the checker can reject `-e`, `--env` and `--env-file`.
    Only the two compiler guard
    lines that add `tools/cc-guard-bin` to `$GITHUB_PATH` and write
    `CC_GUARD_LOG` to `$GITHUB_ENV` may mention either name in a worker's
    `run:` text.

  No `defaults:` can swap the shell of a worker or of the aggregator. The
  aggregator needs each worker. Its job-level `if:` follows
  `[required-run]`, like every other aggregator. A step of
  the aggregator that reads a worker's result holds only `name`, `env:` values <!-- {% raw %} -->
  `${{ needs.<job>.result }}`<!-- {% endraw %} -->, and `run:` lines
  `test "$VAR" = success || {
  echo "::error::TEXT"; exit 1; }`.
  What the rule does not see, review holds:
  - a name the step's own text does not spell: one an expansion builds (a
    variable, `s=selftests; bash tools/$s.sh`; a substitution; a glob or brace
    pattern, `tools/selftest?.sh`; an ANSI-C escape, `$'\x73elftests.sh'`), or
    one another program assembles (`python3 -c` joining two strings);
  - a script file that a step runs, or an action it uses, that itself runs the
    driver or precheck;
  - a row's own command run directly by another step, such as `bash
    tools/phase2_plants.sh --selftest` in the rows worker: its time is in no
    budget line;
  - a write to `$GITHUB_ENV` or `$GITHUB_PATH` through another script, a
    `uses:` action or a name built from a variable.
  - an edit to the tree, including the dev image's `Dockerfile`.

  The shard rule omits `GITHUB_*` names in `env:`. The runner sets
  `GITHUB_ACTIONS=true` for every process it starts and rewrites
  `GITHUB_EVENT_NAME` before each run step, so such a name cannot reach the
  budget. The `--selftest` row exercises the following edits:
  - a shard no job runs, a third shard in `SHARD_NAMES` with no worker, and
    `|| true` on a worker's run step;
  - a run step above `select` in each worker, and a worker with its run step
    duplicated;
  - `BASH_ENV` in the workflow, job (file and command substitution) and
    container, a mixed-case `PythonPath`, the three Docker environment
    options, a computed option and extra writes to `$GITHUB_ENV` and `$GITHUB_PATH`.
  - a step outside the reviewed ones that names the driver: in a `;`
    compound, split by a backslash-newline continuation, by quotes, or by an
    escape, and on the line after a comment that ends in a backslash; steps
    that run `make precheck` or `$MAKE precheck` with `MAKE` set to `make`;
  - an edit of the reviewed precheck step: `PRECHECK_SELFTESTS=0` dropped,
    commented out before a continuation, and set on an `echo` that an escaped
    backslash or a trailing comment ends;
  - an aggregator that passes a skipped worker, or tests only one.
- `[always]` — a job or step `if:` names a status function (the
  word `always`, `cancelled`, `failure` or `success` followed by optional
  whitespace and `(`, in any letter case and anywhere in its text) but none of
  its top-level `&&` operands is exactly `!cancelled()` or `success()`, in any
  letter case and with any whitespace between tokens (#2713). Either operand is false on every
  cancelled run, so the whole condition is; an `if:` that names no status
  function gets GitHub's implicit `success() &&`, which a cancel also makes
  false. A parenthesised operand counts as what it
  contains (parentheses add no node), and only the top-level `&&` is split,
  so `(x || y) && !cancelled()` passes and `x || y && !cancelled()` is red.
  `always()`, `cancelled()`, `!failure()`, `failure()` on its own,
  `success() || failure()`, `x || !cancelled()` and `!(x && !cancelled())`
  are red too. A step can use `!cancelled() && failure()` to run after
  failure. On a required job that condition fails `[required-run]` because
  it skips every green run. For a worker, the aggregator decides which
  results to accept. On a
  `lanes=fuzz` dispatch, for example, `extensions` expects `extensions-zlib`
  to be skipped. An `if:` that names a status function and has text outside one
  whole <!-- {% raw %} -->`${{ }}`<!-- {% endraw %} --> (a block scalar's
  trailing newline, a space inside quotes)
  is red, because GitHub then evaluates the whole value as a `format()`
  string, which is true whenever it is not empty, whatever the condition
  inside says; so is one that names a status function and does not parse,
  and a value with a second template never parses. A quoted <!-- {% raw %} -->`}}`
  or `${{`<!-- {% endraw %} --> inside one template is part of a string, as
  the runner reads it.
  `!cancelled()` still runs after a failed or skipped dependency, which is
  what an aggregator or a report step needs, and it stops on a cancel.
  `always()` survives the cancel too: a superseded PR
  run's 90-minute self-test job kept running and held the concurrency group
  the new head's run waited on. A job that must outlive a cancel needs an
  exception in the checker, with its reason. The rule covers every job and step in
  `ci.yml` and each workflow with a job on a required path, including
  sibling jobs such as the Pages deploy. It follows local action steps
  recursively from each job, resolving `./` from the repository root
  (overridable with `CI_TIER_ACTION_ROOT`). A missing action manifest fails
  the check at its calling step. The nightly and observer-reveal workflows
  fall outside this scope. The `--selftest` row runs on relevant changes and
  nightly. It plants the
  self-test job's old `always()`, on the plant row's worker
  (`gate-selftests-plants`) and a
  `!CANCELLED()` control at job level,
  then appends steps to one job: one or more conditions of each kind that must
  be red (no such operand, text outside the template, a condition that does
  not parse) and controls that must pass. It requires exactly one `[always]`
  line of the right kind for each red plant, and no other failure.
  Seven further cases check the scope at the Pages build, playground and
  deploy jobs, a release action step, a nested action, a local action under
  `tools/` and a missing manifest.
- `[ci-main]` — Only a push to `main` can promote `ci-main`. The checker
  requires the promotion job to verify a successful `merge_group` run of
  `ci.yml` for the exact pushed SHA, check that SHA is still the tip of
  `main`, and read the digest artifact from that run before retagging the
  image. The self-tests remove the queue-success check and substitute a
  mutable tag for the verified source digest. Each change must fail.
- `[writer-actions]` — Only the promotion job may hold write permission in
  `ci.yml`. It has `contents: read`, `actions: read` and `packages: write`.
  Its Docker setup and registry login actions have a reviewed list of inputs.
  A hash covers the promotion run step, including its environment and script.
- `[image-pull]` — The required image job must contain the reviewed
  `Prove the pinned image pulls by digest` step. A fork PR exercises the
  same pull proof as the queue. Each of eight pull attempts has a 60-second
  timeout and a five-second grace period before a forced kill. The backoff
  between attempts totals 112 seconds. The self-test edits the step in one workflow
  copy and removes it in another. Both copies must fail.
- `[image-tie]` — The required image job exports the reference that its
  pull proof uses. Each `ci.yml` job with a `container:` must include
  `dev-image` in `needs` and use `needs.dev-image.outputs.image` for its
  container image.
- `[secrets]` — `ci.yml` reads no secret but `secrets.GITHUB_TOKEN`, in dot or
  bracket syntax, and passes none to a reusable workflow. So `permissions:`
  alone decide what it can write.

Whether an aggregator's script really fails on every non-success worker
result remains a code-review question. For `gate self-tests (changed rows)`,
`[required-run]` checks the job condition and `[selftest-shards]` checks its
`Require self-test worker success` step (#2580). Its `Require
spec Lean worker success` step is held in part by `tools/selftests.sh`, for the
`ci-step spec-lean` row of `tools/selftests.d/`: on every call the driver
refuses (exit 2) an aggregator that does not need `spec-lean`, or has no
`Require … success` step that reads `needs.spec-lean.result` and runs `test
"$VAR" = success` on a line that is not a comment, and
`tools/selftests_selection_selftest.sh` plants that test's removal from this
tree's aggregator. The rest of that step is held by review, as every other
aggregator's script is: what it does when that test fails (an `exit 0` there
passes both checks), and its cancelled and infrastructure branch. The gate's
other accepted limits (matrix `include`/`exclude`, expressions inside `run:`
scripts, `schedule:` triggers) are listed in #1278.

### Every `ci.yml` job, classified

| Job (check name) | Tier | Why |
|---|---|---|
| `scope` | 1 | decides docs-only; the runtime legs read its output |
| `build dev/ci image` | 1 | Pulls the committed image by digest and checks its package manifest. Every container job needs this check and consumes its verified image output. |
| `werror flags ([99i])` | 1 | gate |
| `gate self-tests (changed rows)` | 1 | **aggregator** over the self-test workers; also requires spec Lean (#2580) |
| `gate self-tests worker (phase2 plants)`, `gate self-tests worker (other rows)` | 1, via the aggregator | workers: the plant row, and every other selected row with the contributor checks |
| `linux / gcc` | 1 | aggregate over the three GCC release parts and Clang |
| `linux / clang` | 1 | clang `-Werror` build and PR LSP compile check; full suite in the queue/main lane |
| `macos / macos-latest` | 1 | Ubuntu sentinel on PRs and in the queue, native verdict on dispatch all |
| `extensions (http+net+gfx suite; embed/lsp/jit-smoke)` | 1 | **aggregator** |
| `extensions / server (http+net+gfx) and ancillary checks / k/3`, `/ zlib suite` | 1, via the aggregator | workers |
| `asan + ubsan (full suite)` | 1 | **aggregator**; also re-derives shard coverage and sums the leak tally |
| sanitizer objects (HTTP+net and pool-off) | 1, via the aggregator | workers |
| `asan + ubsan / shard k/6 (http+net+gfx build)` | 1, via the aggregator | workers |
| `asan-pool-off / shard k/6`, `asan-pool-off-num`, `asan-pool-off-callenv (memory and leak sections)` | 1, via the aggregator | workers (#1678) |
| `db extension (postgres service)` | 1 | gate |
| `jit differential (…)`, `replay differential (…)` | 1 | gates |
| `freestanding profile (symbol gate + smoke)` | 1 | gate |
| `observer oracle (floor)` | 1 | gate: the observer oracle's per-verdict floor (#1778), gated on `code` like the differentials |
| `valgrind (memcheck smoke, JIT off)` | 1 | the smoke spread (the full corpus is tier 2); runs in the dev image, which carries Valgrind, so no package server is needed to start (#2341) |
| `tsan (concurrency race gate)` | 1 | gate |
| `tsan-http (race gate over ext_http)` | 1 | gate: sections `0f2 44 45 45a 45b 45f 45f2 45g 45h 45i 45j 45m 45n 99s` under a TSan build with ext_http compiled in, which the stock `tsan` build compiles out (#1139) |
| `install.sh (interpreter + eigenlsp on PATH)` | 1 | gate |
| `make install without python3 (#3204)` | 1 | gate: `make install` in a plain Debian image (docker run, not the dev image) with a C compiler and make only, generator inputs touched so the committed LSP headers are kept rather than regenerated |
| `bench (instruction-count regression gate)` | 1 | gate (in the dev image like `valgrind`, #2341; undeclared rows also use the candidate base; declared rows use the named pre-number-model runtime; the queue base is `merge_group.base_sha`, so a PR is never charged for PRs queued ahead of it). The same job runs `bench/str_len_scaling.sh` on its release binary: string length and indexing must each cost no more than 1.10 times the `Ir` per call at 160,000 characters as at 20,000 (#1192). No sanitizer lane runs it |
| `nightly / macos-latest full suite` | **2** (`nightly.yml`) | arm64 full suite (#2963) |
| `nightly / macos-15-intel full suite` | **2** (`nightly.yml`) | port lane, slow: hit its timeout on nearly every main push (#1265) |
| `nightly / read dev image`, `nightly / gate self-tests (plants)`, `nightly / gate self-tests (rows)` | **2** (`nightly.yml`) | select the image and calibrate every checker |
| `nightly / valgrind (full corpus, JIT off)` | **2** (`nightly.yml`) | slow; the PR and main lanes run the smoke spread |

All required checks report on pull requests. Deferred suites run on the
queue candidate, except for native macOS coverage, which runs nightly.

The `valgrind` and `bench` jobs use the image selected by `dev-image`. The
precheck runs `tools/dev_image_jobs.py` to check both jobs' container settings
and follow their steps through repository scripts, Make targets and local
actions. It flags calls to `apt`, `apt-get` and `dpkg -i`. Each job and its
local actions may call `actions/checkout` as their only remote action (#2775).

### Checks from other workflows

They do not affect the `ci.yml` badge. Each is required or advisory by the same
file:

| Check (workflow) | Tier | Why |
|---|---|---|
| `Analyze C` (`codeql.yml`) | 1 | runs on every PR to `main` and in the queue, no path filter |
| `playground (real emcc wasm32 build)` (`pages.yml`) | 1 | **aggregator** over `playground / build (…)`; reports on every PR and in the queue |
| `playground / build (real emcc, web/build.sh) + docs site` (`pages.yml`) | advisory | the worker; required through the aggregator |
| `deploy` (`pages.yml`) | advisory | runs only on push, `workflow_dispatch` and a successful Release `workflow_run` — it publishes, it does not test |
| `codspeed (simulation)` (`codspeed.yml`), and the CodSpeed app's `CodSpeed Performance Analysis` | advisory | path-filtered (`paths-ignore: '**.md'`), so it never reports on a docs-only PR; the instruction-count gate that blocks is `bench`. The lane's Value is modeled cycles, not instructions (runner pinned; `tools/codspeed_unit_guard.py` fails the job if that unit drifts; see INSTRUMENTS.md) |
| `verify` (`docker.yml`) | advisory | builds the native runtime image on every PR without logging in or pushing |
| `build` (`docker.yml`) | advisory | runs on push to `main`, `v*` tags and `workflow_dispatch`, never on a PR |
| `seal round 6648927 (…)`, `identical sealed corpora` (`observer-seal.yml`) | advisory | on changes to the observer oracle or this workflow, and on manual dispatch |
| `observer reveal (sealed / dry H-cal)` (`observer-reveal.yml`) | advisory | path-filtered (`tools/observer_oracle/**` and the workflow itself), so it reports only on a PR that touches the oracle; on `workflow_dispatch` it runs the sealed reveal (**Observer oracle**, above) |
| `Scorecard analysis` (`scorecard.yml`) | advisory | runs on push, schedule and `branch_protection_rule`, never on a PR; a posture score |
| `Analyze (python)`, `Analyze (javascript-typescript)` | advisory | CodeQL *default setup* (a GitHub app, not a workflow file) over the repo's non-C code; the C analysis that blocks is `Analyze C` |
| `issue-triage / …` (`issue-triage.yml`), `release.yml` jobs | advisory | not triggered by PRs or pushes to `main` |
| `phase2 (MAP + builtins + readers)` (`phase2.yml`) | advisory | every pull request to `main`, every push to `main`, or `workflow_dispatch` (never the merge queue); `tools/phase2_ci.sh` checks the landed MAP rows, matched builtin profiles and C readers |

## Coverage on pull requests

Every built variant runs the complete suite on the PR. The HTTP+net ASan
workers partition that complete suite, and the required aggregator checks
their coverage and leak tally before the PR can merge.

## Gate self-tests on change (#1275)

The suite runs each gate's live check; `tools/selftests.sh --changed origin/main`
runs checker self-tests whose scripts, fixtures or helpers changed, including
uncommitted and untracked files, and `make precheck` includes that selection.
The workers of the required `gate self-tests (changed rows)` check use the
pull request's base SHA, the merge group's base SHA, or `origin/main` on a
`workflow_dispatch` (which carries no base SHA), while
nightly runs `tools/selftests.sh --all --shard "$SHARD"` for each shard
and reports default-branch failures through its tracking issue.
`tools/selftests.d/` owns the trigger globs, bounded commands and existing
result pins. Add one file per row using the format in
`tools/selftests.d/README.md`. The runner, enrolment check and shard fixture
share `tools/selftest_registry.py`. Changing the reader, host probes or driver
selects every row. Fragment changes also select every row except in a merge
group, where each added or edited fragment selects its own row in addition
to the usual path matches. Deleting or renaming a fragment still selects
every row because the old path has no owner in the candidate registry. Rows marked
`@pull_request` also run on every hosted pull request. Local prechecks and
merge-group runs select those rows by their path globs.

Every fragment ends in `| requires: none` or a space-separated list of
requirements after `| requires:`. The base set, vocabulary and probes live in
`tools/host_probes.py`. Listing validates the declarations. Execution checks
all selected requirements before the first command. Missing requirements
stop the run with exit 2. Local `make precheck` passes `--allow-missing` so
unavailable rows are named and counted separately. The precheck line reads
SKIP in that case unless an executed row failed, which still fails precheck.
GitHub Actions refuses this option.

**Two workers, one required check, and their budget (#2580).** The merge
queue waits at most 90 minutes for a required check
(`check_response_timeout_minutes` of ruleset 17713865). Where those 90 minutes
start is not established. They do not run from the queue run's creation, or
are enforced with slack: merge_group run 48160140501 was created at
21:00:05Z, its self-test verdict came at 22:31:21Z, 5,476 s later, and its pull
request (#2691) still merged, at 22:31:54Z. If they start when the required
check's own job is created, they barely bound the aggregator, which is created
when its workers finish and runs for seconds. This page counts them from the
queue run's creation all the same, the earliest start a run's own times show:
the budget below and the margins in [When the job budget fails](#when-the-job-budget-fails)
are figures on that assumption, not a measured point at which the queue
removes a pull request. `gate self-tests
(changed rows)` is an aggregator. It needs two workers, which run at the same
time in the dev image, and requires each one's success, and spec Lean's for
the `ci-step` row; a worker that was skipped, cancelled or failed fails it,
with an `::error::` naming the worker and its result.

- `gate self-tests worker (phase2 plants)` runs only the plant row,
  `tools/phase2_plants.sh --selftest`, when it is selected.
- `gate self-tests worker (other rows)` runs every other selected row, and the
  contributor checks: precheck, section skip accounting, the PR embed smoke,
  the platform tiers and the consumer-acceptance plan.

Each worker selects its own shard (`tools/selftests.sh --changed BASE --shard
plants` or `--shard rows`), runs it only if it has a row, and prints its own
`job budget:` line before its summary: its rows' time plus 750 s of fixed
overhead, as a share of the 90-minute limit. The overhead is the time from a
queue run's creation to its self-test verdict, less the rows: 578 s to 715 s
over the ten successful merge_group runs from 47896832020 to 48227535442,
before the workers were split (jobs API: each run's `created_at` to the
self-test job's `completed_at`, less its `total` line). That includes the
isolated http build, about 45 s, which no row's time includes. The aggregator
concluded 5 s to 7 s after the later of its workers in the nine runs of the
two-worker design (7 s in pull-request run 48333418454), so the basis is
715 s + 7 s = 722 s, rounded up to 750 s.
The plants worker builds only when its shard has a row; the rows worker also
builds when the code changed, for its contributor checks.

Only a worker's run is judged: `--changed` on Actions, which is the step
`[selftest-shards]` pins in both workers.

- On a pull request or a dispatch, a worker whose total passes two thirds of
  the limit (3,600 s; its rows pass 2,850 s) fails, and its `FAIL: job budget`
  line points at [When the job budget fails](#when-the-job-budget-fails). That
  is a margin for the queue, not a guarantee, as that section says.
- In the merge queue it only warns, so the queue never ejects a pull request
  over its own budget.
- Every other run only prints the line: `make precheck`, and the nightly
  `tools/selftests.sh --all` job, scheduled or dispatched.

`tools/ci_tier_check.sh` checks the wiring (`[selftest-shards]`, above): each
shard is run by exactly one `ci.yml` job, from one exact step with nothing
appended, after that job's `select` step; no other step names the driver or
precheck but the reviewed precheck step; and the aggregator needs that job,
tests its result by name, and keeps its reviewed `if:`.
`tools/selftests_selection_selftest.sh` checks that the shards' listings
partition the unsharded listing, in a fixture and in this tree, and that a
planted driver which drops a row from every shard, runs one in two, or names a
default shard that is not in `SHARD_NAMES` turns red: the
driver refuses that default on every call (exit 2), `--list` included, so a
renamed shard cannot leave the other rows in a shard no worker runs. Both read
the shard list from `tools/selftests.sh`.

Why two workers: with every row selected, the plant row was half of the one
job. The same head (PR #2712 at `393cab4`) ran every row twice. The rows
summed to 2,668 s on a dispatch, which concluded 54 minutes after queueing,
and to 3,818 s on the pull request's runner, 70 minutes, which failed its own
budget check. The summed rows were 1.43 times longer on the pull request's
runner, but not every row was slower: over the 30 rows above 5 s the ratio ran
from 0.57 (`tests/test_eprint_1636.py`, faster there) to 1.69, with a median
of 1.37, and about 1.0 for `tools/jit_diff.sh`, `tests/test_gfx_signal_cleanup.py`
and `tests/test_http_slowloris.sh`. The plant row was 1,285 s and 1,886 s of
those (1.47 times). On the slower runner the two workers' expected worst case
is the longer shard plus the overhead, max(1,886 s, 1,932 s) + 750 s =
2,682 s, about 45 minutes of the 90. The plant row itself builds the pristine
tree once and seeds every plant from a copy, so a plant recompiles only what
its edit touches (#2378).

**Measured share (#2580 item 1).** Five runs of this design at `9248dba3`, and
one at `70594afa`, each with every row selected (the PR changes the driver).
Minutes run from the run's creation to the aggregator's conclusion. Each
worker's share is its `job budget:` line as it then read: its rows plus the
overhead then declared (600 s at `9248dba3`, 750 s at `70594afa`), as a share
of the queue's 5,400 s.

| run | event | queued to verdict | plants worker | rows worker |
|---|---|---|---|---|
| 48250845769 | pull_request | 42 min 44 s | 2,310 s, 54% | 1,919 s, 47% |
| 48250900017 | workflow_dispatch (lanes=linux) | 33 min 42 s | 1,488 s, 39% | 1,695 s, 42% |
| 48262420491 | workflow_dispatch (lanes=linux), image already built | 35 min 21 s | 1,983 s, 48% | 1,922 s, 47% |
| 48270967356 | workflow_dispatch (lanes=linux), image already built | 32 min 26 s | 1,834 s, 45% | 1,290 s, 35% |
| 48279107786 | workflow_dispatch (lanes=linux), image already built | 26 min 13 s | 1,371 s, 37% | 1,420 s, 37% |
| 48333526240 | workflow_dispatch (lanes=all), at `70594afa` | 34 min 52 s | 1,561 s, 43% | 1,649 s, 44% |

All six concluded within the 60 minutes item 1 asks for, and no worker passed
two thirds of the limit. The pull request's run was the slowest: its plants
worker took 2,310 s, more than the 1,886 s the estimate above assumed, and the
run still concluded 17 minutes inside the 60.

Three of the dispatches re-ran `9248dba3`, whose dev image was already built:
their `build dev/ci image` job took 23 s to 32 s. At the time the job built
with the buildx cache (`cache-from: type=gha`). Its duration was 2 min 43 s
and 2 min 44 s in the first two runs at
`9248dba3`, 22 s and 24 s in the two at `7aef7c8e` (a new commit with the same
Dockerfile), and 3 min 10 s and 4 min 41 s in the two at `70594afa` (the branch
had merged `main`, where #2716 changed the Dockerfile). It took 2 min 30 s and
3 min 24 s in the two merge_group runs measured, 48227535442 and 48160140501,
so those three dispatches are about 2 to 3 minutes shorter than a queue run of
the same rows with that image time would be. With 4 min 41 s, the longest image
job measured, in place of theirs, they take 30 min 31 s to 39 min 30 s. The
lanes=all dispatch, 48333526240, is the main lane.

The four dispatches at `9248dba3` ran `lanes=linux` (each scope log reads
`SELECTED_LANE: linux`; 17 jobs ran and 15 were skipped). The two workers and the aggregator
are the same jobs under `linux` and `all`: the only lane condition on them is
their job-level `if:`, which admits both, their `needs:` and runners are the
same, and none of their steps depends on the lane. What `linux` skips (ASan,
TSan, macOS, the database, the release dry run and the extensions) is not on
the aggregator's path. No merge_group run of this design has been measured
yet. Two later runs of the same plant code at `7aef7c8e` gave the plant row
1,338.93 s (pull request, job 148242511687) and 1,956.42 s (dispatch, job
148242737710).

The formatter suite uses `eigenscript --dump-tokens FILE` as its safe-mode
oracle.  The command performs no execution and writes one tab-separated row
per lexer token: numeric token type, value, and one-based source line.
Strings and identifiers use hexadecimal bytes. Numeric values carry their
kind: `i` followed by exact signed decimal digits for an int, or `f` followed
by C hexadecimal floating-point text for a float.
Columns are deliberately absent, while `INDENT` and `DEDENT` remain tokens;
this makes horizontal whitespace and comment-column changes immaterial but
detects changes to literal bytes, physical lines, or block structure.  Lexer
errors produce a nonzero status and no token dump.

The slower incumbent formatter comparison is a changed-gate self-test rather
than part of timed suite section `[80]`.  Its incumbent is always
`git merge-base HEAD origin/main`; consequently it requires repository history
and fails with a fetch-history instruction when that commit is unavailable.

### When the job budget fails

A worker's `FAIL: job budget` line on a pull request or a dispatch means that
its shard's rows took more than 2,850 s: with the 750 s of overhead the job
would pass two thirds of the merge queue's 90-minute limit (#2580). The line
names the shard, and the job's log gives each row's time.

The budget is a margin for the queue, not a guarantee, in either direction:

- A pull request whose rows pass on its own runner can still take its queue
  run past 5,400 s of that run's creation. At the threshold, its rows stay
  inside it only on a queue runner at most (5,400 - 722) / 2,850 = 1.64 times
  slower than its own. Whether the queue would then remove the pull request
  depends on where its 90-minute clock starts, which is not established (see
  "Two workers, one required check, and their budget" above). The
  plant row alone took 1,285 s to 2,310 s, 1.80 times, over nine hosted runs
  of the same plant code (1,338.93 s to 2,309.80 s, 1.73 times, over the seven
  of the two-worker design).
- A pull request whose rows are their usual size can fail on a slow runner:
  the slowest plant row measured, 2,310 s, is 1.23 times below the threshold.

What to do:

1. Compare each row's time in the failed job with the same row in a recent
   run (the plant row: 1,285 s to 2,310 s, above). If the rows are their
   usual size and the runner was slow, rerun the failed jobs (`gh run rerun
   RUN_ID --failed`, or "Re-run failed jobs"): that reruns the worker, on
   another runner, and then the aggregator.
2. If the rows themselves grew past the budget (a new row, or a row that got
   slower), make the row faster, or give it a shard of its own. A new shard
   NAME, run by a new job JOB, takes these edits:
   - in `tools/selftests.sh`, map the row's script to NAME in `SHARDS`, and add
     NAME to `SHARD_NAMES`. Use a distinct name matching `[a-z][a-z0-9_-]*`
     in full. It starts with a lowercase ASCII letter, followed by any number
     of lowercase ASCII letters, digits, underscores or hyphens. The driver
     checks every entry on every call and exits 2 for an invalid name;
   - in `.github/workflows/ci.yml`, copy the `gate-selftests-plants` job, from
     its key up to the next job's comment or key, to a place between two jobs
     (after one job's last line, before the next job's comment or key), with
     JOB as its key, a `name:` of its own, NAME for `plants` in both
     `--shard` arguments, the `select` step's and the run step's, and its
     comment on the plant row (`# The plant row (tools/phase2_plants.sh)
     only: …`) reworded for the moved row;
   - in the same file, add JOB to the `needs:` of `gate-selftests`, and to its
     `Require self-test worker success` step an `env:` line <!-- {% raw %} -->
     `VAR: ${{ needs.JOB.result }}`<!-- {% endraw %} --> and a `run:` line
     `test "$VAR" = success || { echo
     "::error::<the worker's name>: result $VAR, not success"; exit 1; }`, with
     a VAR of its own;
   - in `docs/internals/INSTRUMENTS.md`, copy the row whose device is the `ci.yml` job
     `gate-selftests-plants` to the line under it, with JOB for each
     `gate-selftests-plants`, `the moved row` for `the plant row`, the moved
     row's script and arguments for `tools/phase2_plants.sh --selftest`, and
     `plants: N (the moved row's N declared cases)` as its plants cell, N being
     the count of cases that row's line in `tools/selftests.d/` pins.
     In the `gate-selftests` row, add `JOB` to the results that its population
     cell lists. The remaining worker derives coverage from the commands
     selected for its shard.
   - in this file, add the worker's `name:` to the workers' row of the table
     under "Every `ci.yml` job, classified".

   Run `python3 tools/instrument_register.py` and confirm that
   `bash tools/selftests.sh --all --list --shard rows` excludes the moved
   command. Then check the new shard with `bash
   tools/ci_tier_check.sh`, `bash tools/ci_tier_check.sh --selftest`, `bash
   tools/selftests_selection_selftest.sh --selftest`, `bash tools/selftests.sh
   --all --list --shard NAME` (it lists the moved row) and
   `actionlint -shellcheck= -pyflakes= .github/workflows/ci.yml`.
   The dev image includes actionlint. On a native checkout, install actionlint
   on PATH before running `python3 tools/selftests_new_shard.py --selftest`,
   which exercises this recipe on a disposable copy. The checker fails until the worker and the aggregator's lines
   exist. Leave the aggregator's job-level `if:` unchanged. It must run
   regardless of each worker's result (`[required-run]`).

The 3,600 s threshold and the fail on a pull request stay. 3,600 s is #2580's
own target: every row within 60 minutes of queueing. The pull request is the
one place where a selection that is too long can be stopped before it takes a
queue slot; in the queue a fail would remove the pull request, so there the
budget only warns. And moving the threshold trades one failure for the other.
Covering the whole 1.80 times spread would need rows under (5,400 - 722) /
1.80 = 2,599 s, about 1.1 times above the slowest plant row measured, so a
slow runner would fail pull requests whose rows are their usual size. A higher
threshold leaves the queue less than the 1.64 times it has now. A false fail
costs one worker's rerun; a removal from the queue costs that pull request its
place, and the merge groups queued behind it their runs. No merge_group run of
the two-worker design has been measured yet; when one is, compare its time
outside the rows with the 750 s above.

## Re-pinning a reviewed exempt builtin (#1877)

`tools/strict_shape_contract.py` pins each exempt builtin, and every helper in
its whole-argument closure, by a SHA-256 of the body with comments treated as
whitespace and only token-separating whitespace retained (#1962). Literals and
preprocessor line endings remain significant. A comment-only edit therefore
keeps its pin. After reviewing a code change to an exempt
function or a helper of its closure, run
`python3 tools/strict_shape_contract.py --repin NAME` to print each closure
member's pinned and current hash, then `--repin NAME --write` to update only
that row's pin fields. Existing members are matched by name, not object
position. If the closure shape changed, the command regenerates the
`source_sha256` object with sorted keys. A row that is not exempt is refused.
Rows that share the changed helper stay red until each is reviewed and
re-pinned.

## Before you push: `make precheck` (#1264)

`make precheck` (`tools/precheck.sh`) runs the static gates — the ones that
need no suite run — plus changed-gate self-tests, exit 1 on any failure; the docs-claims gate
joins when a binary exists. Its gate list is the only copy: the
`gate-selftests-rows` CI job (a worker of the required `gate self-tests
(changed rows)`) runs the same script. Among them,
`tools/enrolment_check.sh` (also suite `[99ab]`) fails when a `tests/*.sh` or
`tests/*.py` is invoked by no suite section, workflow step or enrolled script,
and when a `tools/` entry point (a top-level `tools/*.sh` or `tools/*.py`, or a
`tools/<dir>/` package) is reached from no workflow step that way; exceptions
live in `tests/enrolment_exemptions.txt` with a reason each.
The shell tokenizer oracle checks changed `*.sh` files and extensionless shell
scripts against Bash and, for POSIX scripts, Dash. Run
`python3 tools/shell_oracle.py --changed origin/main` to see each finding.
Local prechecks include uncommitted edits and untracked scripts. The summary
reports the number of files examined and elapsed seconds.

The Makefile compatibility check compares the variable databases printed by
GNU Make 3.81 and the current GNU Make for each tracked makefile. A finding
names the file, line, variable and values. Run
`python3 tools/make381_check.py` to see the full comparison.
The CI image supplies `/usr/local/bin/make-3.81`. Set `MAKE381` to use a
local build. A missing or wrong-version 3.81 produces a named local skip
and fails the check in CI. The comparison covers top-level expansions,
including `eval`. It also reports a parse failure unique to one version
(for example, `undefine` on 3.81) and differences in the variables created
by a `private` assignment. Recipe-time expansions and untaken branches are outside
its scope.

Counts that grow with the suite (child-script sites, doc-claim populations)
are floors: adding a test needs no count edit, a drop is red.
