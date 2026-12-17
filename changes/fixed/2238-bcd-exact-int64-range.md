- `examples/support/bcd.eigs`: `to_bcd` and `from_bcd` now use exact int64 arithmetic and return ints, so every value the
  packing can hold round-trips exactly; 14 digits used to come back as `99999999999998.0` with no error. The
  stated range replaces "any width": the packed value must be a non-negative int64, so `to_bcd` takes 0
  through 7999999999999999 and raises its own error above that instead of `integer overflow in '*'`, and
  `from_bcd` takes 0 through 0x7999999999999999. An integral float input is accepted up to 2^53 − 1; above
  that `from_bcd` raises instead of decoding a float that may already have been rounded. (#2238)
