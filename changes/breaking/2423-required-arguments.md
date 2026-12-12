- Functions with two or more parameters raise a catchable `value` error
  when a required argument is missing (#2423). Declare formerly omitted
  parameters with `is null` to preserve their old value. Lint `W026`
  detects short calls to known same-file functions.
