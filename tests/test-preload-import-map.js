import assert from 'tjs:assert';
import path from 'tjs:path';

import { helper, runTjs } from './helpers/preload/spawn.js';

// Preloads load after `run --import-map` is applied, so they can use the map like the program does.
const mapFile = path.join(import.meta.dirname, 'fixtures', 'import-map-simple.json');
const { status, stdout, stderr } = await runTjs([
    '--preload', helper('mapped.js'),
    'run', `--import-map=${mapFile}`, helper('print-count.js'),
]);

assert.eq(status.exit_status, 0, `process should exit cleanly, stderr: ${stderr}`);
assert.eq(stdout, 'from-import-map\nundefined\n', 'the preload resolved its import through the map');
