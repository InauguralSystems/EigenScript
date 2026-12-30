- Before the first observation of `x`, `trajectory of x` now always reports
  `since` as `null` and `entropy` as `0.0`, matching `where is x`. Observing
  another variable or calling the same function again no longer changes
  these fields (#3319).
