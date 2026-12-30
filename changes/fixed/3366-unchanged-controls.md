- Spinbox buttons and arrow keys on sliders, vertical sliders and knobs
  now call `on_change` only when the value changes. Choosing the current
  dropdown entry again closes the list without calling `on_change` (#3366).
