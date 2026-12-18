# EigenScript documentation map

[Start with the tutorial](guide/tutorial.md) or try the [playground](playground/).

## Guide

Learn by running programs and working through common tasks.

- [`--bundle` — single-file distribution (#413)](guide/BUNDLE.md)
- [EigenScript compared to Python, JavaScript, Rust, and Lisp](guide/COMPARISON.md)
- [Debugging EigenScript](guide/DEBUGGING.md)
- [Your first EigenScript program](guide/tutorial.md)

## Reference

Look up language rules, APIs and diagnostics.

- [EigenScript Builtin Reference](reference/BUILTINS.md)
- [Concurrency and the memory model](reference/CONCURRENCY.md)
- [EigenScript Diagnostics](reference/DIAGNOSTICS.md)
- [Embedding EigenScript in a C/C++ host](reference/EMBEDDING.md)
- [EigenScript packages — implemented behavior](reference/PACKAGE_SPEC.md)
- [Predicates](reference/PREDICATES.md)
- [EigenScript Language Specification](reference/SPEC.md) is the only language specification.
- [EigenScript Standard Library](reference/STDLIB.md)
- [EigenScript Trace & Replay](reference/TRACE.md)
- [UI widget state](reference/UI.md)
- [Builtin error tables](reference/builtin-errors.md)

## Explanation

Understand the design and tradeoffs behind the language.

- [The Observer](explanation/OBSERVER.md)
- [EigenScript packages — design proposal](explanation/PACKAGE_DESIGN.md)
- [Performance](explanation/PERFORMANCE.md)
- [EigenScript principles](explanation/PRINCIPLES.md)
- [EigenScript Syntax Guide](explanation/SYNTAX.md)

## Internals

Build, test and maintain the implementation.

- [Architecture](internals/ARCHITECTURE.md)
- [Builtin return ownership and dictionary probe measurements](internals/RUNTIME_COSTS.md)
- [CI: what runs on your PR, what runs on main, what runs nightly](internals/CI.md)
- [Source provenance and runtime contract checks](internals/PROVENANCE.md)
- [Closure-cycle reclamation](internals/CLOSURE_CYCLE_GC.md)
- [Embed observer contract: validation (#1038 / #1028)](internals/EMBED_OBSERVER_VALIDATION.md)
- [Freestanding dependency ledger](internals/FREESTANDING.md)
- [EigenScript Gap Analysis [HISTORICAL]](internals/GAP_ANALYSIS.md)
- [Heap-cap measurement plan (#1319)](internals/HEAP_CAP_MEASUREMENT.md)
- [Instrument register](internals/INSTRUMENTS.md)
- [JIT Stage 5 — inline the hot fast paths (implementation spec)](internals/JIT_STAGE5_INLINE_IC.md)
- [Test Coverage Analysis (0.13.0, post #148–#159)](internals/TEST_COVERAGE_ANALYSIS.md)

### Design records and release reviews

- [design/bench-2757.md](design/bench-2757.md)
- [design/error-provenance.md](design/error-provenance.md)
- [design/float-int-census.md](design/float-int-census.md)
- [design/float-int-targets.md](design/float-int-targets.md)
- [design/ic-hit-paths.md](design/ic-hit-paths.md)
- [design/phase2-numbers.md](design/phase2-numbers.md)
- [Standard library dispositions](design/stdlib-dispositions.md)
- [design/throw-latch-producers.md](design/throw-latch-producers.md)
- [heap-measurement/README.md](heap-measurement/README.md)
- [release-reviews/README.md](release-reviews/README.md)
- [release-reviews/v0.47.0.md](release-reviews/v0.47.0.md)
- [release-reviews/v0.48.0.md](release-reviews/v0.48.0.md)
- [release-reviews/v0.49.0.md](release-reviews/v0.49.0.md)

## Editor support

[`editors/vscode/`](https://github.com/InauguralSystems/EigenScript/tree/main/editors/vscode/) (TextMate grammar + language
config) and [`editors/vim/`](https://github.com/InauguralSystems/EigenScript/tree/main/editors/vim/) (syntax + ftdetect);
`make lsp` builds the language server (`src/eigenlsp` — diagnostics,
completion, hover, definition, references over stdio).

## Examples

- [`examples/`](https://github.com/InauguralSystems/EigenScript/tree/main/examples/) — 50+ runnable programs, smoke-tested by
  the suite, from `hello.eigs` to a Conway's-Life and STEM simulations.
- [`examples/errors/`](https://github.com/InauguralSystems/EigenScript/tree/main/examples/errors/) — programs that *fail on
  purpose*, each declaring its expected error message in an
  `# expect-error:` header (verified by the suite). Read these to learn
  what mistakes look like.
- [`tests/`](https://github.com/InauguralSystems/EigenScript/tree/main/tests/) — the language's executable semantics: 2,500+
  checks, each test file readable as a statement of intended behavior.

## Conventions in these docs

- An untagged ` ```eigenscript ` fence is a runnable whole program. It must
  be followed by an ` ```output ` block; the program is executed and its
  output is checked against that block.
- A snippet that is not a whole program uses ` ```eigenscript fragment ` and
  declares every free name as `name=value` on that same opening line, for
  example ` ```eigenscript fragment items=[1,2,3] `.
- A deliberately exempt example uses ` ```eigenscript nocheck <reason> `.
  The reason is required on the opening line, so an example is never skipped
  silently.

See [`tests/test_doc_examples.py`](https://github.com/InauguralSystems/EigenScript/blob/main/tests/test_doc_examples.py) for the full
fence grammar and validation rules.
