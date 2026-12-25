import assert from 'tjs:assert';

const a = await import('./helpers/file-url-mod.js');
const b = await import('../tests/helpers/file-url-mod.js');

assert.ok(a === b, 'relative specifiers for the same file load the same module instance');
