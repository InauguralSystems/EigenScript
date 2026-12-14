Implicit integer narrowing is now a compile error over the float-to-int census
units (`tools/int_narrowing_check.py`, clang `-Wshorten-64-to-32` and
`-Wimplicit-int-conversion`). The 19 sites it found are fixed by a wider type
where one was available, and otherwise go through `EIGS_NARROW`
(`src/int_narrow.h`), which refuses a value that does not fit. `-Wsign-conversion`
is not enabled (#2639).
