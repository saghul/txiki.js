import assert from 'tjs:assert';

import { helper, runTjs } from './helpers/preload/spawn.js';

async function testThrowingPreload() {
    const { status, stdout, stderr } = await runTjs([ '--preload', helper('throw.js'), 'run', helper('print-count.js') ]);

    assert.ok(status.exit_status !== 0, 'a throwing preload fails the process');
    assert.ok(stderr.includes('preload failed'), `the preload's error is reported, stderr: ${stderr}`);
    assert.eq(stdout, '', 'the program did not run');
}

async function testMissingPreload() {
    const missing = helper('does-not-exist.js');
    const { status, stdout, stderr } = await runTjs([ '--preload', missing, 'run', helper('print-count.js') ]);

    assert.ok(status.exit_status !== 0, 'a missing preload fails the process');
    assert.ok(stderr.includes('does-not-exist.js'), `the missing file is named, stderr: ${stderr}`);
    assert.eq(stdout, '', 'the program did not run');
}

await testThrowingPreload();
await testMissingPreload();
