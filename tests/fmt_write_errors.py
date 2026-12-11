"""Formatter file and stdout writes under a file-size limit (#2486)."""
import errno
import os
from pathlib import Path
import resource
import signal
import stat
import subprocess
import sys
import tempfile
import unittest


BINARY = Path(sys.argv.pop(1)).resolve()
ORIGINAL = b"x is 1+2\n"
FORMATTED = b"x is 1 + 2\n"


def limit_output_file():
    signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
    resource.setrlimit(resource.RLIMIT_FSIZE, (16, 16))


class FormatterWrites(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.source = Path(scratch.name) / "source.eigs"

    def fmt(self, *options, path=None, stdout=subprocess.PIPE, limited=False):
        return subprocess.run(
            [BINARY, "--fmt", *options, path or self.source],
            stdout=stdout, stderr=subprocess.PIPE, timeout=20,
            env=dict(os.environ, LC_ALL="C"),
            preexec_fn=limit_output_file if limited else None,
        )

    def test_failed_rewrite_preserves_file(self):
        # Exercise both a small buffered write and one larger than stdio's
        # buffer; a failure can first surface while writing or at close.
        for lines in (4, 4096):
            with self.subTest(lines=lines):
                original = ORIGINAL * lines
                self.source.write_bytes(original)
                run = self.fmt("--write", limited=True)
                self.assertGreater(run.returncode, 0, run.stderr)
                self.assertIn(os.fsencode(self.source), run.stderr)
                self.assertIn(os.fsencode(os.strerror(errno.EFBIG)), run.stderr)
                self.assertEqual(self.source.read_bytes(), original)
                self.assertEqual(list(self.source.parent.iterdir()), [self.source])

    def test_failed_stdout(self):
        self.source.write_bytes(ORIGINAL * 4)
        with self.source.with_suffix(".out").open("wb") as output:
            run = self.fmt(stdout=output, limited=True)
        self.assertGreater(run.returncode, 0, run.stderr)
        self.assertIn(os.fsencode(os.strerror(errno.EFBIG)), run.stderr)

    def test_rewrite_preserves_mode_and_follows_symlink(self):
        self.source.write_bytes(ORIGINAL)
        self.source.chmod(0o751)
        link = self.source.with_name("link.eigs")
        link.symlink_to(self.source.name)
        run = self.fmt("--write", path=link)
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertTrue(link.is_symlink())
        self.assertEqual(self.source.read_bytes(), FORMATTED)
        self.assertEqual(stat.S_IMODE(self.source.stat().st_mode), 0o751)

    def test_hard_links_keep_their_identity(self):
        self.source.write_bytes(ORIGINAL)
        alias = self.source.with_name("alias.eigs")
        os.link(self.source, alias)
        run = self.fmt("--write", path=alias)
        self.assertGreater(run.returncode, 0, run.stderr)
        self.assertIn(os.fsencode(alias), run.stderr)
        self.assertTrue(alias.samefile(self.source))
        self.assertEqual(alias.read_bytes(), ORIGINAL)

    def test_read_only_source(self):
        self.source.write_bytes(ORIGINAL)
        self.source.chmod(0o444)
        if os.access(self.source, os.W_OK):
            self.skipTest("process can write a mode-0444 file")
        run = self.fmt("--write")
        self.assertGreater(run.returncode, 0, run.stderr)
        self.assertIn(os.fsencode(self.source), run.stderr)
        self.assertEqual(self.source.read_bytes(), ORIGINAL)

    def test_already_formatted_is_untouched(self):
        self.source.write_bytes(FORMATTED)
        os.utime(self.source, (946684800, 946684800))
        before = self.source.stat()
        run = self.fmt("--write")
        self.assertEqual(run.returncode, 0, run.stderr)
        after = self.source.stat()
        self.assertEqual(after.st_ino, before.st_ino)
        self.assertEqual(after.st_mtime_ns, before.st_mtime_ns)
        self.assertEqual(self.source.read_bytes(), FORMATTED)


if __name__ == "__main__":
    unittest.main()
