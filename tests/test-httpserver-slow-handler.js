import assert from 'tjs:assert';
import cert from './fixtures/server-cert.pem' with { type: 'text' };
import key from './fixtures/server-key.pem' with { type: 'text' };

const encoder = new TextEncoder();
const decoder = new TextDecoder();

// tjs.serve puts no limit on how long a handler takes once the request is
// fully received, like Node (server.timeout = 0) and Deno: lws arms a
// request-content timeout "for the content to arrive" and only h1 clears it
// at body completion, so without the fix a bodyless request and every h2
// stream are cut mid-handler while the JS handler is still pending.

const SLOW_MS = 18000;

function delay(ms) {
    return new Promise(resolve => setTimeout(resolve, ms));
}

const handler = async req => {
    if (new URL(req.url).pathname === '/fast') {
        return new Response('fast');
    }

    const body = req.method === 'POST' ? await req.text() : '';

    await delay(SLOW_MS);

    return new Response('late' + body);
};

// Read until we've collected one complete Content-Length-delimited HTTP/1.1
// response on the wire, returning that response and any leftover bytes that
// belong to the next response.  The per-read timeout has to cover the whole
// handler delay, not just a fast response.
async function readContentLengthResponse(reader, initial) {
    let buf = initial;

    while (true) {
        const idx = buf.indexOf('\r\n\r\n');

        if (idx >= 0) {
            const head = buf.slice(0, idx);
            const m = head.match(/\r\nContent-Length:\s*(\d+)/i);

            if (!m) {
                throw new Error(`missing Content-Length in response: ${head}`);
            }

            const bodyLen = parseInt(m[1], 10);
            const total = idx + 4 + bodyLen;

            if (buf.length >= total) {
                return { response: buf.slice(0, total), rest: buf.slice(total) };
            }
        }

        const read = reader.read();
        let timer;
        const timeout = new Promise(resolve => {
            timer = setTimeout(() => resolve({ done: true, timeout: true }), SLOW_MS + 10000);
        });
        const { value, done, timeout: timedOut } = await Promise.race([ read, timeout ]);
        clearTimeout(timer);

        if (timedOut) {
            throw new Error(`timed out (have ${buf.length} bytes)`);
        }

        if (done) {
            throw new Error(`connection closed mid-response (have ${buf.length} bytes)`);
        }

        buf += decoder.decode(value, { stream: true });
    }
}

// A slow handler must not cost the connection: the response arrives in full
// and keep-alive still works for the next request on the same connection.
async function testH1RawKeepAlive(server) {
    const con = await tjs.connect('tcp', '127.0.0.1', server.port);
    const { readable, writable } = await con.opened;
    const writer = writable.getWriter();
    const reader = readable.getReader();

    let leftover = '';

    await writer.write(encoder.encode('GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n'));

    let { response, rest } = await readContentLengthResponse(reader, leftover);

    leftover = rest;

    assert.ok(response.startsWith('HTTP/1.1 200'), 'slow GET got 200');
    assert.ok(response.includes('late'), 'slow GET body is late');

    await writer.write(encoder.encode('GET /fast HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n'));

    ({ response, rest } = await readContentLengthResponse(reader, leftover));

    assert.ok(response.startsWith('HTTP/1.1 200'), 'keep-alive GET got 200');
    assert.ok(response.includes('fast'), 'keep-alive GET body is fast');

    try {
        await writer.close();
    } catch {}

    try {
        con.close();
    } catch {}
}

async function testH1Fetch(server) {
    const res = await fetch(`http://127.0.0.1:${ server.port }/`);

    assert.eq(res.status, 200);
    assert.eq(await res.text(), 'late');
}

async function testH2Fetch(server) {
    const res = await fetch(`https://127.0.0.1:${ server.port }/`, { allowInsecure: true });

    assert.eq(res.status, 200);
    assert.eq(await res.text(), 'late');
}

async function testH2FetchPost(server) {
    const res = await fetch(`https://127.0.0.1:${ server.port }/`, {
        method: 'POST',
        body: 'xyz',
        allowInsecure: true,
    });

    assert.eq(res.status, 200);
    assert.eq(await res.text(), 'latexyz');
}

const serverH1 = tjs.serve({
    port: 0,
    listenIp: '127.0.0.1',
    fetch: handler,
});

const serverH2 = tjs.serve({
    port: 0,
    listenIp: '127.0.0.1',
    tls: { cert, key, alpn: [ 'h2' ] },
    fetch: handler,
});

// All cases run concurrently: each one waits out the same 18 s handler, so
// sequentially the file would blow the 30 s per-test timeout.
await Promise.all([
    testH1RawKeepAlive(serverH1),
    testH1Fetch(serverH1),
    testH2Fetch(serverH2),
    testH2FetchPost(serverH2),
]);

await serverH1.close();
await serverH2.close();