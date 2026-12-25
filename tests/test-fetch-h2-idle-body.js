// An idle response body over HTTP/2 must not be cut while the server is
// silent mid-body: lws times out an h2 client connection after its rx
// timeout (15 s) of silence even mid-body, which kills SSE, long-poll and
// streaming responses. The client marks the mux stream immortal once its
// response headers are in, so the body may go idle as long as h1 allows.
//
// The server advertises only "h2" via tls.alpn, so this can never pass over
// HTTP/1.1. The cases run concurrently so they share one h2 connection and
// exercise more than one immortal stream, and stay under the runner's 30 s
// per-test timeout.

import assert from 'tjs:assert';
import cert from './fixtures/server-cert.pem' with { type: 'text' };
import key from './fixtures/server-key.pem' with { type: 'text' };

const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));
const enc = new TextEncoder();
// Above lws's 15 s client rx timeout: the server must go quiet mid-body
// longer than that for the bug to show.
const IDLE_MS = 20000;

const server = tjs.serve({
    port: 0,
    listenIp: '127.0.0.1',
    tls: { cert, key, alpn: [ 'h2' ] },
    fetch: req => {
        if (new URL(req.url).searchParams.has('fast')) {
            return new Response('fast');
        }

        // 'a', then IDLE_MS of silence mid-body, then 'b'.
        let step = 0;
        return new Response(new ReadableStream({
            async pull(controller) {
                if (step === 0) {
                    step = 1;
                    controller.enqueue(enc.encode('a'));
                } else if (step === 1) {
                    step = 2;
                    await sleep(IDLE_MS);
                    // The stream may have been canceled (abort case) while
                    // the server was quiet; enqueue on a closed stream throws.
                    if (controller.desiredSize !== null) {
                        controller.enqueue(enc.encode('b'));
                    }
                } else {
                    controller.close();
                }
            },
        }));
    },
});
const base = `https://127.0.0.1:${server.port}`;

try {
    const t0 = performance.now();

    // 1. The whole idle body arrives, and only after the idle period.
    const idle = fetch(`${base}/idle`, { allowInsecure: true })
        .then(async r => {
            const body = await r.text();
            assert.eq(body, 'ab', 'idle response body arrived intact');
            assert.ok(performance.now() - t0 >= IDLE_MS,
                'idle response body took at least the idle period');
        });

    // 2. Aborting one of the concurrent streams ends only that stream,
    // promptly, and leaves the other one alone.
    const aborted = (async () => {
        const ac = new AbortController();
        const r = await fetch(`${base}/idle`, { allowInsecure: true, signal: ac.signal });
        const reader = r.body.getReader();
        const first = await reader.read();
        assert.eq(new TextDecoder().decode(first.value), 'a', 'aborted stream delivered its first chunk');

        await sleep(1000);
        const read = reader.read().then(() => 'resolved', e => e.name);
        ac.abort();
        const outcome = await Promise.race([read, sleep(5000).then(() => 'timeout')]);
        assert.eq(outcome, 'AbortError', 'aborted stream read rejects with AbortError promptly');
    })();

    await Promise.all([idle, aborted]);

    // 3. The connection is still usable once the immortal streams closed.
    const fast = await fetch(`${base}/?fast=1`, { allowInsecure: true });
    assert.eq(await fast.text(), 'fast', 'connection still usable after the streams closed');
} finally {
    await server.close();
}