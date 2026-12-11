- `gfx_text_ink` reports the bounds of text drawn with the active bitmap or
  TrueType font at the supplied drawing origin, which defaults to `(0, 0)`.
  UI widgets keep whole text at a clip edge when its ink fits.
  Short labels draw their line only when its ink fits vertically (#2695, #2677).
