"""Read the gate registry for selection, enrolment and shard calibration."""
import json
import os
from pathlib import Path
import runpy
import shlex
from typing import NamedTuple


# The driver runs with -I. Resolve the probe implementation from the
# checkout without adding the entire tools directory to the import path.
probes = runpy.run_path('tools/host_probes.py')


class Row(NamedTuple):
    source: str
    triggers: str
    command: str
    pins: list
    requires: tuple


def read_registry():
    directory = Path('tools/selftests.d')
    if Path('tools/selftests.txt').exists():
        raise ValueError('obsolete tools/selftests.txt: move each row into tools/selftests.d/')
    for path in sorted(directory.iterdir(), key=os.fsencode):
        if path.name == 'README.md':
            continue
        if path.suffix != '.txt' or path.is_symlink() or not path.is_file():
            raise ValueError(f'{path}: expected a regular .txt file')
        rows = [(n, line) for n, line in enumerate(path.read_text().splitlines(), 1)
                if line.strip() and not line.startswith('#')]
        if len(rows) != 1:
            raise ValueError(f'{path}: expected exactly one self-test row, got {len(rows)}')
        n, line = rows[0]
        source = f'{path}:{n}'
        fields = [s.strip() for s in line.split(' | ')]
        if not fields[-1].startswith('requires: '):
            raise ValueError(f'{source}: missing requires: declaration (use requires: none for base only)')
        names = fields.pop()[len('requires: '):].split()
        if names == ['none']:
            names = []
        unknown = sorted(set(names) - probes['REQUIREMENTS'])
        if unknown:
            raise ValueError(f'{source}: unknown host requirement: {", ".join(unknown)}')
        if len(names) != len(set(names)):
            raise ValueError(f'{source}: duplicate host requirement')
        if len(fields) not in (2, 3) or not all(fields[:2]):
            raise ValueError(f'{source}: expected triggers | command | optional JSON pin | requires: names')
        try:
            pins = json.loads(fields[2]) if len(fields) == 3 and fields[2] not in ('', '-') else []
        except ValueError as exc:
            raise ValueError(f'{source}: {exc}') from exc
        yield Row(source, fields[0], fields[1], pins, tuple(names))


if __name__ == '__main__':
    # Emit the same script edges for ci-step and locally executed rows.
    for row in read_registry():
        for word in shlex.split(row.command):
            if word.startswith(('tools/', 'tests/')) and word.endswith(('.sh', '.py')):
                print('tools/selftests.sh', word, sep='\t')
