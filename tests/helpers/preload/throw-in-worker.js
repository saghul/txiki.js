if (typeof postMessage === 'function') {
    throw new Error('preload failed in worker');
}
