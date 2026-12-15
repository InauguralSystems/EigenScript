"""Run with python tools/provenance_test.py in a full clone."""
from contextlib import redirect_stdout
import io
import unittest
from unittest.mock import patch

import provenance as audit


class Inventory(unittest.TestCase):
    def test_boundary_and_blame_content(self):
        data = (b"author-time 1782950399\n\tauthor-time 1782950400\n"
                b"author-time 1782950400\n\told?\n"
                b"author-time 1782950399\n\t\n")
        with patch.object(audit, "git", return_value=data):
            self.assertEqual(list(audit.old_lines("HEAD", "example")), [1, 3])

    def test_macro_in_dispatch(self):
        source = b"""int *run(int a,
         int b) {
#define STEP() do { \\
    if (a) { b++; } \\
} while (0)
    STEP();
    return 0; /* never */
}
const char *label = "always";
"""
        functions, comments = audit.regions(source)
        self.assertEqual(functions, dict.fromkeys(range(1, 9), "run@1"))
        self.assertEqual(comments, {7: b"/* never */"})

    def test_overlapping_categories(self):
        self.assertEqual(list(audit.ranks("src/jit_smoke.c", b"assert(p);",
                                          b"/* always 1 */")),
                         ["2-claim", "4-doc-number", "3-output"])
        self.assertEqual(list(audit.ranges([2, 3, 5, 7, 8])), ["2-3", "5", "7-8"])

    def test_directive_and_wrapper_ranks(self):
        source = b"""#define LABEL "/* never */"
#define SIZE 32 /* always a power
                   of 2 */
int use(void) { return SIZE; }
"""
        functions, comments = audit.regions(source)
        self.assertNotIn(1, comments)
        self.assertIn("2-claim", audit.ranks("src/a.h", b"", comments[2]))
        self.assertIn("4-doc-number", audit.ranks("src/a.h", b"", comments[3]))
        self.assertEqual(functions[4], "use@4")
        for call in (b"xmalloc(", b"xcalloc(", b"xrealloc(", b"xstrdup(", b"eigs_strdup("):
            self.assertIn("1-ownership", audit.ranks("src/a.c", call, b""))

    def test_partition(self):
        rev = audit.git("rev-parse", "HEAD").decode().strip()
        output = io.StringIO()
        with redirect_stdout(output):
            audit.inventory(rev)
        files = {}
        functions = audit.defaultdict(list)
        for row in output.getvalue().splitlines()[1:]:
            group, path, _, count, spans = row.split("\t")
            lines = []
            for span in filter(None, spans.split(",")):
                ends = span.split("-")
                lines.extend(range(int(ends[0]), int(ends[-1]) + 1))
            self.assertEqual(len(lines), int(count))
            if group == "file":
                files[path] = lines
            if group == "function":
                functions[path].extend(lines)
        self.assertIn("src/jit.c", files)
        for path, lines in files.items():
            self.assertEqual(lines, sorted(functions[path]), path)


if __name__ == "__main__":
    unittest.main()
