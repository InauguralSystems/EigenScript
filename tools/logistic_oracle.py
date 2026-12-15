"""Independent float64 reference for the logistic sweep, keyed by hundredths."""
import math
import sys
from collections import Counter


def exponent(r):
    x = 0.2
    for _ in range(2000):
        x = r * x * (1 - x)
    total = 0.0
    for _ in range(20000):
        slope = abs(r * (1 - 2 * x))
        if slope == 0:
            return -math.inf
        total += math.log(slope)
        x = r * x * (1 - x)
    return total / 20000


def reference():
    for i in range(300, 401):
        value = exponent(i / 100)
        yield i, value, None if abs(value) < 0.05 else value > 0


if __name__ == "__main__":
    rows = list(reference())
    for i, value, verdict in rows:
        print(f"{i / 100:.2f} {value:+.8f} {verdict}")
    if Counter(v for _, _, v in rows) != {None: 11, False: 52, True: 38}:
        sys.exit("unexpected Lyapunov split")
    if [i for i, _, v in rows if v is None] != [
        300, 301, 302, 343, 344, 345, 354, 357, 363, 384, 385
    ]:
        sys.exit("unexpected ambiguous band")
