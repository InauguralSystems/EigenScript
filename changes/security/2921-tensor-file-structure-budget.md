- `tensor_save` and `tensor_load` now raise `limit` if a matrix exceeds 100,000 rows
  or its nested lists would require more than 128 MiB. This includes existing
  files, even with a single column. Split larger matrices into smaller files
  before upgrading.
