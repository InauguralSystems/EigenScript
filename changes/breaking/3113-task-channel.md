- An uncaught main error stops cooperative workers immediately and reaches
  the embedding host. All task and channel consumers reject untagged values
  with `type_mismatch`. Save main's `task_self` result to address its mailbox.
  Changing a channel's visible fields cannot redirect it.
