import assert from 'tjs:assert';

// Credentials the caller set for one origin must not follow a redirect to
// another one, nor come back if that one redirects to the first again.

const seen = [];

function createServer(name, redirectTo) {
    return tjs.serve({
        port: 0,
        listenIp: '127.0.0.1',
        fetch(req) {
            const { pathname } = new URL(req.url);

            seen.push({
                hop: `${name}${pathname}`,
                authorization: req.headers.get('authorization'),
                cookie: req.headers.get('cookie'),
                proxyAuthorization: req.headers.get('proxy-authorization'),
                custom: req.headers.get('x-custom'),
            });

            const location = redirectTo(pathname);

            return location ? new Response(null, { status: 302, headers: { location } }) : new Response('ok');
        },
    });
}

const a = createServer('a', path => path === '/start' ? `http://127.0.0.1:${b.port}/middle` : null);
const b = createServer('b', () => `http://127.0.0.1:${a.port}/end`);

const r = await fetch(`http://127.0.0.1:${a.port}/start`, {
    headers: {
        'Authorization': 'Bearer secret',
        'Cookie': 'session=secret',
        'Proxy-Authorization': 'Basic secret',
        'X-Custom': 'kept',
    },
});

assert.eq(await r.text(), 'ok');

const none = { authorization: null, cookie: null, proxyAuthorization: null, custom: 'kept' };

assert.eq(seen, [
    {
        hop: 'a/start',
        authorization: 'Bearer secret',
        cookie: 'session=secret',
        proxyAuthorization: 'Basic secret',
        custom: 'kept',
    },
    { hop: 'b/middle', ...none },
    { hop: 'a/end', ...none },
]);

await a.close();
await b.close();
