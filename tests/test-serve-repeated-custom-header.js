import assert from 'tjs:assert';

// A request header lws has no token for, sent twice, must reach the handler
// with both values. The request is written by hand: Headers would join them.

const server = tjs.serve({
    port: 0,
    listenIp: '127.0.0.1',
    fetch: req => new Response(req.headers.get('x-multi')),
});

const sock = new TCPSocket('127.0.0.1', server.port);
const { readable, writable } = await sock.opened;

await writable.getWriter().write(new TextEncoder().encode(
    'GET / HTTP/1.1\r\nHost: 127.0.0.1\r\nX-Multi: x\r\nX-Multi: y\r\nConnection: close\r\n\r\n'));

const response = await new Response(readable).text();

assert.eq(response.split('\r\n\r\n')[1], 'x, y', 'both values are kept');

await server.close();
