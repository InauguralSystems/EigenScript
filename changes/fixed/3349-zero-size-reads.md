- `read_text`, `read_bytes` and `read_bytes_buf` now read regular files that
  report a size of zero, such as Linux’s `/proc/self/status`, to EOF under
  the existing byte caps. Truly empty files still return empty values (#3349).
