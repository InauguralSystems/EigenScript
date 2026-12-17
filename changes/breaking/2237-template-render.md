- The template helper now lives in `tests/fixtures/template.eigs`. Its single-value
  helper is `template_fill`, so loading the fixture leaves the builtin `fill` intact.
  Rendering continues past 100,000 placeholders (#2237).
