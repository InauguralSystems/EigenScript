# Cost of correctly rounded binary64 kernels

All three groups exceed the instruction-count noise floor on these workloads.
Keep the [math-library boundary](../../docs/reference/TRACE.md) for all three.
The result applies to this implementation and build. A different kernel or
integration can rerun the same experiment.

Each workload accumulates 20,000 samples with x = i / 20001 for i from
1 through 20000. This keeps every call in its ordinary finite domain.
The binary calls use 1.25 as their second argument. No workload prints time.
Each arm ran three times, interleaved, with identical counts within each arm.

| Group | glibc Ir | CORE-MATH Ir | Change | glibc modeled cycles | CORE-MATH modeled cycles | Change |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| sin cos tan | 100946313 | 102832717 | +1.869% | 149188790 | 151010155 | +1.221% |
| exp expm1 log log1p log2 log10 pow | 198004231 | 202797426 | +2.421% | 292959704 | 301033173 | +2.756% |
| asin acos atan atan2 | 133789186 | 134682201 | +0.667% | 197381228 | 197468306 | +0.044% |

The [instrument register](../../docs/internals/INSTRUMENTS.md) records
0.027064% worst A/A spread for Cachegrind Ir and 0.0004% for deterministic
CodSpeed rows. Those are reference populations. The local A/A spread here
was zero. We count whole-process Callgrind Ir and separately apply the
CodSpeed formula to the same profile. The latter is a local estimate.
Cache placement can affect it. These runs do not measure wall time or
use the hosted CodSpeed runner.

## Reproduce on Linux x86-64 with FMA3

Measured on EigenScript 3b85ab8425e809e35a68a3535d20d3f0926ec768,
GCC 14.2.0, glibc 2.41 and Valgrind 3.24.0. Run from the repository root.

```sh
git clone https://gitlab.inria.fr/core-math/core-math.git ../core-math
git -C ../core-math checkout 1e565eaea4262f82dfeb4b3f506328c56e9098bc
bash reports/core_math/measure.sh ../core-math
```

The script links the same release objects twice. GNU objcopy redirects
each group's external calls to cr_* in the candidate only. This covers
internal runtime calls too. Each group is independent. Compiling just
the kernels with hardware FMA avoids charging software emulation to
the candidate. This does not establish portability to CPUs without FMA.
The scripts leave the release executable unchanged.

## Accuracy experiment

With MPFR and GMP development headers installed, run the following in Bash.
Only the test programs link MPFR. The upstream worst-case files include
the ARITH trig cases. The second check samples finite binary64 bit patterns
with xorshift64 and checks coverage of every finite exponent field. Domain
errors count as matching when both results are NaN. The first million
results are saved in native binary64 format for separate byte comparisons.

```bash
set -eu
core=$(realpath ../core-math)
out=$(mktemp -d)
for f in sin cos tan exp expm1 log log1p log2 log10 pow asin acos atan atan2; do
    (cd "$core" && CFLAGS="-O3 -mfma -ffp-contract=off" ./check.sh --worst --rndn "$f")
    args=()
    case $f in pow|atan2) args=(-DBINARY) ;; esac
    gcc -O3 -mfma -ffp-contract=off -fPIC -c "$core/src/binary64/$f/$f.c" -o "$out/$f.o"
    gcc -O3 -DFUNCTION="$f" "${args[@]}" reports/core_math/random.c "$out/$f.o" \
        -lmpfr -lm -o "$out/$f"
    "$out/$f" > "$out/$f.bin"
done
```

On Linux, the 14 candidate kernels had zero mismatches in 12,978,226
upstream checks and 10,000,000 random inputs per function. Each random
stream included 4,906,137 first arguments with magnitude above 1.6 million.
These results cover the isolated kernels. Cross-build identity and tape
replay require an integrated candidate that passes the cost test.
