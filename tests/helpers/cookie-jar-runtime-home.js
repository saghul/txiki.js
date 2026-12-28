// Fixture for test-fetch-cookie-jar-runtime-home.js and
// test-worker-cookie-jar-runtime-home.js.
//
// Runs in a child process with an isolated TJS_HOME, and changes it to the
// directory given as the last argument before making any request. The first
// argument tells who makes the credentialed request: "main" or "worker".

import path from 'tjs:path';

const [ who, newHome ] = tjs.args.slice(-2);

tjs.env.TJS_HOME = newHome;

let worker;

if (who === 'worker') {
    worker = new Worker(path.join(import.meta.dirname, 'cookie-jar-runtime-home-worker.js'));

    // The worker has the parent's jar, whatever TJS_HOME is by the time it's used.
    tjs.env.TJS_HOME = path.join(newHome, 'unused');
}

const server = tjs.serve({
    port: 0,
    listenIp: '127.0.0.1',
    fetch: () => new Response('ok', {
        headers: { 'Set-Cookie': 'kept=k1; Path=/; Expires=Thu, 01 Jan 2099 00:00:00 GMT' },
    }),
});
const url = `http://127.0.0.1:${server.port}/`;

if (worker) {
    const { promise, resolve, reject } = Promise.withResolvers();

    worker.onmessage = resolve;
    worker.onerror = reject;
    worker.postMessage(url);
    await promise;
    worker.terminate();
} else {
    await (await fetch(url, { credentials: 'include' })).text();
}

await server.close();
