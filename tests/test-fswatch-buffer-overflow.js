import assert from 'tjs:assert';
import path from 'tjs:path';

// Regression test for #1251: when the OS change-notification buffer overflows
// (Windows ReadDirectoryChangesW), libuv delivers the event with a NULL
// filename, which used to crash in JS_NewString(NULL). A NULL filename must
// reach the handler as `null`, meaning "something changed, rescan".
//
// The crash path itself is Windows-only; on other platforms the flood simply
// produces ordinary events and this test must still pass.
//
// The watcher watches the flooded directory itself, not its parent: libuv's
// Linux (inotify) backend ignores UV_FS_EVENT_RECURSIVE, so a watcher on the
// parent would never see events under sub/ there. Watching the flooded
// directory directly behaves the same on every backend, and on Windows the
// long-named files written into it still overflow its notification buffer.

const encoder = new TextEncoder();
const eventTypes = [ 'change', 'rename' ];

let eventCount = 0;

function watchCb(filename, event) {
    eventCount++;
    assert.ok(filename === null || typeof filename === 'string');
    assert.ok(eventTypes.includes(event));
    if (filename === null) {
        // A null filename only ever arrives with a 'change' event.
        assert.eq(event, 'change');
    }
}

async function sleep(ms) {
    return new Promise(resolve => {
        setTimeout(resolve, ms);
    });
}

const tmpDir = await tjs.makeTempDir('test-fswatch-overflow-XXXXXX');
const sub = path.join(tmpDir, 'sub');
await tjs.makeDir(sub);

const watcher = tjs.watch(sub, watchCb);

// Flood the watched directory with the issue's repro shape: 3000 long-named
// files per round. One round already overflows the 64 KiB
// ReadDirectoryChangesW buffer on Windows. GC stress triggers a full GC
// before every allocation, which makes a 3000-file round overrun the CI
// per-test timeout; a token round there still exercises the flood and the
// liveness check on every run.
const rounds = tjs.env.TJS_GC_STRESS ? 1 : 2;
const filesPerRound = tjs.env.TJS_GC_STRESS ? 50 : 3000;
for (let r = 0; r < rounds; r++) {
    await Promise.all(Array.from({ length: filesPerRound }, (_, i) =>
        tjs.writeFile(path.join(sub, `r${r}-${i}-a-fairly-long-file-name.txt`), encoder.encode('x'))));
}

// Drain the flood's events: wait until the count has been stable for a
// while, so the liveness check below cannot be satisfied by events queued
// during the flood. (On Linux the inotify queue can also overflow under a
// flood and drop events, so draining first is what makes the check
// platform-independent.)
const quiesceDeadline = Date.now() + 60_000;
let last = -1;
while (eventCount !== last && Date.now() < quiesceDeadline) {
    last = eventCount;
    await sleep(500);
}

// The watcher must still be alive after the flood: one more write has to
// produce another callback within 10 s.
const before = eventCount;
await tjs.writeFile(path.join(sub, 'after-the-flood.txt'), encoder.encode('x'));
const deadline = Date.now() + 10_000;
while (eventCount === before && Date.now() < deadline) {
    await sleep(100);
}
assert.ok(eventCount > before, 'watcher still alive after buffer overflow');

watcher.close();

const dirIter = await tjs.readDir(sub);
for await (const item of dirIter) {
    await tjs.remove(path.join(sub, item.name));
}
await dirIter.close();
await tjs.remove(sub);
await tjs.remove(tmpDir);