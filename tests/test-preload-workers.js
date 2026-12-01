import assert from 'tjs:assert';

import { helper, runTjs } from './helpers/preload/spawn.js';

// Workers, including ones started from a Blob URL or from another Worker, run
// the preloads to completion before their own script.
const { status, stdout, stderr } = await runTjs([
    '--preload', helper('counter.js'),
    'run', helper('workers.js'),
]);

assert.eq(status.exit_status, 0, `process should exit cleanly, stderr: ${stderr}`);
assert.eq(stdout.trim(), '[1,1,1]', 'every worker ran the preload once before its script');
