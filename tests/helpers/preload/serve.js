export default {
    fetch() {
        return new Response(String(globalThis.preloadCount));
    },
};
