function isIterableObject(value) {
    if ((typeof value !== 'object' || value === null) && typeof value !== 'function') {
        return false;
    }

    const iterator = value[Symbol.iterator];

    return iterator !== undefined && iterator !== null;
}

export class Headers {
    #map;

    constructor(headers) {
        this.#map = {};

        // Fill through the private methods only: the spec's "fill" never
        // calls the public ones, which a subclass may override.
        if (isIterableObject(headers)) {
            for (const header of headers) {
                if (!isIterableObject(header)) {
                    throw new TypeError('Expected name/value pair to be an iterable object');
                }

                const pair = [ ...header ];

                if (pair.length !== 2) {
                    throw new TypeError('Expected name/value pair to be length 2, found ' + pair.length);
                }

                this.#append(pair[0], pair[1]);
            }
        } else if (headers) {
            for (const name of Object.getOwnPropertyNames(headers)) {
                this.#append(name, headers[name]);
            }
        }
    }

    append(name, value) {
        this.#append(name, value);
    }

    // Set-Cookie values are kept as a list: they must never be combined into
    // one line (RFC 6265 § 3), so iteration yields one entry per cookie.
    #append(name, value) {
        name = normalizeName(name);
        value = normalizeValue(value);
        var oldValue = this.#map[name];

        if (name === 'set-cookie') {
            if (oldValue) {
                oldValue.push(value);
            } else {
                this.#map[name] = [ value ];
            }
        } else {
            this.#map[name] = oldValue ? oldValue + ', ' + value : value;
        }
    }

    delete(name) {
        delete this.#map[normalizeName(name)];
    }

    get(name) {
        name = normalizeName(name);

        if (!this.#has(name)) {
            return null;
        }

        const value = this.#map[name];

        return name === 'set-cookie' ? value.join(', ') : value;
    }

    getSetCookie() {
        return this.#has('set-cookie') ? [ ...this.#map['set-cookie'] ] : [];
    }

    has(name) {
        return this.#has(normalizeName(name));
    }

    #has(name) {
        return Object.prototype.hasOwnProperty.call(this.#map, name);
    }

    set(name, value) {
        name = normalizeName(name);
        value = normalizeValue(value);

        this.#map[name] = name === 'set-cookie' ? [ value ] : value;
    }

    forEach(callback, thisArg) {
        for (const [ name, value ] of this.#entries()) {
            callback.call(thisArg, value, name, this);
        }
    }

    *#entries() {
        for (const name in this.#map) {
            if (this.#has(name)) {
                if (name === 'set-cookie') {
                    for (const value of [ ...this.#map[name] ]) {
                        yield [ name, value ];
                    }
                } else {
                    yield [ name, this.#map[name] ];
                }
            }
        }
    }

    keys() {
        return Array.from(this.#entries(), ([ name ]) => name).values();
    }

    values() {
        return Array.from(this.#entries(), ([ , value ]) => value).values();
    }

    entries() {
        return Array.from(this.#entries()).values();
    }

    get [Symbol.toStringTag]() {
        return 'Headers';
    }

    [Symbol.iterator]() {
        return this.entries();
    }
}

export function isValidHeaderName(name) {
    return /^[a-z0-9\-#$%&'*+.^_`|~!]+$/i.test(name);
}

export function trimHeaderValue(value) {
    return String(value).replace(/^[\t\n\r ]+|[\t\n\r ]+$/g, '');
}

// A CR or LF left inside a value would end the header line on the wire and
// let the rest of the value be sent as headers of its own.
export function isValidHeaderValue(value) {
    return !/[\0\r\n]/.test(value);
}

export function normalizeName(name) {
    if (typeof name !== 'string') {
        name = String(name);
    }

    if (!isValidHeaderName(name)) {
        throw new TypeError('Invalid character in header field name: "' + name + '"');
    }

    return name.toLowerCase();
}


export function normalizeValue(value) {
    value = trimHeaderValue(value);

    if (!isValidHeaderValue(value)) {
        throw new TypeError('Invalid character in header field value');
    }

    return value;
}
