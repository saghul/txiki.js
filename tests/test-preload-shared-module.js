import assert from 'tjs:assert';

import { helper, runTjs } from './helpers/preload/spawn.js';

// A preload is an ordinary module: when the program imports it too, it is
// not evaluated a second time.
const { status, stdout, stderr } = await runTjs([
    '--preload', helper('counter.js'),
    'run', helper('imports-counter.js'),
]);

assert.eq(status.exit_status, 0, `process should exit cleanly, stderr: ${stderr}`);
assert.eq(stdout.trim(), '1', 'the preload was evaluated once');
