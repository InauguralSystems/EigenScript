- Observer thresholds and the window are fixed. Replay and stepping reject
  former observer configuration records (`O`), including `cfg` and `win`.
  Re-record old tapes. The entropy threshold returned by
  `get_observer_thresholds` is `0.1` (#1758, #1688).
