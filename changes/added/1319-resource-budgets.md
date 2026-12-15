- Set `EIGS_MAX_HEAP` in bytes to catch excessive live allocation as a
  `limit` error. The program fuzz harness now bounds value growth and waits
  across each input and its workers.
