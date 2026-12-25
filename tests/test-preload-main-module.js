import assert from 'tjs:assert';

import { helper, runTjs } from './helpers/preload/spawn.js';

// The program stays the main module: a preload has import.meta.main false and
// the 'load' event fires once, after the program has run.
const { status, stdout, stderr } = await runTjs([
    '--preload', helper('main-check.js'),
    'run', helper('print-main.js'),
]);

assert.eq(status.exit_status, 0, `process should exit cleanly, stderr: ${stderr}`);
assert.eq(stdout, 'preload main: false\nentry main: true\nload\n', 'only the program is the main module');
