import assert from 'tjs:assert';
import path from 'tjs:path';

// Regression test for #1251: when the OS change-notification buffer overflows
// (Windows ReadDirectoryChangesW), libuv delivers the event with a NULL
// filename, which used to crash in JS_NewString(NULL). A NULL filename must
// reach the handler as `null`, meaning "something changed, rescan".
//
// The crash path itself is Windows-only; on other platforms the flood simply
// produces ordinary events and this test must still pass.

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

const watcher = tjs.watch(tmpDir, watchCb);

// Flood sub/ with the issue's repro shape: 3000 long-named files per round,
// enough volume to overflow the Windows notification buffer.
for (let r = 0; r < 5; r++) {
    await Promise.all(Array.from({ length: 3000 }, (_, i) =>
        tjs.writeFile(path.join(sub, `r${r}-${i}-a-fairly-long-file-name.txt`), encoder.encode('x'))));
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