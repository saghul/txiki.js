self.onmessage = async e => {
    await (await fetch(e.data, { credentials: 'include' })).text();
    self.postMessage('done');
};
