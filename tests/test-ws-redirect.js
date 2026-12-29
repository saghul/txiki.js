import assert from 'tjs:assert';

// A redirect fails the handshake: following it would send the caller's headers
// to whichever server it points to.

const seen = [];

const target = tjs.serve({
    port: 0,
    listenIp: '127.0.0.1',
    fetch(req, { server }) {
        seen.push(req.headers.get('authorization'));
        server.upgrade(req);
    },
    websocket: {
        message() {},
    },
});

// A raw socket, as tjs.serve() doesn't answer an upgrade request with a redirect.
const redirector = await tjs.listen('tcp', '127.0.0.1', 0);
const { readable, localPort } = await redirector.opened;
const connections = readable.getReader();

async function redirectNext(status) {
    const { value: con } = await connections.read();
    const { readable, writable } = await con.opened;
    const reader = readable.getReader();
    const decoder = new TextDecoder();
    let head = '';

    while (!head.includes('\r\n\r\n')) {
        const { value, done } = await reader.read();

        assert.ok(!done, 'connection stays open until the request head is read');
        head += decoder.decode(value, { stream: true });
    }

    await writable.getWriter().write(new TextEncoder().encode(
        `HTTP/1.1 ${status} Redirect\r\n` +
        `Location: http://127.0.0.1:${target.port}/\r\n` +
        'Content-Length: 0\r\n' +
        '\r\n'));

    return con;
}

function connect(port) {
    const { promise, resolve } = Promise.withResolvers();
    const events = [];
    const ws = new WebSocket(`ws://127.0.0.1:${port}/`, { headers: { Authorization: 'Bearer secret' } });

    ws.onopen = () => {
        events.push('open');
        ws.close();
    };

    ws.onerror = () => events.push('error');

    ws.onclose = e => {
        events.push(`close ${e.code}`);
        resolve(events);
    };

    return promise;
}

for (const status of [ 301, 302, 303, 307, 308 ]) {
    const [ events, con ] = await Promise.all([ connect(localPort), redirectNext(status) ]);

    assert.eq(events, [ 'error', 'close 1006' ], `${status} fails the connection`);
    con.close();
}

assert.eq(seen, [], 'redirect target never requested');

// The target does accept connections.
assert.eq((await connect(target.port))[0], 'open');
assert.eq(seen, [ 'Bearer secret' ]);

redirector.close();
await target.close();
