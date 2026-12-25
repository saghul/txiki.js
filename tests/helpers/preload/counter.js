await new Promise(resolve => setTimeout(resolve, 10));

globalThis.preloadCount = (globalThis.preloadCount ?? 0) + 1;
