'use strict';
const assert = require('node:assert/strict');
const path = require('node:path');
const dist = path.resolve(process.argv[2] || 'web/dist');
const createModule = require(path.join(dist, 'eigs.js'));

async function check() {
  const out = [], err = [];
  const module = await createModule({
    print: s => out.push(s),
    printErr: s => err.push(s),
    locateFile: file => path.join(dist, file),
  });
  // Filesystem resolution prefers a local module. Only the provider
  // can select the stdlib over this shadow on the first import.
  const run = module.cwrap('eigs_run_source', 'number', ['string']);
  const rc = run(`write_text of ["math.eigs", "shadow is 1"]
import math
print of (math.gcd of [42, 30])
import engineering
print of (engineering.power_spectrum of ([[3, 4]]))
import complex
print of (complex.mag2 of ([5, 12]))`);
  assert.deepEqual(err, []);
  assert.equal(rc, 0);
  assert.deepEqual(out, ['6', '[25]', '169']);
  console.log('PASS: provider precedence, nested import, load_file and cached import');
}
check().catch(error => { console.error(error); process.exitCode = 1; });
