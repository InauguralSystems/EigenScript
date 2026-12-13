- `--pkg install` now installs and locks transitive dependencies in the
  project's flat `eigs_modules/` tree, where installed packages can import
  their dependencies. It reports conflicting commit pins, dependency cycles
  and package names that would share a directory (#2176).
