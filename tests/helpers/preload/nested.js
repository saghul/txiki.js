const inner = new Worker(`${import.meta.dirname}/report-count.js`);

inner.onmessage = e => {
    self.postMessage(e.data);
    inner.terminate();
};
