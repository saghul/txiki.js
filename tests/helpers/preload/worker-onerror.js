const worker = new Worker(`${import.meta.dirname}/report-count.js`);

worker.onmessage = () => console.log('worker script ran');
worker.onerror = e => {
    console.log(`onerror: ${e.message}`);
    worker.terminate();
};
