import assert from 'tjs:assert';

import { createEchoServer } from './helpers/echo-server.js';

const { server, wsUrl } = createEchoServer();

let opened = false;
let errored = false;
let closed = false;

const ws = new WebSocket(wsUrl);

assert.eq(ws.readyState, WebSocket.CONNECTING, 'initial readyState is CONNECTING');

ws.addEventListener('open', () => {
    opened = true;
});

ws.addEventListener('error', () => {
    errored = true;
});

ws.addEventListener('close', async e => {
    closed = true;
    assert.eq(ws.readyState, WebSocket.CLOSED, 'readyState is CLOSED after close event');
    assert.eq(opened, false, 'open event must not fire after close() during CONNECTING');
    assert.eq(e.code, 1006, 'close code is 1006 when closed before open');
    assert.eq(e.reason, '', 'close reason is empty when closed before open');
    assert.eq(e.wasClean, false, 'wasClean is false when closed before open');
    await server.close();
});

ws.close(1000, 'closing before open');
assert.eq(ws.readyState, WebSocket.CLOSING, 'readyState is CLOSING after close()');

globalThis.addEventListener('unload', () => {
    assert.eq(errored, true, 'error event fired');
    assert.eq(closed, true, 'close event fired');
    assert.eq(opened, false, 'open event never fired');
});
