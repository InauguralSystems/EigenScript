"""A broken classifier must fail the generator even for a successful child."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

from sanitizer_diagnostic import hard_diagnostic


class GeneratorClassifierTest(unittest.TestCase):
    def test_classifications(self):
        self.assertFalse(hard_diagnostic("CASE_DONE\n"))
        self.assertFalse(hard_diagnostic(b"ERROR: LeakSanitizer: detected memory leaks\n"))
        self.assertTrue(hard_diagnostic("a.c:1: runtime error: planted\n"))

    def test_broken_classifier(self):
        with tempfile.TemporaryDirectory() as temp:
            tests = Path(temp).resolve() / "tests"
            tests.mkdir()
            origin = Path(__file__).resolve().parent
            binary = tests / "child"
            binary.write_text("#!/bin/sh\necho CASE_DONE\n")
            binary.chmod(0o755)
            commands = {
                "generic_ops_gen.py": ["--write", str(binary)],
                "tensor_builtin_gaps_2517.py": [],
                "test_2521_cluster.py": [str(binary)],
            }
            for name in ["sanitizer_diagnostic.py", *commands]:
                shutil.copyfile(origin / name, tests / name)

            classifier = tests / "lsan_classify.sh"
            for mode in ("missing", "bad status"):
                if mode == "bad status":
                    classifier.write_text(
                        "lsan_classify() { echo 'planted classifier error' >&2; return 7; }\n")
                for name, args in commands.items():
                    with self.subTest(generator=name, mode=mode):
                        result = subprocess.run(
                            [sys.executable, str(tests / name), *args],
                            env=dict(os.environ, EIGS=str(binary)),
                            capture_output=True, text=True)
                        self.assertNotEqual(result.returncode, 0, result.stdout)
                        self.assertIn(f"sanitizer classifier {classifier} failed", result.stderr)
                        if mode == "bad status":
                            self.assertIn("planted classifier error", result.stderr)
                            self.assertIn("7", result.stderr)


if __name__ == "__main__":
    unittest.main()
