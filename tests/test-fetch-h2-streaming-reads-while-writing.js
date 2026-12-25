import assert from 'tjs:assert';
import cert from './fixtures/server-cert.pem' with { type: 'text' };
import key from './fixtures/server-key.pem' with { type: 'text' };

// HTTP/2: a never-ending streaming response on a pooled connection must not
// starve reads on that connection: while the server keeps writing the stream
// body, a new fetch on the same connection still gets answered. kqueue reports
// reads and writes as separate kevents, so restarting uv_poll on every lws
// pollfd change discarded the pending READ kevent while the connection kept
// writing, and incoming frames were never read (t_c7195240).
//
// The server advertises only "h2", so this can never pass over HTTP/1.1.

const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));
const FULL = 4096;
// Under GC stress a full GC runs before every allocation and the streaming
// server's pull loop starves the event loop, so the race needs more headroom.
const RACE_MS = tjs.env.TJS_GC_STRESS ? 30000 : 10000;

const server = tjs.serve({
    port: 0,
    listenIp: '127.0.0.1',
    tls: { cert, key, alpn: [ 'h2' ] },
    fetch: req => {
        const url = new URL(req.url);

        if (url.pathname === '/full') {
            return new Response('x'.repeat(FULL));
        }

        // Never ends on its own.
        return new Response(new ReadableStream({
            async pull(controller) {
                await sleep(5);
                controller.enqueue(new Uint8Array(1024));
            },
        }));
    },
});
const base = `https://127.0.0.1:${server.port}`;

try {
    const warm = await fetch(`${base}/full`, { allowInsecure: true });

    assert.eq((await warm.text()).length, FULL, 'warm-up fetch completed');

    const ac = new AbortController();
    const stream = await fetch(`${base}/s`, { allowInsecure: true, signal: ac.signal });
    const { value } = await stream.body.getReader().read();

    assert.ok(value.length > 0, 'streaming response delivered a chunk');

    // The pooled connection is still being written to here; the fetch must
    // still be answered while it is.
    const result = await Promise.race([
        fetch(`${base}/full`, { allowInsecure: true })
            .then(async r => ({ status: r.status, body: (await r.text()).length })),
        sleep(RACE_MS).then(() => null),
    ]);

    assert.ok(result, `fetch while the stream is writing: answered within ${RACE_MS / 1000} s`);
    assert.eq(result.status, 200, 'fetch while the stream is writing: status');
    assert.eq(result.body, FULL, 'fetch while the stream is writing: body');

    ac.abort();
} finally {
    await server.close();
}
