import assert from 'tjs:assert';

// The Fetch spec fills, reads and iterates Headers through internal
// algorithms, so a subclass overriding the public methods must not change
// how construction, get() or iteration behave.

const expected = [ [ 'a', 'b' ] ];

class ThrowingAppend extends Headers {
    append() {
        throw new Error('append was called');
    }
}

assert.eq([ ...new ThrowingAppend([ [ 'a', 'b' ] ]) ], expected, 'pair array init does not call append()');
assert.eq([ ...new ThrowingAppend({ a: 'b' }) ], expected, 'record init does not call append()');
assert.eq([ ...new ThrowingAppend(new Headers({ a: 'b' })) ], expected, 'Headers init does not call append()');

class CountingAppend extends Headers {
    count = 0;

    append(name, value) {
        this.count++;
        super.append(name, value);
    }
}

const counting = new CountingAppend([ [ 'a', 'b' ] ]);

assert.eq(counting.count, 0, 'construction does not call append()');
counting.append('c', 'd');
assert.eq(counting.count, 1, 'explicit append() calls the override');
assert.eq(counting.get('c'), 'd', 'super.append() still appends');

class FalseHas extends Headers {
    has() {
        return false;
    }
}

assert.eq(new FalseHas({ a: 'b' }).get('a'), 'b', 'get() does not call has()');

class NoopForEach extends Headers {
    forEach() {}
}

const noop = new NoopForEach({ a: 'b' });

assert.eq([ ...noop ], expected, 'iterator does not call forEach()');
assert.eq([ ...noop.keys() ], [ 'a' ], 'keys() does not call forEach()');
assert.eq([ ...noop.values() ], [ 'b' ], 'values() does not call forEach()');
assert.eq([ ...noop.entries() ], expected, 'entries() does not call forEach()');
assert.eq([ ...new Headers(noop) ], expected, 'init from a subclass does not call its forEach()');

// WPT fetch/api/headers/headers-basic.any.js: "Create headers with existing
// headers with custom iterator".
const custom = new Headers();

custom[Symbol.iterator] = function* () {
    yield [ 'test', 'test' ];
};
assert.eq(new Headers(custom).get('test'), 'test', 'Headers init uses its iterator');

assert.eq([ ...new Headers(new Map([ [ 'a', 'b' ] ])) ], expected, 'Map init');

assert.throws(() => new Headers([ [ 'a' ] ]), TypeError, 'pair of length 1 throws');
assert.throws(() => new Headers([ [ 'a', 'b', 'c' ] ]), TypeError, 'pair of length 3 throws');
assert.throws(() => new Headers([ 1 ]), TypeError, 'non-iterable pair throws');
