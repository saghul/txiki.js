import assert from 'tjs:assert';

import { helper, runTjs } from './helpers/preload/spawn.js';

// A preload that fails in a Worker is reported to the parent's Worker.onerror,
// and the worker's own script does not run.
const { stdout, stderr } = await runTjs([
    '--preload', helper('throw-in-worker.js'),
    'run', helper('worker-onerror.js'),
]);

assert.eq(stdout, 'onerror: preload failed in worker\n', `the parent got the error, stderr: ${stderr}`);
