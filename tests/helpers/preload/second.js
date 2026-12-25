// The await makes sure the program waits for a preload to finish, not just to start.
await new Promise(resolve => setTimeout(resolve, 10));

globalThis.preloadOrder.push('second');
