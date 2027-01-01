- `read_text`, `read_bytes`, `read_bytes_buf`, `md5_file`, and `read_line`
  now raise a catchable `io` error if a read fails, even after a partial
  transfer. Replay preserves the error. Clean EOF is unchanged. (#3285)
