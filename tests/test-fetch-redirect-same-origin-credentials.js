import assert from 'tjs:assert';

// A redirect within the same origin keeps the caller's credentials.

const seen = [];

const server = tjs.serve({
    port: 0,
    listenIp: '127.0.0.1',
    fetch(req) {
        seen.push([ req.headers.get('authorization'), req.headers.get('cookie') ]);

        return new URL(req.url).pathname === '/start'
            ? new Response(null, { status: 302, headers: { location: '/end' } })
            : new Response('ok');
    },
});

const r = await fetch(`http://127.0.0.1:${server.port}/start`, {
    headers: { Authorization: 'Bearer secret', Cookie: 'session=secret' },
});

assert.eq(await r.text(), 'ok');
assert.eq(seen, [
    [ 'Bearer secret', 'session=secret' ],
    [ 'Bearer secret', 'session=secret' ],
]);

await server.close();
