# Observer oracle sources

The documentation moved after these files were frozen. The calibration
check in [judge.py](judge.py) pins their contents, including the citations.

- The `ISCLOSE` source in [corpus.json](corpus.json) cites `docs/PREDICATES.md`.
  See [docs/reference/PREDICATES.md](../../docs/reference/PREDICATES.md#what-each-predicate-is-graded-against-1754)
  for the oracle's grading convention for `converged`.
- The `RTOL` comment in [reference.py](reference.py) cites `docs/SPEC.md`.
  See [docs/reference/SPEC.md](../../docs/reference/SPEC.md#observer-semantics-and-predicates)
  for the `converged` threshold of `abs(r) < 0.001` on relative steps.
