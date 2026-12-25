import assert from 'tjs:assert';

import { helper, runTjs } from './helpers/preload/spawn.js';

// Preloads run in the order given, each one finishing (top-level await
// included) before the next one and before the program.
const { status, stdout, stderr } = await runTjs([
    '--preload', helper('first.js'),
    '--preload', helper('second.js'),
    'run', helper('print-order.js'),
]);

assert.eq(status.exit_status, 0, `process should exit cleanly, stderr: ${stderr}`);
assert.eq(stdout.trim(), 'first,second', 'preloads ran in order before the program');
