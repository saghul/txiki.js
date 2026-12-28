// Shared body of the test-*-cookie-jar-runtime-home.js tests.

import assert from 'tjs:assert';
import path from 'tjs:path';

async function readJar(home) {
    try {
        return new TextDecoder().decode(await tjs.readFile(path.join(home, 'cookies.txt')));
    } catch (_) {
        return '';
    }
}

export async function runCookieJarRuntimeHomeTest(who) {
    const startHome = await tjs.makeTempDir('tjs-cookie-jar-XXXXXX');
    const newHome = await tjs.makeTempDir('tjs-cookie-jar-XXXXXX');

    try {
        const args = [
            tjs.exePath,
            'run',
            path.join(import.meta.dirname, 'cookie-jar-runtime-home.js'),
            who,
            await tjs.realPath(newHome),
        ];
        const proc = tjs.spawn(args, {
            stdout: 'ignore',
            stderr: 'pipe',
            env: { ...tjs.env, TJS_HOME: startHome },
        });
        const [ status, stderr ] = await Promise.all([ proc.wait(), proc.stderr.text() ]);

        assert.eq(status.exit_status, 0, `child exited non-zero: ${stderr}`);

        assert.ok((await readJar(newHome)).includes('kept\tk1'), 'the cookie is in the jar of the new TJS_HOME');
        assert.eq(await readJar(startHome), '', 'the TJS_HOME the process started with has no jar');
    } finally {
        await tjs.remove(startHome);
        await tjs.remove(newHome);
    }
}
