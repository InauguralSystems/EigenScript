- SGD updates now use the same arithmetic for lists and buffers. With
  `EIGS_STRICT` unset or `0`, they accept infinity and NaN in parameter
  and gradient cells and store the IEEE result. The learning rate must
  still be finite (#2444).
