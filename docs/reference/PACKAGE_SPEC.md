# EigenScript packages — implemented behavior

This is the contract for `eigenscript --pkg` and package imports.
See [PACKAGE_DESIGN.md](../explanation/PACKAGE_DESIGN.md) for proposed features such
as solving dependency versions, a registry and package signing.

## Model

The package manager checks out each Git repository at a pinned commit
in `eigs_modules/<leaf>/`. **No dependency code runs at install time.**
A program can execute that code later with `import` or `load_file`.

`import <name>` looks for `eigs_modules/<leaf>/<leaf>.eigs` by directory
convention. When this search finds a package, the runtime checks the
package's own `eigs.json` before running its code.

## Files

| File | Role |
|------|------|
| `eigs.json` | Package `name`, `version`, runtime `deps` and optional development `dev_deps`. Optional `requires` and [`lint.allow`](DIAGNOSTICS.md) fields. |
| `eigs.lock.json` | Commit SHA and tree hash for each resolved dependency, with `"dev": true` for development-only packages. |
| `eigs_modules/<leaf>/` | One directory per dep — a git checkout at the locked commit. |

### Reserved edition key

`eigs.json` reserves `edition` for a positive integer. Pre-1.0 binaries
have no editions. Starting at v1.0.0, [edition 1](SPEC.md#editions) means
the language released at that tag. New projects will stamp the current
edition. An existing manifest without the key selects 1. Without a manifest
the binary uses its newest edition. A newer unsupported edition causes exit
status 3 with the requested number and supported range in the diagnostic.

## Naming

Package identifiers are **always namespaced**: `<owner>/<name>`. Bare
names are rejected — this reserves the namespace at the manifest layer
from day one (no land rush on names like `tensor`). Both parts accept
alphanumerics plus `-`, `_`, `.`; neither may start with `-` or `.`,
and `.`/`..` are reserved.

The on-disk directory and `import <name>` use only the leaf `<name>`.
Installation rejects packages such as `alice/math` and `bob/math` in
the same project because both would occupy `eigs_modules/math/`.

## Dependency resolution

Both `deps` and `dev_deps` are JSON objects keyed by `<owner>/<name>`.
Each entry supplies a `git` URL and an optional `tag`. A package name
can appear in only one map per manifest. This also applies when checking
an installed package's own manifest.

```json
{
  "name": "app",
  "version": "0.1.0",
  "deps": {
    "InauguralSystems/mypkg": {"git": "https://github.com/InauguralSystems/eigs-package-template"}
  },
  "dev_deps": {
    "InauguralSystems/gfx_testkit": {"git": "https://github.com/InauguralSystems/eigs-gfx-testkit"}
  }
}
```

By default, `install` and `verify` start with both maps in the project
manifest. With `--no-dev`, they start with only `deps`. In either case
they follow only `deps` in each dependency's manifest. A dependency's
own `dev_deps` are never inherited.

The installer stages direct and transitive packages together in a flat
tree. When a package's own `eigs.json` is directly under
`<project>/eigs_modules/<leaf>/` and `<project>/eigs.json` exists,
the package search includes a final lookup in the project's
`eigs_modules/`. This lets installed packages import their siblings
without changing the root for relative file paths.

If the application and a test helper both depend on the same library,
the library is installed once and stays available with `--no-dev`.
Only packages reachable exclusively through development dependencies
get the `"dev": true` lock marker. Installing with `--no-dev` preserves
existing development pins in the lockfile. When the project declares
development dependencies, this partial install keeps skipped pins marked
as development entries until a full install can drop unused ones.

Each package has **one commit per project**. For a transitive dependency,
the installer uses the requiring package's committed lockfile pin when
present. Otherwise it reuses the project's lock entry for a matching
Git URL and tag, or resolves the requested ref. Different refs can share
a checkout if they resolve to the same commit. The lock entry records
the other matching Git URLs and tags in `aliases` so a later install
can reuse the commit even if one of those tags moves. Conflicting pins fail
installation with both requiring packages and both commits in the error.
Dependency cycles also fail installation.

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
eigenscript --pkg add [--dev] <owner>/<name> <git-url> [tag]
eigenscript --pkg install [--no-dev]
eigenscript --pkg update [<owner>/<name>]
eigenscript --pkg verify [--no-dev]
eigenscript --pkg check <name> <directory>
eigenscript --pkg list
eigenscript --pkg help
```

- **add** — clones `<git-url>` at `[tag]` (default branch if omitted)
  into `eigs_modules/<name>/`, records the resolved commit + tree hash
  in `eigs.lock.json`, and writes the dep into `eigs.json`. An omitted
  tag is **recorded as omitted** — no `"tag"` key — and the clone runs
  without `--branch`, so git picks the remote's own default. The
  manifest carries the *requested* ref; the lockfile carries the
  *resolved* commit, which is what makes the install reproducible.
  `add --dev` writes to `dev_deps`, moving an existing entry out of
  `deps`. Plain `add` puts new packages in `deps` and updates existing
  packages in their current map. To promote a development dependency,
  move its entry to `deps` in `eigs.json` and run `install`.
- **install** — reproduces `eigs_modules/` from manifest + lockfile.
  It checks the runtime requirements of every staged dependency at the
  selected commit before activating the new tree. An incompatible
  package leaves the previous tree and lockfile intact.
- **update** — re-resolves and locks a named direct dependency or all
  direct dependencies in both maps. Development entries keep their marker.
- **verify** — checks installed packages against the running binary and
  their trees against the lockfile. Reports missing or modified checkouts.
- **check** — checks a single manifest without cloning or importing.
  For example, `eigenscript --pkg check webclient .` checks a
  package from its source directory. The name identifies it in diagnostics.
- **list** — shows direct dependencies and marks development entries
  with `[dev]`.
- **help** — prints command usage.

`add` and `update` fetch direct dependencies without checking runtime
requirements. Run `install` afterwards to refresh transitive dependencies
and check compatibility, then `verify` to check the installed trees.

## Integrity

The lockfile pins a **commit SHA** so moving a tag leaves the selected
commit unchanged on reinstall. `--pkg verify` runs offline. It compares
each checkout's commit and tree hash to the lockfile and checks the
working tree for edits and untracked files. Signature verification
remains a [proposal](../explanation/PACKAGE_DESIGN.md).

## Exit codes

Success exits 0. A failed requirement check exits 1.
