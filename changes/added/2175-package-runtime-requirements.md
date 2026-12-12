- Packages can declare a runtime version range and required extensions in
  `eigs.json`. `--pkg install` checks compatibility before replacing the
  installed tree, `--pkg verify` checks installed packages, and `import`
  raises `io` before executing an incompatible package. Use `--pkg check`
  to check one manifest (#2175, #1159).
