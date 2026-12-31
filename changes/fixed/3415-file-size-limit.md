- In the CLI, writes past the process file size limit now raise a catchable
  `io` error. A failed trace recording reports the error and exits with
  status 3. Embedding hosts keep their own SIGXFSZ handling. (#3415)
