// Starts a Worker from a file, one from a Blob URL and one that starts its own
// Worker, and prints what each of them reports.

function report(worker) {
    return new Promise((resolve, reject) => {
        worker.onmessage = e => {
            worker.terminate();
            resolve(e.data);
        };
        worker.onerror = e => {
            worker.terminate();
            reject(new Error(e.message));
        };
    });
}

const blob = new Blob([ 'self.postMessage(globalThis.preloadCount);' ], { type: 'text/javascript' });
const results = await Promise.all([
    report(new Worker(`${import.meta.dirname}/report-count.js`)),
    report(new Worker(URL.createObjectURL(blob))),
    report(new Worker(`${import.meta.dirname}/nested.js`)),
]);

console.log(JSON.stringify(results));
