- Canceling a drag with `release_drag` now clears `dragging` immediately
  on sliders, knobs, scrollbars and splitters without calling `on_change`.
  Keyboard edits after cancellation are separate from the drag (#3376).
