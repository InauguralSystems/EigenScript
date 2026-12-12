Builtins documented only as `name of null` now accept only `null` or `[]`. Other values raise `type_mismatch` before any side effect. Lint warning `W025` catches unexpected literal arguments (#2372).
