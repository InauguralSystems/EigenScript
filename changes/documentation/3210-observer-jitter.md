- Document the numeric observer's jitter checks for modulated steps.
  Outside the half-mean exclusion (|ρ−1| < 1e-6), sampled decay through
  r = 0.96 with m ≤ 0.85 never reads `diverging`. Sampled growth with
  ρ ≥ 1+1e-6 reads `diverging` and cannot settle. The band 0.96 < r < 1
  permits flips. Deep modulation falls outside the guarantee.
