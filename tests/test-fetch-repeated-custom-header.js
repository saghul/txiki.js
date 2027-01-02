import assert from 'tjs:assert';

// A response header lws has no token for, sent twice, must reach fetch() with
// both values. The response is written by hand: Headers would join them.

const server = new TCPServerSocket('127.0.0.1');
const { readable: connections, localPort } = await server.opened;

async function respond() {
    const { value: conn } = await connections.getReader().read();
    const { readable, writable } = await conn.opened;

    await readable.getReader().read();
    await writable.getWriter().write(new TextEncoder().encode(
        'HTTP/1.1 200 OK\r\nX-Multi: x\r\nX-Multi: y\r\nConnection: close\r\nContent-Length: 2\r\n\r\nok'));
}

const [ res ] = await Promise.all([ fetch(`http://127.0.0.1:${localPort}/`), respond() ]);

assert.eq(await res.text(), 'ok');
assert.eq(res.headers.get('x-multi'), 'x, y', 'both values are kept');

server.close();
