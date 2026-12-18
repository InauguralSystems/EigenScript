- Numeric observers recognize alternating runaways, no longer report
  contracting swings or damped sinusoids as `oscillating` (they tend to a
  limit), reject spurious divergence on modulated decays, and let irregular
  float noise settle within tolerance (#1751, #1753, #1755, #1891, #1580).
