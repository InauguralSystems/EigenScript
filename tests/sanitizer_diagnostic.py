"""Call the suite's three-way sanitizer classifier from Python test drivers."""
from pathlib import Path
import subprocess


def hard_diagnostic(output):
    classifier = Path(__file__).with_name("lsan_classify.sh")
    # Return the verdict on stdout: a shell that cannot source the classifier
    # can itself exit 2, which is also the classifier's "no report" verdict.
    script = '''. "$1" || exit 3
output=$(cat) || exit 3
lsan_classify "$output"
printf '%s\\n' "$?"
'''
    result = subprocess.run(
        ["sh", "-c", script, "classify", str(classifier)],
        input=output.encode() if isinstance(output, str) else output,
        stdout=subprocess.PIPE)
    # Inherit stderr so source errors and the classifier's own diagnostics
    # reach the suite log.
    if result.returncode or result.stdout not in (b"0\n", b"1\n", b"2\n"):
        raise SystemExit(f"sanitizer classifier {classifier} failed "
                         f"(shell exit {result.returncode}, verdict {result.stdout!r})")
    return result.stdout == b"1\n"
