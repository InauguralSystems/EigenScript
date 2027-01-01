- `exec_capture` raises `io` if stdout exceeds 10 MiB. Its three-part
  form accepts a limit up to 512 MiB. The test runner reports the affected
  file and continues with the others. Capture and stdin redirection also
  work when the host starts with stdin or stdout closed (#3287).
