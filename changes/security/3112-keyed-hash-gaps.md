- Every hash table a runtime string can reach is now keyed with the process's
  SipHash key (#3112). Module namespace writes (`mod[k] is v`), environment
  names, names and constants compiled by `eval`/`sandbox_run`/`vm_run_bytecode`,
  and fetched HTTP response header grouping used the unseeded FNV-1a, so keys
  built to collide made 20,000 namespace writes take about 150 times as long as
  random keys. A `EIGS_TRACE` tape file is created with mode 0600 (an existing
  file is narrowed to 0600), and its `V` header holds an all-zero placeholder
  until the recording closes, so the recorded program cannot read the live key
  from its own tape. A tape on a pipe, or one whose process died first, keeps
  the placeholder and still replays exactly. Embedding hosts can supply the key
  with `eigs_set_hash_key`; the freestanding profile requires it. An entropy
  failure makes `eigs_open`/`eigs_state_new` return NULL and the CLI exit 1
  instead of calling `abort()`.
