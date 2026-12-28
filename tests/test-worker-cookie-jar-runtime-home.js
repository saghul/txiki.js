// A worker shares its parent's cookie jar, also when the parent set TJS_HOME at
// runtime and made no request of its own.

import { runCookieJarRuntimeHomeTest } from './helpers/cookie-jar-runtime-home-run.js';

await runCookieJarRuntimeHomeTest('worker');
