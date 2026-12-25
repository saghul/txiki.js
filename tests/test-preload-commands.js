import assert from 'tjs:assert';

import { helper, runTjs } from './helpers/preload/spawn.js';

const preload = [ '--preload', helper('counter.js') ];

async function testEval() {
    const { status, stdout, stderr } = await runTjs([ ...preload, 'eval', 'console.log(globalThis.preloadCount)' ]);

    assert.eq(status.exit_status, 0, `eval should exit cleanly, stderr: ${stderr}`);
    assert.eq(stdout.trim(), '1', 'eval sees the preload');
}

async function testStdin() {
    const { status, stdout, stderr } = await runTjs(preload, { stdin: 'console.log(globalThis.preloadCount)' });

    assert.eq(status.exit_status, 0, `stdin eval should exit cleanly, stderr: ${stderr}`);
    assert.eq(stdout.trim(), '1', 'code read from stdin sees the preload');
}

async function testServe() {
    const proc = tjs.spawn([ tjs.exePath, ...preload, 'serve', '--port', '0', helper('serve.js') ], {
        stdout: 'pipe',
        stderr: 'pipe',
    });

    try {
        const reader = proc.stdout.getReader();
        const decoder = new TextDecoder();
        let buf = '';
        let match;

        while (!match) {
            const { done, value } = await reader.read();

            assert.ok(!done, 'serve should print the address it listens on');
            buf += decoder.decode(value, { stream: true });
            match = buf.match(/Listening on http:\/\/localhost:(\d+)\//);
        }

        const res = await fetch(`http://127.0.0.1:${match[1]}/`);

        assert.eq(await res.text(), '1', 'the served module sees the preload');
    } finally {
        proc.kill();
        await proc.wait();
    }
}

await testEval();
await testStdin();
await testServe();
