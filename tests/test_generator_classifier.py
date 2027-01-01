"""Generator worker budgets and fail-closed sanitizer diagnostics."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

import generic_ops_gen as ops
from sanitizer_diagnostic import hard_diagnostic


class OperatorWorkerTest(unittest.TestCase):
    def test_visible_cgroup_limits(self):
        with tempfile.TemporaryDirectory() as directory:
            membership = Path(directory) / "cgroup"
            root = Path(directory) / "mount"
            leaf = root / "parent" / "job"
            leaf.mkdir(parents=True)
            self.assertIsNone(ops.job_limit(membership, root))
            membership.write_text("1:cpu:/job\n0::/parent/job\n")
            (leaf / "memory.max").write_text("max\n")
            self.assertIsNone(ops.job_limit(membership, root))
            (leaf / "memory.high").write_text("1800\n")
            (root / "memory.max").write_text("1650\n")
            self.assertEqual(ops.job_limit(membership, root), 1650)
            (leaf.parent / "memory.high").write_text("1200\n")
            self.assertEqual(ops.job_limit(membership, root), 1200)
            (leaf / "memory.max").write_text("0\n")
            self.assertEqual(ops.job_limit(membership, root), 0)
            membership.write_text("0::/\n")
            self.assertEqual(ops.job_limit(membership, root), 1650)
            (root.parent / "memory.high").write_text("1\n")
            membership.write_text("0::/../hidden\n")
            self.assertEqual(ops.job_limit(membership, root), 1650)
            membership.write_text("1:memory:/parent/job\n")
            self.assertIsNone(ops.job_limit(membership, root))

    def test_pool_size_and_full_population(self):
        mib = 1024 * 1024
        # Exercise the actual executor with tiny substitutes for the VM
        # and its source. Reducing concurrency must keep every task.
        for sanitized, host, job, workers in (
                (False, 8192, 1200, 1), (False, 8192, 1650, 2),
                (False, 8192, None, 3), (False, 900, None, 1),
                (False, None, 1200, 1), (False, None, None, 3),
                (True, 8192, 4000, 1), (True, 6200, None, 2),
                (True, 8192, None, 3), (True, None, 8192, 1),
                (True, None, None, 1)):
            with self.subTest(sanitized=sanitized, host=host, job=job):
                with patch.object(ops, "sanitizer_build", return_value=sanitized), \
                     patch.object(ops, "mem_available", return_value=host and host * mib), \
                     patch.object(ops, "job_limit", return_value=job and job * mib), \
                     patch.object(ops, "program", return_value=""), \
                     patch.object(ops, "run", return_value="") as run, \
                     patch.object(ops, "ThreadPoolExecutor", wraps=ops.ThreadPoolExecutor) as pool:
                    result = ops.collect("fixture")
                pool.assert_called_once_with(max_workers=workers)
                expected = [(shape, state) for shape in ("module", "fn", "loop")
                            for state in ("unset", "0", "1")]
                self.assertCountEqual([call.args[1:3] for call in run.call_args_list], expected)
                self.assertCountEqual(result["refs"], (f"{s}/{k}" for s, k in expected))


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
