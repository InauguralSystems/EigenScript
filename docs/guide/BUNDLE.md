# `--bundle` — single-file distribution (#413)

```
eigenscript --bundle app.eigs out [--with-tape tape]
./out [args...]          # runs anywhere — no EigenScript checkout needed
./out --replay [args...] # with a tape attached: re-run it EXACTLY
```

`--bundle` copies the running runtime binary and appends an archive:
the script, the adjacent `eigs_modules/` tree (the whole tree —
dependency analysis can't see dynamic imports, and the superset is
cheap), the stdlib `lib/` modules (so `import list` works on a bare
machine), and optionally a trace tape. The result is one executable.

The script and optional tape must be readable regular files. The output
must be a different regular file, even when a symbolic link or hard link
points at an input. If either input is missing or aliases the output,
the command exits with status 1 and leaves existing files intact.

If the script has an adjacent `eigs.json`, the bundle includes an empty
JSON object at that path. This preserves the project boundary for
[sibling package imports](../reference/SPEC.md#modules) without copying the app's
manifest contents. Package manifests under `eigs_modules/` are copied
in full so runtime requirement checks still apply.

Demo:

```
eigenscript --bundle examples/data_pipeline.eigs pipeline
./pipeline
```

## The tape-carrying variant: an executable bug report

Record a failing run, then ship binary + failure as one file:

```
EIGS_TRACE=fail.tape eigenscript app.eigs      # reproduce once, recorded
eigenscript --bundle app.eigs repro --with-tape fail.tape
./repro --replay                               # replays byte-identically,
                                               # no network, no env, no luck
```

Every nondeterministic input (random, time, env, file reads, HTTP —
see docs/reference/TRACE.md) is served from the tape. The #411 version contract
is pinned *by construction*: the tape names the version that recorded
it, and the bundle carries that exact binary — the pair can't drift.

## How it runs

Startup checks the binary's own tail for the archive trailer. A bundle
extracts to a `mkdtemp` directory and rewrites `argv` to run the
extracted script; the script's directory is the resolve base, so every
existing resolution rule just works (`import name` →
`eigs_modules/name/name.eigs`, `import list` → `lib/list.eigs`). The
tempdir is removed at exit. In bundle mode all arguments belong to the
bundled script — only `--replay` (first argument) is intercepted.
The script gets every remaining argument in order, including empty
strings and filenames containing spaces. The operating system's argument
size limit still applies.

## Format

Appended after the runtime image (little-endian, x86-64 — the same
assumption the JIT makes):

```
head:    24-byte archive magic                     (fmt 2, #882)
entry*:  [u32 path_len][path][u64 size][bytes]     (first entry = the script)
trailer: [u64 archive_off][u32 count][u32 fmt=2]["EIGSBNDL"]
```

## Damaged bundles refuse (#882)

A bundle is the one artifact here designed to be **copied and
downloaded**, so truncation is its normal failure mode — and the exit
code is what every automated consumer keys on:

```sh
./myapp && echo "deployed"
```

A bundle whose trailer had been truncated away used to be
indistinguishable from a plain interpreter: no magic at EOF, so startup
fell through to ordinary CLI handling, found no script argument, started
the **REPL**, and exited **0**. That printed "deployed" for a corrupt
binary, and contradicted the contract's "never report success on
failure" while the tape layer next door already refused every damaged
input with exit 3.

The `head` magic is what makes the two separable: it sits at the start
of the archive region and survives a truncation that takes the trailer.
Startup decides:

| state | behavior |
|---|---|
| no head, no trailer | plain interpreter — unchanged |
| head + valid trailer | extract the bundle, then run the script |
| failure closing an extracted file | **refuse, exit 3** before running the script and report the file and system error |
| head, trailer missing/unreadable | **refuse, exit 3** |
| valid trailer, head absent at its offset | **refuse, exit 3** |
| trailer names a format this binary can't read | **refuse, exit 3** (was: REPL at exit 0) |

Two implementation notes worth knowing before touching this:

- The head magic is stored in the runtime **XOR-obfuscated**, so its
  plaintext never appears in the image's rodata. Without that, every
  plain `eigenscript` start would find the constant inside itself and
  declare itself a damaged bundle.
- Finding the head without a trailer needs a linear scan, so that scan
  runs **only** when startup would otherwise open the REPL (no script
  argument). `eigenscript script.eigs` — the hot path and every suite
  invocation — pays nothing. The consequence is that a damaged bundle
  invoked *with* arguments still behaves as an interpreter; the shipped
  form (`./myapp`) is the case that matters.

A torn archive (misparsing entry headers) refuses with exit 3 rather
than running garbage. There are no per-entry checksums — a flipped bit
inside one file's *data* is out of scope for fmt 1; the attached tape
still self-identifies via its own `V` header. Re-bundling from a bundle
copies only the runtime image, so archives don't accrete.

## The native-speed tier of the same story

`--bundle` ships at VM speed today. The **AOT compiler in the sibling
`ouroboros` repo** (transpile-to-C, the VM as its byte-exact oracle) is
the native-speed tier of the same deliverable: compile the script to a
real native binary instead of carrying the interpreter. Same
single-file story, ~10–60× faster on numeric code — use it when the
bundle's job is performance rather than reproduction.
