// The cookie jar follows a TJS_HOME set by the program before its first request,
// like localStorage does.

import { runCookieJarRuntimeHomeTest } from './helpers/cookie-jar-runtime-home-run.js';

await runCookieJarRuntimeHomeTest('main');
