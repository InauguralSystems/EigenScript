# EigenScript packages — implemented behavior

This is the contract for `eigenscript --pkg` and package imports.
See [PACKAGE_DESIGN.md](PACKAGE_DESIGN.md) for proposed features such
as solving dependency versions, a registry and package signing.

## Model

Vendoring-first. A dependency is a git repository, checked out at a
pinned commit into `eigs_modules/<leaf>/`. The tool is the only thing
that touches the network; **no dependency code runs at install time** —
install is `git clone --depth 1` + checkout + hash, and only a later
`import` actually executes any of it.

`import <name>` looks for `eigs_modules/<leaf>/<leaf>.eigs` by directory
convention. When this search finds a package, the runtime checks the
package's own `eigs.json` before running its code.

## Files

| File | Role |
|------|------|
| `eigs.json` | Package `name`, `version`, and `deps` keyed by `<owner>/<name>`. Optional `requires` and [`lint.allow`](DIAGNOSTICS.md) fields. |
| `eigs.lock.json` | Resolved commit SHAs + content hashes for each dep. |
| `eigs_modules/<leaf>/` | One directory per dep — a git checkout at the locked commit. |

## Naming

Package identifiers are **always namespaced**: `<owner>/<name>`. Bare
names are rejected — this reserves the namespace at the manifest layer
from day one (no land rush on names like `tensor`). Both parts accept
alphanumerics plus `-`, `_`, `.`; neither may start with `-` or `.`,
and `.`/`..` are reserved.

The on-disk directory and the user-visible `import <name>` form stay
**flat** (just the leaf `<name>`). Consequence and current limitation:
two packages that share a leaf name cannot coexist yet. Disk-level
nesting + scoped imports can be added later without breaking any
existing manifest.

## Runtime requirements

Declare what a package needs in the `eigs.json` at the root of its own
repository. For example, this package uses HTTP on EigenScript 0.48.0
or later in the 0.x series.

```json
{
  "name": "webclient",
  "version": "0.1.0",
  "deps": {},
  "requires": {
    "eigenscript": ">=0.48.0,<1.0.0",
    "capabilities": ["http"]
  }
}
```

Both keys inside `requires` are optional. Unknown keys are errors.
`"requires": ["http"]` is shorthand for
`"requires": {"capabilities": ["http"]}`. A missing manifest, a manifest
without `requires`, `"requires": []` and `"requires": {}` impose no
requirements. A present manifest must decode to a JSON object.

- **`eigenscript`** compares the running binary's `--version` with a
  numeric `major.minor.patch` triple. Use decimal components without
  leading zeros. A bare version or `=` means exact equality. The other
  operators are `>`, `>=`, `<` and `<=`. Separate comparisons with commas
  to require all of them. Spaces around comparisons are allowed.
  This field never changes the package version selected by the lockfile.
- **`capabilities`** lists the extensions that must all be compiled into
  the running binary. Use the case-sensitive names below. Unknown
  capabilities fail the check. The check uses the binary's build flags. For
  example, a `gfx` check can succeed even on a host without SDL2, which
  the runtime loads only when needed.

| Capability | Build that includes it |
|---|---|
| `gfx`, `audio` | `make gfx` (the default hosted build) |
| `http`, `net` | `make server` |
| `db` | `make server-db` |
| `zlib` | `make zlib` |

On a mismatch, `install` and `verify` exit nonzero. Each diagnostic names
the package and unmet requirement, reports the running version and
capabilities, and gives a build target for a missing known extension.
For the example above, `import webclient` on a build without HTTP raises
a catchable `io` error before any package code runs, even if the program
never calls an HTTP function. The check applies only to imports found
by the `eigs_modules` walk.

## Subcommands

```
eigenscript --pkg add <owner>/<name> <git-url> [tag]   add to manifest + clone + lock
eigenscript --pkg install                              reproduce eigs_modules/ from the lockfile
eigenscript --pkg update [<owner>/<name>]              re-resolve a tag and re-lock (all deps, or one)
eigenscript --pkg verify                               re-hash trees against the lockfile
eigenscript --pkg check <name> <manifest-path>         check one package's runtime requirements
eigenscript --pkg list                                 print installed deps
eigenscript --pkg help                                 print usage
```

- **add** — clones `<git-url>` at `[tag]` (default branch if omitted)
  into `eigs_modules/<name>/`, records the resolved commit + tree hash
  in `eigs.lock.json`, and writes the dep into `eigs.json`. An omitted
  tag is **recorded as omitted** — no `"tag"` key — and the clone runs
  without `--branch`, so git picks the remote's own default. The
  manifest carries the *requested* ref; the lockfile carries the
  *resolved* commit, which is what makes the install reproducible.
  (Before #879 an omitted tag was written as the literal `"main"`
  before the clone was attempted, which failed outright on any
  `master`/`trunk`/`develop` remote and left a manifest `install` could
  never recover.)
- **install** — reproduces `eigs_modules/` from manifest + lockfile.
  It checks the runtime requirements of every staged dependency at the
  selected commit before activating the new tree. An incompatible
  package leaves the previous tree and lockfile intact.
- **update** — re-resolves the tag to its current commit and re-locks
  (all deps, or just the named one).
- **verify** — checks installed packages against the running binary and
  their trees against the lockfile. Reports missing or modified checkouts.
- **check** — checks a single manifest without cloning or importing.
  For example, `eigenscript --pkg check webclient ./eigs.json` checks a
  package from its source directory. The name identifies it in diagnostics.

`add` and `update` select and fetch dependencies without checking runtime
requirements. Run `verify` to check those checkouts.

## Integrity

The lockfile pins a **commit SHA**, not a tag, so a force-pushed tag
can't sneak a different tree past `--pkg install`. `--pkg verify`
re-hashes the working tree against the recorded content hash, catching
post-install tampering. Both checks are local — there is no signature
verification yet (that is a [PACKAGE_DESIGN.md](PACKAGE_DESIGN.md) item).

## Exit codes

Success exits 0. A failed requirement check exits 1.
